// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/DI/DI.h"

#include <cinttypes>
#include <memory>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/SessionSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/System.h"
#include "DiscIO/Volume.h"

constexpr u32 ADDRESS_DISR = 0x0D806000;
constexpr u32 ADDRESS_DICVR = 0x0D806004;
constexpr u32 ADDRESS_DICMDBUF0 = 0x0D806008;
constexpr u32 ADDRESS_DICMDBUF1 = 0x0D80600C;
constexpr u32 ADDRESS_DICMDBUF2 = 0x0D806010;
constexpr u32 ADDRESS_DIMAR = 0x0D806014;
constexpr u32 ADDRESS_DILENGTH = 0x0D806018;
constexpr u32 ADDRESS_DICR = 0x0D80601C;
constexpr u32 ADDRESS_DIIMMBUF = 0x0D806020;

constexpr u32 ADDRESS_HW_GPIO_OUT = 0x0D8000E0;
constexpr u32 ADDRESS_HW_RESETS = 0x0D800194;

namespace IOS::HLE
{
ct_event_type_t* DIDevice::s_finish_executing_di_command;

// The /dev/di of the running IOS, for the DVD interface's completion callbacks.
static DIDevice* s_device;

DIDevice::DIDevice(ios_kernel_t* ios, const char* device_name) : Device(ios, device_name)
{
  u32_deque_init(&m_commands_to_execute, 16);
  // A new IOS is built before the old one goes away, so the newest device wins.
  s_device = this;
}

DIDevice::~DIDevice()
{
  if (s_device == this)
    s_device = nullptr;
  u32_deque_free(&m_commands_to_execute);
}

void DIDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  DO_RETRO_DEQUE(p, u32_deque, &m_commands_to_execute);
  // Same layout as the std::optional this replaced: a presence flag, then the command if present.
  pointer_wrap_do_bool(p, &m_has_executing_command);
  if (m_has_executing_command)
    POINTER_WRAP_DO(p, m_executing_command);
  POINTER_WRAP_DO(p, m_current_partition);
  pointer_wrap_do_bool(p, &m_has_initialized);
  POINTER_WRAP_DO(p, m_last_length);
}

IPCReply DIDevice::Open(const OpenRequest& request)
{
  InitializeIfFirstTime();
  return Device::Open(request);
}

IPCReply DIDevice::IOCtl(const IOCtlRequest& request)
{
  InitializeIfFirstTime();

  // DI IOCtls are handled in a special way by Dolphin compared to other IOS functions.
  // Many of them use DVDInterface's ExecuteCommand, which will execute commands more or less
  // asynchronously. The rest are also treated as async to match this.  Only one command can be
  // executed at a time, so commands are queued until DVDInterface is ready to handle them.

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u8 command = mem_read_u8(&memory, request.buffer_in);
  if (request.request != command)
  {
    WARN_LOG(IOS_DI,
             "IOCtl: Received conflicting commands: ioctl %#04x, buffer %#04x.  Using "
             "ioctl command.",
             request.request, (unsigned)command);
  }

  const bool ready_to_execute = !m_has_executing_command;
  u32_deque_push_back_growing(&m_commands_to_execute, &request.base.address);

  if (ready_to_execute)
  {
    ProcessQueuedIOCtl();
  }

  // FinishIOCtl will be called after the command has been executed
  // to reply to the request, so we shouldn't reply here.
  return IPCReply::None();
}

void DIDevice::ProcessQueuedIOCtl()
{
  if (u32_deque_empty(&m_commands_to_execute))
  {
    PanicAlert("IOS::HLE::DIDevice: There is no command to execute!");
    return;
  }

  m_executing_command = ExecutingCommandInfo(*u32_deque_front(&m_commands_to_execute));
  m_has_executing_command = true;
  u32_deque_pop_front(&m_commands_to_execute);

  auto& system = GetSystem();
  const IOCtlRequest request =
      ios_ioctl_request_at(kernel->memory, m_executing_command.m_request_address);
  const DIResult finished = StartIOCtl(request);
  if (finished != DIResult::Pending)
  {
    ct_schedule_event(&system.GetCoreTiming(), IPC_OVERHEAD_TICKS, s_finish_executing_di_command,
                      static_cast<u64>(finished), CT_FROM_CPU);
    return;
  }
}

DIDevice::DIResult DIDevice::WriteIfFits(const IOCtlRequest& request, u32 value)
{
  if (request.buffer_out_size < 4)
  {
    WARN_LOG(IOS_DI, "Output buffer is too small to contain result; returning security error");
    return DIResult::SecurityError;
  }
  else
  {
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    mem_write_u32(&memory, value, request.buffer_out);
    return DIResult::Success;
  }
}

namespace
{
struct DiscRange
{
  u32 start;
  u32 end;
  bool is_error_001_range;
};
}  // namespace

DIDevice::DIResult DIDevice::StartIOCtl(const IOCtlRequest& request)
{
  if (request.buffer_in_size != 0x20)
  {
    ERROR_LOG(IOS_DI, "IOCtl: Received bad input buffer size %#04x, should be 0x20",
              request.buffer_in_size);
    return DIResult::SecurityError;
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  auto* mmio = memory.mmio_mapping;

  // DVDInterface's ExecuteCommand handles most of the work for most of these.
  // The IOCtl callback is used to generate a reply afterwards.
  switch (static_cast<DIIoctl>(request.request))
  {
  case DIIoctl::DVDLowInquiry:
    INFO_LOG(IOS_DI, "DVDLowInquiry");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0x12000000);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    return StartDMATransfer(0x20, request);
  case DIIoctl::DVDLowReadDiskID:
    INFO_LOG(IOS_DI, "DVDLowReadDiskID");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xA8000040);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0x20);
    return StartDMATransfer(0x20, request);
    // TODO: Include an additional read that happens on Wii discs, or at least
    // emulate its side effect of disabling DTK configuration
    // if (mem_read_u32(&memory, request.buffer_out + 24) == 0x5d1c9ea3) { // Wii Magic
    //   if (!m_has_read_encryption_info) {
    //     // Read 0x44 (=> 0x60) bytes starting from offset 8 or byte 0x20;
    //     // byte 0x60 is disable hashing and byte 0x61 is disable encryption
    //   }
    // }
  case DIIoctl::DVDLowRead:
  {
    const u32 length = mem_read_u32(&memory, request.buffer_in + 4);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 8);
    INFO_LOG(IOS_DI, "DVDLowRead: offset %#010x (byte %#011" PRIx64 "), length %#x", position,
             (u64)(static_cast<u64>(position) << 2), length);
    if (m_current_partition == DiscIO::PARTITION_NONE)
    {
      ERROR_LOG(IOS_DI, "Attempted to perform a decrypting read when no partition is open!");
      return DIResult::SecurityError;
    }
    if (request.buffer_out_size < length)
    {
      WARN_LOG(IOS_DI,
               "Output buffer is too small for the result of the read (%u bytes given, needed at "
               "least %u); returning security error",
               request.buffer_out_size, length);
      return DIResult::SecurityError;
    }
    m_last_length = position;  // An actual mistake in IOS
    dvdi_perform_decrypting_read(&system.GetDVDInterface(), position, length, request.buffer_out,
                                 m_current_partition, DVD::ReplyType::IOS);
    return DIResult::Pending;
  }
  case DIIoctl::DVDLowWaitForCoverClose:
    // This is a bit awkward to implement, as it doesn't return for a long time, so just act as if
    // the cover was immediately closed
    INFO_LOG(IOS_DI, "DVDLowWaitForCoverClose - skipping");
    return DIResult::CoverClosed;
  case DIIoctl::DVDLowGetCoverRegister:
  {
    const u32 dicvr = mmio_read32(mmio, &system, ADDRESS_DICVR);
    DEBUG_LOG(IOS_DI, "DVDLowGetCoverRegister %#010x", dicvr);
    return WriteIfFits(request, dicvr);
  }
  case DIIoctl::DVDLowNotifyReset:
    INFO_LOG(IOS_DI, "DVDLowNotifyReset");
    ResetDIRegisters();
    return DIResult::Success;
  case DIIoctl::DVDLowSetSpinupFlag:
    ERROR_LOG(IOS_DI, "DVDLowSetSpinupFlag - not a valid command, rejecting");
    return DIResult::BadArgument;
  case DIIoctl::DVDLowReadDvdPhysical:
  {
    const u8 position = mem_read_u8(&memory, request.buffer_in + 7);
    INFO_LOG(IOS_DI, "DVDLowReadDvdPhysical: position %#04x", (unsigned)position);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xAD000000 | (position << 8));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0);
    return StartDMATransfer(0x800, request);
  }
  case DIIoctl::DVDLowReadDvdCopyright:
  {
    const u8 position = mem_read_u8(&memory, request.buffer_in + 7);
    INFO_LOG(IOS_DI, "DVDLowReadDvdCopyright: position %#04x", (unsigned)position);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xAD010000 | (position << 8));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0);
    return StartImmediateTransfer(request);
  }
  case DIIoctl::DVDLowReadDvdDiscKey:
  {
    const u8 position = mem_read_u8(&memory, request.buffer_in + 7);
    INFO_LOG(IOS_DI, "DVDLowReadDvdDiscKey: position %#04x", (unsigned)position);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xAD020000 | (position << 8));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0);
    return StartDMATransfer(0x800, request);
  }
  case DIIoctl::DVDLowGetLength:
    INFO_LOG(IOS_DI, "DVDLowGetLength %#010x", m_last_length);
    return WriteIfFits(request, m_last_length);
  case DIIoctl::DVDLowGetImmBuf:
  {
    const u32 diimmbuf = mmio_read32(mmio, &system, ADDRESS_DIIMMBUF);
    INFO_LOG(IOS_DI, "DVDLowGetImmBuf %#010x", diimmbuf);
    return WriteIfFits(request, diimmbuf);
  }
  case DIIoctl::DVDLowMaskCoverInterrupt:
    INFO_LOG(IOS_DI, "DVDLowMaskCoverInterrupt");
    dvdi_set_interrupt_enabled(&system.GetDVDInterface(), DVD::DIInterruptType::CVRINT, false);
    return DIResult::Success;
  case DIIoctl::DVDLowClearCoverInterrupt:
    DEBUG_LOG(IOS_DI, "DVDLowClearCoverInterrupt");
    dvdi_clear_interrupt(&system.GetDVDInterface(), DVD::DIInterruptType::CVRINT);
    return DIResult::Success;
  case DIIoctl::DVDLowUnmaskStatusInterrupts:
    INFO_LOG(IOS_DI, "DVDLowUnmaskStatusInterrupts");
    // Dummied out
    return DIResult::Success;
  case DIIoctl::DVDLowGetCoverStatus:
  {
    // TODO: handle resetting case
    const bool is_disc_inside = dvdi_is_disc_inside(&system.GetDVDInterface());
    INFO_LOG(IOS_DI, "DVDLowGetCoverStatus: Disc %sInserted", is_disc_inside ? "" : "Not ");
    return WriteIfFits(request, is_disc_inside ? 2 : 1);
  }
  case DIIoctl::DVDLowUnmaskCoverInterrupt:
    INFO_LOG(IOS_DI, "DVDLowUnmaskCoverInterrupt");
    dvdi_set_interrupt_enabled(&system.GetDVDInterface(), DVD::DIInterruptType::CVRINT, true);
    return DIResult::Success;
  case DIIoctl::DVDLowReset:
  {
    const bool spinup = mem_read_u32(&memory, request.buffer_in + 4);

    // The GPIO *disables* spinning up the drive.  Normally handled via syscall 0x4e.
    const u32 old_gpio = mmio_read32(mmio, &system, ADDRESS_HW_GPIO_OUT);
    if (spinup)
      mmio_write32(mmio, &system, ADDRESS_HW_GPIO_OUT, old_gpio & ~WII_GPIO_DI_SPIN);
    else
      mmio_write32(mmio, &system, ADDRESS_HW_GPIO_OUT, old_gpio | WII_GPIO_DI_SPIN);

    // Syscall 0x46 check_di_reset
    const bool was_resetting = (mmio_read32(mmio, &system, ADDRESS_HW_RESETS) & (1 << 10)) == 0;
    if (was_resetting)
    {
      // This route will not generally be taken in Dolphin but is included for completeness
      // Syscall 0x45 deassert_di_reset
      mmio_write32(mmio, &system, ADDRESS_HW_RESETS,
                   mmio_read32(mmio, &system, ADDRESS_HW_RESETS) | (1 << 10));
    }
    else
    {
      // Syscall 0x44 assert_di_reset
      mmio_write32(mmio, &system, ADDRESS_HW_RESETS,
                   mmio_read32(mmio, &system, ADDRESS_HW_RESETS) & ~(1 << 10));
      // Normally IOS sleeps for 12 microseconds here, but we can't easily emulate that
      // Syscall 0x45 deassert_di_reset
      mmio_write32(mmio, &system, ADDRESS_HW_RESETS,
                   mmio_read32(mmio, &system, ADDRESS_HW_RESETS) | (1 << 10));
    }
    ResetDIRegisters();
    return DIResult::Success;
  }
  case DIIoctl::DVDLowOpenPartition:
    ERROR_LOG(IOS_DI, "DVDLowOpenPartition as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowClosePartition:
    INFO_LOG(IOS_DI, "DVDLowClosePartition");
    ChangePartition(DiscIO::PARTITION_NONE);
    return DIResult::Success;
  case DIIoctl::DVDLowUnencryptedRead:
  {
    const u32 length = mem_read_u32(&memory, request.buffer_in + 4);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 8);
    const u32 end = position + (length >> 2);  // a 32-bit offset
    INFO_LOG(IOS_DI, "DVDLowUnencryptedRead: offset %#010x (byte %#011" PRIx64 "), length %#x",
             position, (u64)(static_cast<u64>(position) << 2), length);
    // (start, end) as 32-bit offsets
    // Older IOS versions only accept the first range.  Later versions added the extra ranges to
    // check how the drive responds to out of bounds reads (an error 001 check).
    constexpr DiscRange valid_ranges[3] = {
        DiscRange{0, 0x14000, false},  // "System area"
        DiscRange{0x460A0000, 0x460A0008, true},
        DiscRange{0x7ED40000, 0x7ED40008, true},
    };
    for (auto range : valid_ranges)
    {
      if (range.start <= position && position <= range.end && range.start <= end &&
          end <= range.end)
      {
        mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xA8000000);
        mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, position);
        mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, length);
        if (range.is_error_001_range && config_get_bool(&SESSION_SHOULD_FAKE_ERROR_001))
        {
          mmio_write32(mmio, &system, ADDRESS_DIMAR, request.buffer_out);
          m_last_length = length;
          mmio_write32(mmio, &system, ADDRESS_DILENGTH, length);
          dvdi_force_out_of_bounds_read(&system.GetDVDInterface(), DVD::ReplyType::IOS);
          return DIResult::Pending;
        }
        else
        {
          return StartDMATransfer(length, request);
        }
      }
    }
    WARN_LOG(IOS_DI, "DVDLowUnencryptedRead: trying to read from an illegal region!");
    return DIResult::SecurityError;
  }
  case DIIoctl::DVDLowEnableDvdVideo:
    ERROR_LOG(IOS_DI, "DVDLowEnableDvdVideo - rejecting");
    return DIResult::SecurityError;
  // There are a bunch of ioctlvs that are also (unintentionally) usable as ioctls; reject these in
  // Dolphin as games are unlikely to use them.
  case DIIoctl::DVDLowGetNoDiscOpenPartitionParams:
    ERROR_LOG(IOS_DI, "DVDLowGetNoDiscOpenPartitionParams as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowNoDiscOpenPartition:
    ERROR_LOG(IOS_DI, "DVDLowNoDiscOpenPartition as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowGetNoDiscBufferSizes:
    ERROR_LOG(IOS_DI, "DVDLowGetNoDiscBufferSizes as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowOpenPartitionWithTmdAndTicket:
    ERROR_LOG(IOS_DI, "DVDLowOpenPartitionWithTmdAndTicket as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowOpenPartitionWithTmdAndTicketView:
    ERROR_LOG(IOS_DI, "DVDLowOpenPartitionWithTmdAndTicketView as an ioctl - rejecting");
    return DIResult::SecurityError;
  case DIIoctl::DVDLowGetStatusRegister:
  {
    const u32 disr = mmio_read32(mmio, &system, ADDRESS_DISR);
    INFO_LOG(IOS_DI, "DVDLowGetStatusRegister: %#010x", disr);
    return WriteIfFits(request, disr);
  }
  case DIIoctl::DVDLowGetControlRegister:
  {
    const u32 dicr = mmio_read32(mmio, &system, ADDRESS_DICR);
    INFO_LOG(IOS_DI, "DVDLowGetControlRegister: %#010x", dicr);
    return WriteIfFits(request, dicr);
  }
  case DIIoctl::DVDLowReportKey:
  {
    const u8 param1 = mem_read_u8(&memory, request.buffer_in + 7);
    const u32 param2 = mem_read_u32(&memory, request.buffer_in + 8);
    INFO_LOG(IOS_DI, "DVDLowReportKey: param1 %#04x, param2 %#08x", (unsigned)param1, param2);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xA4000000 | (param1 << 16));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, param2 & 0xFFFFFF);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0);
    return StartDMATransfer(0x20, request);
  }
  case DIIoctl::DVDLowSeek:
  {
    const u32 position = mem_read_u32(&memory, request.buffer_in + 4);  // 32-bit offset
    INFO_LOG(IOS_DI, "DVDLowSeek: position %#010x, translated to %#010x", position,
             position);  // TODO: do partition translation!
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xAB000000);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, position);
    return StartImmediateTransfer(request, false);
  }
  case DIIoctl::DVDLowReadDvd:
  {
    const u8 flag1 = mem_read_u8(&memory, request.buffer_in + 7);
    const u8 flag2 = mem_read_u8(&memory, request.buffer_in + 11);
    const u32 length = mem_read_u32(&memory, request.buffer_in + 12);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 16);
    INFO_LOG(IOS_DI, "DVDLowReadDvd(%u, %u): position %#08x, length %#08x", (unsigned)flag1,
             (unsigned)flag2, position, length);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0,
                 0xD0000000 | ((flag1 & 1) << 7) | ((flag2 & 1) << 6));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, position & 0xFFFFFF);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, length & 0xFFFFFF);
    return StartDMATransfer(0x800 * length, request);
  }
  case DIIoctl::DVDLowReadDvdConfig:
  {
    const u8 flag1 = mem_read_u8(&memory, request.buffer_in + 7);
    const u8 param2 = mem_read_u8(&memory, request.buffer_in + 11);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 12);
    INFO_LOG(IOS_DI, "DVDLowReadDvdConfig(%u, %u): position %#08x", (unsigned)flag1,
             (unsigned)param2, position);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xD1000000 | ((flag1 & 1) << 16) | param2);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, position & 0xFFFFFF);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, 0);
    return StartImmediateTransfer(request);
  }
  case DIIoctl::DVDLowStopLaser:
    INFO_LOG(IOS_DI, "DVDLowStopLaser");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xD2000000);
    return StartImmediateTransfer(request);
  case DIIoctl::DVDLowOffset:
  {
    const u8 flag = mem_read_u8(&memory, request.buffer_in + 7);
    const u32 offset = mem_read_u32(&memory, request.buffer_in + 8);
    INFO_LOG(IOS_DI, "DVDLowOffset(%u): offset %#010x", (unsigned)flag, offset);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xD9000000 | ((flag & 1) << 16));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, offset);
    return StartImmediateTransfer(request);
  }
  case DIIoctl::DVDLowReadDiskBca:
    INFO_LOG(IOS_DI, "DVDLowReadDiskBca");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xDA000000);
    return StartDMATransfer(0x40, request);
  case DIIoctl::DVDLowRequestDiscStatus:
    INFO_LOG(IOS_DI, "DVDLowRequestDiscStatus");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xDB000000);
    return StartImmediateTransfer(request);
  case DIIoctl::DVDLowRequestRetryNumber:
    INFO_LOG(IOS_DI, "DVDLowRequestRetryNumber");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xDC000000);
    return StartImmediateTransfer(request);
  case DIIoctl::DVDLowSetMaximumRotation:
  {
    const u8 speed = mem_read_u8(&memory, request.buffer_in + 7);
    INFO_LOG(IOS_DI, "DVDLowSetMaximumRotation: speed %u", (unsigned)speed);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xDD000000 | ((speed & 3) << 16));
    return StartImmediateTransfer(request, false);
  }
  case DIIoctl::DVDLowSerMeasControl:
  {
    const u8 flag1 = mem_read_u8(&memory, request.buffer_in + 7);
    const u8 flag2 = mem_read_u8(&memory, request.buffer_in + 11);
    INFO_LOG(IOS_DI, "DVDLowSerMeasControl(%u, %u)", (unsigned)flag1, (unsigned)flag2);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0,
                 0xDF000000 | ((flag1 & 1) << 17) | ((flag2 & 1) << 16));
    return StartDMATransfer(0x20, request);
  }
  case DIIoctl::DVDLowRequestError:
    INFO_LOG(IOS_DI, "DVDLowRequestError");
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xE0000000);
    return StartImmediateTransfer(request);
  case DIIoctl::DVDLowAudioStream:
  {
    const u8 mode = mem_read_u8(&memory, request.buffer_in + 7);
    const u32 length = mem_read_u32(&memory, request.buffer_in + 8);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 12);
    INFO_LOG(IOS_DI, "DVDLowAudioStream(%u): offset %#010x (byte %#011" PRIx64 "), length %#x",
             (unsigned)mode, position, (u64)(static_cast<u64>(position) << 2), length);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xE1000000 | ((mode & 3) << 16));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, position);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF2, length);
    return StartImmediateTransfer(request, false);
  }
  case DIIoctl::DVDLowRequestAudioStatus:
  {
    const u8 mode = mem_read_u8(&memory, request.buffer_in + 7);
    INFO_LOG(IOS_DI, "DVDLowRequestAudioStatus(%u)", (unsigned)mode);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0, 0xE2000000 | ((mode & 3) << 16));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    // Note that this command does not copy the value written to DIIMMBUF, which makes it rather
    // useless (to actually use it, DVDLowGetImmBuf would need to be used afterwards)
    return StartImmediateTransfer(request, false);
  }
  case DIIoctl::DVDLowStopMotor:
  {
    const u8 eject = mem_read_u8(&memory, request.buffer_in + 7);
    const u8 kill = mem_read_u8(&memory, request.buffer_in + 11);
    INFO_LOG(IOS_DI, "DVDLowStopMotor(%u, %u)", (unsigned)eject, (unsigned)kill);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0,
                 0xE3000000 | ((eject & 1) << 17) | ((kill & 1) << 20));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    return StartImmediateTransfer(request);
  }
  case DIIoctl::DVDLowAudioBufferConfig:
  {
    const u8 enable = mem_read_u8(&memory, request.buffer_in + 7);
    const u8 buffer_size = mem_read_u8(&memory, request.buffer_in + 11);
    INFO_LOG(IOS_DI, "DVDLowAudioBufferConfig: %s, buffer size %u", enable ? "enabled" : "disabled",
             (unsigned)buffer_size);
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF0,
                 0xE4000000 | ((enable & 1) << 16) | (buffer_size & 0xf));
    mmio_write32(mmio, &system, ADDRESS_DICMDBUF1, 0);
    // On the other hand, this command *does* copy DIIMMBUF, but the actual code in the drive never
    // writes anything to it, so it just copies over a stale value (e.g. from DVDLowRequestError).
    return StartImmediateTransfer(request);
  }
  default:
    ERROR_LOG(IOS_DI, "Unknown ioctl %#04x", request.request);
    return DIResult::SecurityError;
  }
}

DIDevice::DIResult DIDevice::StartDMATransfer(u32 command_length, const IOCtlRequest& request)
{
  if (request.buffer_out_size < command_length)
  {
    // Actual /dev/di will still send a command, but won't write the length or output address,
    // causing it to eventually time out after 15 seconds.  Just immediately time out here,
    // instead.
    WARN_LOG(IOS_DI,
             "Output buffer is too small for the result of the command (%u bytes given, needed at "
             "least %u); returning read timed out (immediately, instead of waiting)",
             request.buffer_out_size, command_length);
    return DIResult::ReadTimedOut;
  }

  if ((command_length & 0x1f) != 0 || (request.buffer_out & 0x1f) != 0)
  {
    // In most cases, the actual DI driver just hangs for unaligned data, but let's be a bit more
    // gentle.
    WARN_LOG(IOS_DI,
             "Output buffer or length is incorrectly aligned (buffer %#010x, buffer length %x, "
             "command length %x)",
             request.buffer_out, request.buffer_out_size, command_length);
    return DIResult::BadArgument;
  }

  auto& system = GetSystem();
  auto* mmio = system.GetMemory().mmio_mapping;
  mmio_write32(mmio, &system, ADDRESS_DIMAR, request.buffer_out);
  m_last_length = command_length;
  mmio_write32(mmio, &system, ADDRESS_DILENGTH, command_length);

  dvdi_execute_command(&system.GetDVDInterface(), DVD::ReplyType::IOS);
  // Reply will be posted when done by FinishIOCtl.
  return DIResult::Pending;
}
DIDevice::DIResult DIDevice::StartImmediateTransfer(const IOCtlRequest& request, bool write_to_buf)
{
  if (write_to_buf && request.buffer_out_size < 4)
  {
    WARN_LOG(IOS_DI,
             "Output buffer size is too small for an immediate transfer (%u bytes, should be at "
             "least 4).  Performing transfer anyways.",
             request.buffer_out_size);
  }

  m_executing_command.m_copy_diimmbuf = write_to_buf;

  auto& system = GetSystem();
  dvdi_execute_command(&system.GetDVDInterface(), DVD::ReplyType::IOS);
  // Reply will be posted when done by FinishIOCtl.
  return DIResult::Pending;
}

static DIDevice* GetDevice()
{
  return s_device;
}

void DIDevice::InterruptFromDVDInterface(DVD::DIInterruptType interrupt_type)
{
  DIResult result;
  switch (interrupt_type)
  {
  case DVD::DIInterruptType::TCINT:
    result = DIResult::Success;
    break;
  case DVD::DIInterruptType::DEINT:
    result = DIResult::DriveError;
    break;
  default:
    PanicAlert("IOS::HLE::DIDevice: Unexpected DVDInterface interrupt %d!",
               static_cast<int>(interrupt_type));
    result = DIResult::DriveError;
    break;
  }

  auto di = GetDevice();
  if (di)
  {
    di->FinishDICommand(result);
  }
  else
  {
    PanicAlert("IOS::HLE::DIDevice: Received interrupt from DVDInterface when device wasn't "
               "registered!");
  }
}

void DIDevice::FinishDICommandCallback(Core::System& system, u64 userdata, s64 ticksbehind)
{
  const DIResult result = static_cast<DIResult>(userdata);

  auto di = GetDevice();
  if (di)
    di->FinishDICommand(result);
  else
    PanicAlert("IOS::HLE::DIDevice: Received interrupt from DI when device wasn't registered!");
}

void DIDevice::FinishDICommand(DIResult result)
{
  if (!m_has_executing_command)
  {
    PanicAlert("IOS::HLE::DIDevice: There is no command to finish!");
    return;
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  auto* mmio = memory.mmio_mapping;

  const IOCtlRequest request =
      ios_ioctl_request_at(kernel->memory, m_executing_command.m_request_address);
  if (m_executing_command.m_copy_diimmbuf)
    mem_write_u32(&memory, mmio_read32(mmio, &system, ADDRESS_DIIMMBUF), request.buffer_out);

  ios_kernel_reply(kernel, &request.base, static_cast<s32>(result));

  m_has_executing_command = false;

  // DVDInterface is now ready to execute another command,
  // so we start executing a command from the queue if there is one
  if (!u32_deque_empty(&m_commands_to_execute))
  {
    ProcessQueuedIOCtl();
  }
}

IPCReply DIDevice::IOCtlV(const IOCtlVRequest& request)
{
  // IOCtlVs are not queued since they don't (currently) go into DVDInterface and act
  // asynchronously. This does mean that an IOCtlV can be executed while an IOCtl is in progress,
  // which isn't ideal.
  InitializeIfFirstTime();

  if (request.in_vectors[0].size != 0x20)
  {
    ERROR_LOG(IOS_DI, "IOCtlV: Received bad input buffer size %#04x, should be 0x20",
              request.in_vectors[0].size);
    return IPCReply{static_cast<s32>(DIResult::BadArgument)};
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u8 command = mem_read_u8(&memory, request.in_vectors[0].address);
  if (request.request != command)
  {
    WARN_LOG(IOS_DI,
             "IOCtlV: Received conflicting commands: ioctl %#04x, buffer %#04x.  Using ioctlv "
             "command.",
             request.request, (unsigned)command);
  }

  DIResult return_value = DIResult::BadArgument;
  switch (static_cast<DIIoctl>(request.request))
  {
  case DIIoctl::DVDLowOpenPartition:
  {
    if (request.num_in != 3 || request.num_io != 2)
    {
      ERROR_LOG(IOS_DI, "DVDLowOpenPartition: bad vector count %" PRIu64 " in/%" PRIu64 " out",
                (u64)request.num_in, (u64)request.num_io);
      break;
    }
    if (request.in_vectors[1].address != 0)
    {
      ERROR_LOG(IOS_DI,
                "DVDLowOpenPartition with ticket - not implemented, ignoring ticket parameter");
    }
    if (request.in_vectors[2].address != 0)
    {
      ERROR_LOG(IOS_DI,
                "DVDLowOpenPartition with cert chain - not implemented, ignoring certs parameter");
    }

    if (!dvdt_has_disc(&system.GetDVDThread()))
    {
      ERROR_LOG(IOS_DI, "DVDLowOpenPartition: there is no disc");
      return_value = DIResult::DriveError;
      break;
    }

    const u64 partition_offset =
        static_cast<u64>(mem_read_u32(&memory, request.in_vectors[0].address + 4)) << 2;
    ChangePartition(DiscIO::Partition(partition_offset));

    INFO_LOG(IOS_DI, "DVDLowOpenPartition: partition_offset %#011" PRIx64, (u64)partition_offset);

    // Read TMD to the buffer
    auto& dvd_thread = system.GetDVDThread();
    const ES::TMDReader tmd = dvdt_get_tmd(&dvd_thread, m_current_partition);
    size_t raw_tmd_size;
    const u8* const raw_tmd = tmd.GetBytes(&raw_tmd_size);
    mem_copy_to_emu(&memory, request.io_vectors[0].address, raw_tmd, raw_tmd_size);

    ReturnCode es_result =
        GetESDevice(kernel)->DIVerify(tmd, dvdt_get_ticket(&dvd_thread, m_current_partition));
    mem_write_u32(&memory, es_result, request.io_vectors[1].address);

    return_value = DIResult::Success;
    break;
  }
  case DIIoctl::DVDLowGetNoDiscOpenPartitionParams:
    ERROR_LOG(IOS_DI, "DVDLowGetNoDiscOpenPartitionParams - dummied out");
    ios_ioctlv_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_DI, COMMON_LOG_LERROR);
    break;
  case DIIoctl::DVDLowNoDiscOpenPartition:
    ERROR_LOG(IOS_DI, "DVDLowNoDiscOpenPartition - dummied out");
    ios_ioctlv_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_DI, COMMON_LOG_LERROR);
    break;
  case DIIoctl::DVDLowGetNoDiscBufferSizes:
    ERROR_LOG(IOS_DI, "DVDLowGetNoDiscBufferSizes - dummied out");
    ios_ioctlv_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_DI, COMMON_LOG_LERROR);
    break;
  case DIIoctl::DVDLowOpenPartitionWithTmdAndTicket:
    ERROR_LOG(IOS_DI, "DVDLowOpenPartitionWithTmdAndTicket - not implemented");
    break;
  case DIIoctl::DVDLowOpenPartitionWithTmdAndTicketView:
    ERROR_LOG(IOS_DI, "DVDLowOpenPartitionWithTmdAndTicketView - not implemented");
    break;
  default:
    ERROR_LOG(IOS_DI, "Unknown ioctlv %#04x", request.request);
    ios_ioctlv_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_DI, COMMON_LOG_LERROR);
  }
  return IPCReply{static_cast<s32>(return_value)};
}

void DIDevice::ChangePartition(const DiscIO::Partition partition)
{
  m_current_partition = partition;
}

DiscIO::Partition DIDevice::GetCurrentPartition()
{
  auto di = GetDevice();
  // Note that this function is called in Gamecube mode for UpdateRunningGameMetadata,
  // so both cases are hit in normal circumstances.
  if (!di)
    return DiscIO::PARTITION_NONE;
  return di->m_current_partition;
}

void DIDevice::InitializeIfFirstTime()
{
  // Match the behavior of Nintendo's initDvdDriverStage2, which is called the first time
  // an open/ioctl/ioctlv occurs.  This behavior is observable by directly reading the DI registers,
  // so it shouldn't be handled in the constructor.
  // Note that ResetDIRegisters also clears the current partition, which actually normally happens
  // earlier; however, that is not observable.
  // Also, registers are not cleared if syscall_check_di_reset (0x46) returns true (bit 10 of
  // HW_RESETS is set), which is not currently emulated.
  if (!m_has_initialized)
  {
    ResetDIRegisters();
    m_has_initialized = true;
  }
}

void DIDevice::ResetDIRegisters()
{
  // Clear transfer complete and error interrupts (normally r/z, but here we just directly write
  // zero)
  auto& di = GetSystem().GetDVDInterface();
  dvdi_clear_interrupt(&di, DVD::DIInterruptType::TCINT);
  dvdi_clear_interrupt(&di, DVD::DIInterruptType::DEINT);
  // Enable transfer complete and error interrupts, and disable cover interrupt
  dvdi_set_interrupt_enabled(&di, DVD::DIInterruptType::TCINT, true);
  dvdi_set_interrupt_enabled(&di, DVD::DIInterruptType::DEINT, true);
  dvdi_set_interrupt_enabled(&di, DVD::DIInterruptType::CVRINT, false);
  // Close the current partition, if there is one
  ChangePartition(DiscIO::PARTITION_NONE);
}
}  // namespace IOS::HLE
