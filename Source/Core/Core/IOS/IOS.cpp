// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/IOS.h"

#include <algorithm>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/Boot/AncastTypes.h"
#include "Core/Boot/DolReader.h"
#include "Core/Boot/ElfReader.h"
#include "Core/CommonTitles.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/Crypto/AesDevice.h"
#include "Core/IOS/Crypto/Sha.h"
#include "Core/IOS/DI/DI.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/DeviceStub.h"
#include "Core/IOS/DolphinDevice.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/FS/FileSystemProxy.h"
#include "Core/IOS/MIOS.h"
#include "Core/IOS/Network/IP/Top.h"
#include "Core/IOS/Network/KD/NetKDRequest.h"
#include "Core/IOS/Network/KD/NetKDTime.h"
#include "Core/IOS/Network/NCD/Manage.h"
#include "Core/IOS/Network/SSL.h"
#include "Core/IOS/Network/Socket.h"
#include "Core/IOS/Network/WD/Command.h"
#include "Core/IOS/SDIO/SDIOSlot0.h"
#include "Core/IOS/STM/STM.h"
#include "Core/IOS/USB/Bluetooth/BTEmu.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/IOS/USB/OH0/OH0.h"
#include "Core/IOS/USB/OH0/OH0Device.h"
#include "Core/IOS/USB/USB_HID/HIDv4.h"
#include "Core/IOS/USB/USB_HID/HIDv5.h"
#include "Core/IOS/USB/USB_KBD.h"
#include "Core/IOS/USB/USB_VEN/VEN.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/IOS/WFS/WFSI.h"
#include "Core/IOS/WFS/WFSSRV.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "Core/WiiRoot.h"

namespace IOS::HLE
{
constexpr u64 ENQUEUE_REQUEST_FLAG = 0x100000000ULL;
static ct_event_type_t* s_event_enqueue;
static ct_event_type_t* s_event_finish_ppc_bootstrap;
static ct_event_type_t* s_event_finish_ios_boot;

constexpr u32 ADDR_LEGACY_MEM_SIZE = 0x28;
constexpr u32 ADDR_LEGACY_ARENA_LOW = 0x30;
constexpr u32 ADDR_LEGACY_ARENA_HIGH = 0x34;
constexpr u32 ADDR_LEGACY_MEM_SIM_SIZE = 0xf0;

constexpr u32 ADDR_MEM1_SIZE = 0x3100;
constexpr u32 ADDR_MEM1_SIM_SIZE = 0x3104;
constexpr u32 ADDR_MEM1_END = 0x3108;
constexpr u32 ADDR_MEM1_ARENA_BEGIN = 0x310c;
constexpr u32 ADDR_MEM1_ARENA_END = 0x3110;
constexpr u32 ADDR_PH1 = 0x3114;
constexpr u32 ADDR_MEM2_SIZE = 0x3118;
constexpr u32 ADDR_MEM2_SIM_SIZE = 0x311c;
constexpr u32 ADDR_MEM2_END = 0x3120;
constexpr u32 ADDR_MEM2_ARENA_BEGIN = 0x3124;
constexpr u32 ADDR_MEM2_ARENA_END = 0x3128;
constexpr u32 ADDR_PH2 = 0x312c;
constexpr u32 ADDR_IPC_BUFFER_BEGIN = 0x3130;
constexpr u32 ADDR_IPC_BUFFER_END = 0x3134;
constexpr u32 ADDR_HOLLYWOOD_REVISION = 0x3138;
constexpr u32 ADDR_PH3 = 0x313c;
constexpr u32 ADDR_IOS_VERSION = 0x3140;
constexpr u32 ADDR_IOS_DATE = 0x3144;
constexpr u32 ADDR_IOS_RESERVED_BEGIN = 0x3148;
constexpr u32 ADDR_IOS_RESERVED_END = 0x314c;
constexpr u32 ADDR_PH4 = 0x3150;
constexpr u32 ADDR_PH5 = 0x3154;
constexpr u32 ADDR_RAM_VENDOR = 0x3158;
constexpr u32 ADDR_BOOT_FLAG = 0x315c;
constexpr u32 ADDR_APPLOADER_FLAG = 0x315d;
constexpr u32 ADDR_DEVKIT_BOOT_PROGRAM_VERSION = 0x315e;
constexpr u32 ADDR_SYSMENU_SYNC = 0x3160;
constexpr u32 PLACEHOLDER = 0xDEADBEEF;

static bool SetupMemory(memory_manager_t& memory, u64 ios_title_id, MemorySetupType setup_type)
{
  size_t imv_count;
  const MemoryValues* const imvs = GetMemoryValues(&imv_count);
  const MemoryValues* target_imv = nullptr;
  for (size_t i = 0; i < imv_count; i++)
  {
    if (imvs[i].ios_number == static_cast<u16>(ios_title_id & 0xffff))
    {
      target_imv = &imvs[i];
      break;
    }
  }

  if (!target_imv)
  {
    ERROR_LOG(IOS, "Unknown IOS version: %016" PRIx64, (u64)ios_title_id);
    return false;
  }

  if (setup_type == MemorySetupType::IOSReload)
  {
    mem_write_u32(&memory, target_imv->ios_version, ADDR_IOS_VERSION);

    // These values are written by the IOS kernel as part of its boot process (for IOS28 and newer).
    //
    // This works in a slightly different way on a real console: older IOS versions (< IOS28) all
    // have the same range (933E0000 - 93400000), thus they don't write it at boot and just inherit
    // all values. However, the range has changed since IOS28. To make things work properly
    // after a reload, newer IOSes always write the legacy range before loading an IOS kernel;
    // the new IOS either updates the range (>= IOS28) or inherits it (< IOS28).
    //
    // We can skip this convoluted process and just write the correct range directly.
    mem_write_u32(&memory, target_imv->mem2_physical_size, ADDR_MEM2_SIZE);
    mem_write_u32(&memory, target_imv->mem2_simulated_size, ADDR_MEM2_SIM_SIZE);
    mem_write_u32(&memory, target_imv->mem2_end, ADDR_MEM2_END);
    mem_write_u32(&memory, target_imv->mem2_arena_begin, ADDR_MEM2_ARENA_BEGIN);
    mem_write_u32(&memory, target_imv->mem2_arena_end, ADDR_MEM2_ARENA_END);
    mem_write_u32(&memory, target_imv->ipc_buffer_begin, ADDR_IPC_BUFFER_BEGIN);
    mem_write_u32(&memory, target_imv->ipc_buffer_end, ADDR_IPC_BUFFER_END);
    mem_write_u32(&memory, target_imv->ios_reserved_begin, ADDR_IOS_RESERVED_BEGIN);
    mem_write_u32(&memory, target_imv->ios_reserved_end, ADDR_IOS_RESERVED_END);

    RAMOverrideForIOSMemoryValues(memory, setup_type);
    return true;
  }

  // This region is typically used to store constants (e.g. game ID, console type, ...)
  // and system information (see below).
  constexpr u32 LOW_MEM1_REGION_START = 0;
  constexpr u32 LOW_MEM1_REGION_SIZE = 0x3fff;
  mem_memset(&memory, LOW_MEM1_REGION_START, 0, LOW_MEM1_REGION_SIZE);

  mem_write_u32(&memory, target_imv->mem1_physical_size, ADDR_MEM1_SIZE);
  mem_write_u32(&memory, target_imv->mem1_simulated_size, ADDR_MEM1_SIM_SIZE);
  mem_write_u32(&memory, target_imv->mem1_end, ADDR_MEM1_END);
  mem_write_u32(&memory, target_imv->mem1_arena_begin, ADDR_MEM1_ARENA_BEGIN);
  mem_write_u32(&memory, target_imv->mem1_arena_end, ADDR_MEM1_ARENA_END);
  mem_write_u32(&memory, PLACEHOLDER, ADDR_PH1);
  mem_write_u32(&memory, target_imv->mem2_physical_size, ADDR_MEM2_SIZE);
  mem_write_u32(&memory, target_imv->mem2_simulated_size, ADDR_MEM2_SIM_SIZE);
  mem_write_u32(&memory, target_imv->mem2_end, ADDR_MEM2_END);
  mem_write_u32(&memory, target_imv->mem2_arena_begin, ADDR_MEM2_ARENA_BEGIN);
  mem_write_u32(&memory, target_imv->mem2_arena_end, ADDR_MEM2_ARENA_END);
  mem_write_u32(&memory, PLACEHOLDER, ADDR_PH2);
  mem_write_u32(&memory, target_imv->ipc_buffer_begin, ADDR_IPC_BUFFER_BEGIN);
  mem_write_u32(&memory, target_imv->ipc_buffer_end, ADDR_IPC_BUFFER_END);
  mem_write_u32(&memory, target_imv->hollywood_revision, ADDR_HOLLYWOOD_REVISION);
  mem_write_u32(&memory, PLACEHOLDER, ADDR_PH3);
  mem_write_u32(&memory, target_imv->ios_version, ADDR_IOS_VERSION);
  mem_write_u32(&memory, target_imv->ios_date, ADDR_IOS_DATE);
  mem_write_u32(&memory, target_imv->ios_reserved_begin, ADDR_IOS_RESERVED_BEGIN);
  mem_write_u32(&memory, target_imv->ios_reserved_end, ADDR_IOS_RESERVED_END);
  mem_write_u32(&memory, PLACEHOLDER, ADDR_PH4);
  mem_write_u32(&memory, PLACEHOLDER, ADDR_PH5);
  mem_write_u32(&memory, target_imv->ram_vendor, ADDR_RAM_VENDOR);
  mem_write_u8(&memory, 0xDE, ADDR_BOOT_FLAG);
  mem_write_u8(&memory, 0xAD, ADDR_APPLOADER_FLAG);
  mem_write_u16(&memory, 0xBEEF, ADDR_DEVKIT_BOOT_PROGRAM_VERSION);
  mem_write_u32(&memory, target_imv->sysmenu_sync, ADDR_SYSMENU_SYNC);

  mem_write_u32(&memory, target_imv->mem1_physical_size, ADDR_LEGACY_MEM_SIZE);
  mem_write_u32(&memory, target_imv->mem1_arena_begin, ADDR_LEGACY_ARENA_LOW);
  mem_write_u32(&memory, target_imv->mem1_arena_end, ADDR_LEGACY_ARENA_HIGH);
  mem_write_u32(&memory, target_imv->mem1_simulated_size, ADDR_LEGACY_MEM_SIM_SIZE);

  RAMOverrideForIOSMemoryValues(memory, setup_type);
  return true;
}

// On a real console, the Starlet resets the PPC and holds it in reset limbo
// by asserting the PPC's HRESET signal (via HW_RESETS).
// We will simulate that by resetting MSR and putting the PPC into an infinite loop.
// The memory write will not be observable since the PPC is not running any code...
static void ResetAndPausePPC(Core::System& system)
{
  // This should be cleared when the PPC is released so that the write is not observable.
  auto& memory = system.GetMemory();
  power_pc_t* const power_pc = system.GetPowerPC();

  mem_write_u32(&memory, 0x48000000, 0x00000000);  // b 0x0
  ppc_reset(power_pc);
  power_pc->ppc_state.pc = 0;
}

static void ReleasePPC(Core::System& system)
{
  mem_write_u32(&system.GetMemory(), 0, 0);

  // HLE the bootstub that jumps to 0x3400.
  // NAND titles start with address translation off at 0x3400 (via the PPC bootstub)
  // The state of other CPU registers (like the BAT registers) doesn't matter much
  // because the realmode code at 0x3400 initializes everything itself anyway.
  system.GetPPCState().pc = 0x3400;
}

static void ReleasePPCAncast(Core::System& system)
{
  mem_write_u32(&system.GetMemory(), 0, 0);

  // On a real console the Espresso verifies and decrypts the Ancast image,
  // then jumps to the decrypted ancast body.
  // The Ancast loader already did this, so just jump to the decrypted body.
  system.GetPPCState().pc = ESPRESSO_ANCAST_LOCATION_VIRT + sizeof(EspressoAncastHeader);
}

void RAMOverrideForIOSMemoryValues(memory_manager_t& memory, MemorySetupType setup_type)
{
  // Don't touch anything if the feature isn't enabled.
  if (!config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE) &&
      SConfig::GetInstance().GetSimulatedMemorySize() <= Memory::MEM1_SIZE_RETAIL)
  {
    return;
  }

  // Some unstated constants that can be inferred.
  const u32 ipc_buffer_size =
      mem_read_u32(&memory, ADDR_IPC_BUFFER_END) - mem_read_u32(&memory, ADDR_IPC_BUFFER_BEGIN);
  const u32 ios_reserved_size =
      mem_read_u32(&memory, ADDR_IOS_RESERVED_END) - mem_read_u32(&memory, ADDR_IOS_RESERVED_BEGIN);

  const u32 mem1_physical_size = memory.ram_size_real;
  const u32 mem1_simulated_size = memory.ram_size_real;
  const u32 mem1_end = Memory::MEM1_BASE_ADDR + mem1_simulated_size;
  const u32 mem1_arena_begin = 0;
  const u32 mem1_arena_end = mem1_end;
  const u32 mem2_physical_size = memory.exram_size_real;
  const u32 mem2_simulated_size = memory.exram_size_real;
  const u32 mem2_end = Memory::MEM2_BASE_ADDR + mem2_simulated_size - ios_reserved_size;
  const u32 mem2_arena_begin = Memory::MEM2_BASE_ADDR + 0x800U;
  const u32 mem2_arena_end = mem2_end - ipc_buffer_size;
  const u32 ipc_buffer_begin = mem2_arena_end;
  const u32 ipc_buffer_end = mem2_end;
  const u32 ios_reserved_begin = mem2_end;
  const u32 ios_reserved_end = Memory::MEM2_BASE_ADDR + mem2_simulated_size;

  if (setup_type == MemorySetupType::Full)
  {
    // Overwriting these after the game's apploader sets them would be bad
    mem_write_u32(&memory, mem1_physical_size, ADDR_MEM1_SIZE);
    mem_write_u32(&memory, mem1_simulated_size, ADDR_MEM1_SIM_SIZE);
    mem_write_u32(&memory, mem1_end, ADDR_MEM1_END);
    mem_write_u32(&memory, mem1_arena_begin, ADDR_MEM1_ARENA_BEGIN);
    mem_write_u32(&memory, mem1_arena_end, ADDR_MEM1_ARENA_END);

    mem_write_u32(&memory, mem1_physical_size, ADDR_LEGACY_MEM_SIZE);
    mem_write_u32(&memory, mem1_arena_begin, ADDR_LEGACY_ARENA_LOW);
    mem_write_u32(&memory, mem1_arena_end, ADDR_LEGACY_ARENA_HIGH);
    mem_write_u32(&memory, mem1_simulated_size, ADDR_LEGACY_MEM_SIM_SIZE);
  }
  mem_write_u32(&memory, mem2_physical_size, ADDR_MEM2_SIZE);
  mem_write_u32(&memory, mem2_simulated_size, ADDR_MEM2_SIM_SIZE);
  mem_write_u32(&memory, mem2_end, ADDR_MEM2_END);
  mem_write_u32(&memory, mem2_arena_begin, ADDR_MEM2_ARENA_BEGIN);
  mem_write_u32(&memory, mem2_arena_end, ADDR_MEM2_ARENA_END);
  mem_write_u32(&memory, ipc_buffer_begin, ADDR_IPC_BUFFER_BEGIN);
  mem_write_u32(&memory, ipc_buffer_end, ADDR_IPC_BUFFER_END);
  mem_write_u32(&memory, ios_reserved_begin, ADDR_IOS_RESERVED_BEGIN);
  mem_write_u32(&memory, ios_reserved_end, ADDR_IOS_RESERVED_END);
}

void WriteReturnValue(memory_manager_t& memory, s32 value, u32 address)
{
  mem_write_u32(&memory, static_cast<u32>(value), address);
}

Kernel::Kernel(IOSC::ConsoleType console_type) : m_iosc(console_type)
{
  // Until the Wii root and NAND path stuff is entirely managed by IOS and made non-static,
  // using more than one IOS instance at a time is not supported.
  ASSERT(Core::System::GetInstance().GetIOS() == nullptr);

  m_is_responsible_for_nand_root = !Core::WiiRootIsInitialized();
  if (m_is_responsible_for_nand_root)
    Core::InitializeWiiRoot();

  m_fs = FS::MakeFileSystem(IOS::HLE::FS::Location::Session);
  ASSERT(m_fs);

  m_fs_core = new FSCore(*this);
  m_es_core = new ESCore(*this);
}

Kernel::~Kernel()
{
  delete m_es_core;
  delete m_fs_core;
  delete m_fs;
  if (m_is_responsible_for_nand_root)
    Core::ShutdownWiiRoot();
}

Kernel::Kernel(u64 title_id) : m_title_id(title_id)
{
}

EmulationKernel::EmulationKernel(Core::System& system, u64 title_id)
    : Kernel(title_id), m_system(system)
{
  u32_deque_init(&m_request_queue, 32);
  u32_deque_init(&m_reply_queue, 32);
  INFO_LOG(IOS, "Starting IOS %016" PRIx64, (u64)title_id);

  if (!SetupMemory(m_system.GetMemory(), title_id, MemorySetupType::IOSReload))
    WARN_LOG(IOS, "No information about this IOS -- cannot set up memory values");

  if (title_id == Titles::MIOS)
  {
    MIOS::Load(m_system);
    return;
  }

  m_fs = FS::MakeFileSystem(IOS::HLE::FS::Location::Session);
  ASSERT(m_fs);

  AddDevice(new AesDevice(*this, "/dev/aes"));
  AddDevice(new ShaDevice(*this, "/dev/sha"));

  m_fs_core = new FSCore(*this);
  AddDevice(new FSDevice(*this, *m_fs_core, "/dev/fs"));
  m_es_core = new ESCore(*this);
  AddDevice(new ESDevice(*this, *m_es_core, "/dev/es"));

  AddStaticDevices();
}

EmulationKernel::~EmulationKernel()
{
  ct_remove_all_events(&m_system.GetCoreTiming(), s_event_enqueue);

  // Descriptors' own devices first, then the static ones newest first: none outlives a device it
  // uses.
  for (u32 i = 0; i < IPC_MAX_FDS; i++)
    SetDescriptor(i, nullptr);
  while (m_device_count != 0)
  {
    u32 newest = 0;
    for (u32 i = 1; i < m_device_count; i++)
    {
      if (m_devices[i].created > m_devices[newest].created)
        newest = i;
    }
    delete m_devices[newest].device;
    m_device_count--;
    std::memmove(&m_devices[newest], &m_devices[newest + 1],
                 (m_device_count - newest) * sizeof(m_devices[0]));
  }
  delete m_socket_manager;
  m_socket_manager = nullptr;
  u32_deque_free(&m_reply_queue);
  u32_deque_free(&m_request_queue);
}

// The title ID is a u64 where the first 32 bits are used for the title type.
// For IOS title IDs, the type will always be 00000001 (system), and the lower 32 bits
// are used for the IOS major version -- which is what we want here.
u32 Kernel::GetVersion() const
{
  return static_cast<u32>(m_title_id);
}

FS::FileSystem* Kernel::GetFS()
{
  return m_fs;
}

FSCore& Kernel::GetFSCore()
{
  return *m_fs_core;
}

ESCore& Kernel::GetESCore()
{
  return *m_es_core;
}

ESDevice* EmulationKernel::GetESDevice()
{
  Device* const device = GetDeviceByName("/dev/es");
  ASSERT(device);
  return static_cast<ESDevice*>(device);
}

WiiSockMan* EmulationKernel::GetSocketManager()
{
  return m_socket_manager;
}

// Since we don't have actual processes, we keep track of only the PPC's UID/GID.
// These functions roughly correspond to syscalls 0x2b, 0x2c, 0x2d, 0x2e (though only for the PPC).
void EmulationKernel::SetUidForPPC(u32 uid)
{
  m_ppc_uid = uid;
}

u32 EmulationKernel::GetUidForPPC() const
{
  return m_ppc_uid;
}

void EmulationKernel::SetGidForPPC(u16 gid)
{
  m_ppc_gid = gid;
}

u16 EmulationKernel::GetGidForPPC() const
{
  return m_ppc_gid;
}

// The file, in memory from malloc() for the caller to free; nullptr when it cannot be read or
// is larger than a nonzero max_size.
static u8* ReadBootContent(FSCore& fs, const char* path, size_t max_size, size_t* size,
                           Ticks ticks = {})
{
  const auto fd = fs.Open(0, 0, path, FS::Mode::Read, ticks);
  u8* buffer;
  if (fd.Get() < 0)
    return nullptr;

  HLE::FS::FileStatus status{};
  fs.GetFileStatus(fd.Get(), &status, ticks);
  const size_t file_size = status.size;
  if (!file_size || (max_size != 0 && file_size > max_size))
    return nullptr;

  buffer = static_cast<u8*>(std::malloc(file_size));
  if (!buffer)
    return nullptr;
  if (!fs.Read(fd.Get(), buffer, file_size, ticks))
  {
    std::free(buffer);
    return nullptr;
  }
  *size = file_size;
  return buffer;
}

// This corresponds to syscall 0x41, which loads a binary from the NAND and bootstraps the PPC.
// Unlike 0x42, IOS will set up some constants in memory before booting the PPC.
bool EmulationKernel::BootstrapPPC(const char* boot_content_path)
{
  // Seeking and processing overhead is ignored as most time is spent reading from the NAND.
  u64 ticks = 0;

  size_t dol_size = 0;
  u8* const dol_bytes = ReadBootContent(GetFSCore(), boot_content_path, 0, &dol_size, &ticks);
  const DolReader dol{dol_bytes, dol_size, true};

  if (!dol.IsValid())
    return false;

  if (!SetupMemory(m_system.GetMemory(), m_title_id, MemorySetupType::Full))
    return false;

  // Reset the PPC and pause its execution until we're ready.
  ResetAndPausePPC(m_system);

  if (dol.IsAncast())
    INFO_LOG(IOS, "BootstrapPPC: Loading ancast image");

  if (!dol.LoadIntoMemory(m_system))
    return false;

  INFO_LOG(IOS, "BootstrapPPC: %s", boot_content_path);
  ct_schedule_event(&m_system.GetCoreTiming(), ticks, s_event_finish_ppc_bootstrap, dol.IsAncast(),
                    CT_FROM_CPU);
  return true;
}

// An ARM boot binary: a header, then the ELF the PPC side loads.
struct ARMBinary final
{
  ARMBinary(u8* bytes, size_t size) : m_bytes(bytes), m_size(bytes ? size : 0) {}
  ~ARMBinary() { std::free(m_bytes); }
  ARMBinary(const ARMBinary&) = delete;
  ARMBinary& operator=(const ARMBinary&) = delete;

  bool IsValid() const
  {
    // The header is at least 0x10.
    if (m_size < 0x10)
      return false;
    return m_size >= u64(GetHeaderSize()) + GetElfOffset() + GetElfSize();
  }

  // The ELF where it lies in the binary, for a reader to rewrite in place.
  u8* GetElf() { return m_bytes + GetHeaderSize() + GetElfOffset(); }

  u32 GetHeaderSize() const { return common_read_be32(m_bytes); }
  u32 GetElfOffset() const { return common_read_be32(m_bytes + 0x4); }
  u32 GetElfSize() const { return common_read_be32(m_bytes + 0x8); }

private:
  u8* m_bytes;
  size_t m_size;
};

static void FinishIOSBoot(Core::System& system, u64 ios_title_id)
{
  // Shut down the active IOS first before switching to the new one.
  system.SetIOS(nullptr);
  system.SetIOS(new EmulationKernel(system, ios_title_id));
}

static constexpr u64 GetIOSBootTicks(u32 version)
{
  // Older IOS versions are monolithic so the main ELF is much larger and takes longer to load.
  if (version < 28)
    return ST_TB_TICKS(16000000);
  return ST_TB_TICKS(2600000);
}

// Similar to syscall 0x42 (ios_boot); this is used to change the current active IOS.
// IOS writes the new version to 0x3140 before restarting, but it does *not* poke any
// of the other constants to the memory. Warning: this resets the kernel instance.
//
// Passing a boot content path is optional because we do not require IOSes
// to be installed at the moment. If one is passed, the boot binary must exist
// on the NAND, or the call will fail like on a Wii.
bool EmulationKernel::BootIOS(const u64 ios_title_id, HangPPC hang_ppc,
                              const char* boot_content_path)
{
  // IOS suspends regular PPC<->ARM IPC before loading a new IOS.
  // IPC is not resumed if the boot fails for any reason.
  m_ipc_paused = true;

  if (boot_content_path[0])
  {
    // Load the ARM binary to memory (if possible).
    // Because we do not actually emulate the Starlet, only load the sections that are in MEM1.

    size_t binary_size = 0;
    u8* const binary_bytes = ReadBootContent(GetFSCore(), boot_content_path, 0xB00000, &binary_size);
    ARMBinary binary{binary_bytes, binary_size};
    if (!binary.IsValid())
      return false;

    ElfReader elf{binary.GetElf(), binary.GetElfSize(), false};
    if (!elf.LoadIntoMemory(m_system, true))
      return false;
  }

  if (hang_ppc == HangPPC::Yes)
    ResetAndPausePPC(m_system);

  if (Core::IsRunning(m_system))
  {
    ct_schedule_event(&m_system.GetCoreTiming(), GetIOSBootTicks(GetVersion()),
                      s_event_finish_ios_boot, ios_title_id, CT_FROM_CPU);
  }
  else
  {
    FinishIOSBoot(m_system, ios_title_id);
  }

  return true;
}

void EmulationKernel::InitIPC()
{
  if (Core::IsUninitialized(m_system))
    return;

  INFO_LOG(IOS, "IPC initialised.");
  wii_ipc_generate_ack(&m_system.GetWiiIPC(), 0);
}

void EmulationKernel::AddDevice(Device* device)
{
  ASSERT(device->GetDeviceType() == Device::DeviceType::Static);
  const char* const name = device->GetDeviceName();

  // The first entry not ordered before name.
  u32 index = 0;
  while (index != m_device_count &&
         std::strcmp(m_devices[index].device->GetDeviceName(), name) < 0)
  {
    index++;
  }

  if (index != m_device_count &&
      std::strcmp(m_devices[index].device->GetDeviceName(), name) == 0)
  {
    delete m_devices[index].device;
  }
  else
  {
    ASSERT(m_device_count < MAX_DEVICES);
    std::memmove(&m_devices[index + 1], &m_devices[index],
                 (m_device_count - index) * sizeof(m_devices[0]));
    m_device_count++;
  }
  m_devices[index].device = device;
  m_devices[index].created = m_devices_created++;
}

void EmulationKernel::SetDescriptor(u32 fd, Device* device)
{
  Device* const old = m_fdmap[fd];
  m_fdmap[fd] = device;
  if (old && old != device && old->GetDeviceType() == Device::DeviceType::OH0)
    delete old;
}

void EmulationKernel::AddStaticDevices()
{
  const Feature features = GetFeatures(GetVersion());

  // Dolphin-specific device for letting homebrew access and alter emulator state.
  AddDevice(new DolphinDevice(*this, "/dev/dolphin"));

  // OH1 (Bluetooth)
  AddDevice(new DeviceStub(*this, "/dev/usb/oh1"));
  if (!config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    AddDevice(new BluetoothEmuDevice(*this, "/dev/usb/oh1/57e/305"));
  else
    AddDevice(new BluetoothRealDevice(*this, "/dev/usb/oh1/57e/305"));

  // Other core modules
  AddDevice(new STMImmediateDevice(*this, "/dev/stm/immediate"));
  AddDevice(new STMEventHookDevice(*this, "/dev/stm/eventhook"));
  AddDevice(new DIDevice(*this, "/dev/di"));
  AddDevice(new SDIOSlot0Device(*this, "/dev/sdio/slot0"));
  AddDevice(new DeviceStub(*this, "/dev/sdio/slot1"));

  // Network modules
  if (HasFeature(features, Feature::KD) || HasFeature(features, Feature::SO) ||
      HasFeature(features, Feature::SSL))
  {
    m_socket_manager = new IOS::HLE::WiiSockMan(*this);
  }
  if (HasFeature(features, Feature::KD))
  {
    NetKDTimeDevice* const time_device = new NetKDTimeDevice(*this, "/dev/net/kd/time");
    AddDevice(time_device);
    AddDevice(new NetKDRequestDevice(*this, "/dev/net/kd/request", time_device));
  }
  if (HasFeature(features, Feature::NCD))
  {
    AddDevice(new NetNCDManageDevice(*this, "/dev/net/ncd/manage"));
  }
  if (HasFeature(features, Feature::WiFi))
  {
    AddDevice(new NetWDCommandDevice(*this, "/dev/net/wd/command"));
  }
  if (HasFeature(features, Feature::SO))
  {
    AddDevice(new NetIPTopDevice(*this, "/dev/net/ip/top"));
  }
  if (HasFeature(features, Feature::SSL))
  {
    AddDevice(new NetSSLDevice(*this, "/dev/net/ssl"));
  }

  // USB modules
  // OH0 is unconditionally added because this device path is registered in all cases.
  AddDevice(new OH0(*this, "/dev/usb/oh0"));
  if (HasFeature(features, Feature::NewUSB))
  {
    AddDevice(new USB_HIDv5(*this, "/dev/usb/hid"));
    AddDevice(new USB_VEN(*this, "/dev/usb/ven"));

    // TODO(IOS): register /dev/usb/usb, /dev/usb/msc, /dev/usb/hub and /dev/usb/ehc
    //            as stubs that return IPC_EACCES.
  }
  else
  {
    if (HasFeature(features, Feature::USB_HIDv4))
      AddDevice(new USB_HIDv4(*this, "/dev/usb/hid"));
    if (HasFeature(features, Feature::USB_KBD))
      AddDevice(new USB_KBD(*this, "/dev/usb/kbd"));
  }

  if (HasFeature(features, Feature::WFS))
  {
    AddDevice(new WFSSRVDevice(*this, "/dev/usb/wfssrv"));
    AddDevice(new WFSIDevice(*this, "/dev/wfsi"));
  }
}

s32 EmulationKernel::GetFreeDeviceID()
{
  for (u32 i = 0; i < IPC_MAX_FDS; i++)
  {
    if (m_fdmap[i] == nullptr)
    {
      return i;
    }
  }

  return -1;
}

Device* EmulationKernel::GetDeviceByName(const char* device_name)
{
  u32 low = 0;
  u32 high = m_device_count;
  while (low < high)
  {
    const u32 mid = low + (high - low) / 2;
    const int order = std::strcmp(m_devices[mid].device->GetDeviceName(), device_name);
    if (order == 0)
      return m_devices[mid].device;
    if (order < 0)
      low = mid + 1;
    else
      high = mid;
  }
  return nullptr;
}

Device* EmulationKernel::GetDeviceByFileDescriptor(const u32 fd)
{
  if (fd < IPC_MAX_FDS)
    return m_fdmap[fd];

  switch (fd)
  {
  case 0x10000:
    return GetDeviceByName("/dev/aes");
  case 0x10001:
    return GetDeviceByName("/dev/sha");
  default:
    return nullptr;
  }
}

// Returns the FD for the newly opened device (on success) or an error code.
IPCReply EmulationKernel::OpenDevice(OpenRequest& request)
{
  const s32 new_fd = GetFreeDeviceID();
  INFO_LOG(IOS, "Opening %s (mode %d, fd %d)", request.path, std::to_underlying(request.flags),
           new_fd);
  if (new_fd < 0 || new_fd >= IPC_MAX_FDS)
  {
    ERROR_LOG(IOS, "Couldn't get a free fd, too many open files");
    return IPCReply{IPC_EMAX, ST_TB_TICKS(5000)};
  }
  request.fd = new_fd;

  Device* device = nullptr;
  if (std::strncmp(request.path, "/dev/usb/oh0/", 13) == 0 && !GetDeviceByName(request.path) &&
      !HasFeature(GetVersion(), Feature::NewUSB))
  {
    // Owned by the descriptor once it opens.
    device = new OH0Device(*this, request.path);
  }
  else if (std::strncmp(request.path, "/dev/", 5) == 0)
  {
    device = GetDeviceByName(request.path);
  }
  else if (request.path[0] == '/')
  {
    device = GetDeviceByName("/dev/fs");
  }

  if (!device)
  {
    static const char* const cios_devices[] = {"/dev/flash", "/dev/mload", "/dev/sdio/sdhc",
                                               "/dev/usb123", "/dev/usb2"};
    bool is_cios_device = false;
    for (const char* cios_device : cios_devices)
    {
      if (std::strcmp(request.path, cios_device) == 0)
        is_cios_device = true;
    }
    if (is_cios_device)
      WARN_LOG(IOS, "Possible anti-piracy check for cIOS device %s", request.path);
    else
      ERROR_LOG(IOS, "Unknown device: %s", request.path);
    return IPCReply{IPC_ENOENT, ST_TB_TICKS(3700)};
  }

  IPCReply result = device->Open(request);
  if (result.has_reply && result.return_value >= IPC_SUCCESS)
  {
    SetDescriptor(new_fd, device);
    result.return_value = new_fd;
  }
  else if (device->GetDeviceType() == Device::DeviceType::OH0)
  {
    delete device;
  }
  return result;
}

IPCReply EmulationKernel::HandleIPCCommand(const Request& request)
{
  if (request.command < IPC_CMD_OPEN || request.command > IPC_CMD_IOCTLV)
    return IPCReply{IPC_EINVAL, ST_TB_TICKS(978)};

  if (request.command == IPC_CMD_OPEN)
  {
    OpenRequest open_request{GetSystem(), request.address};
    return OpenDevice(open_request);
  }

  Device* const device = GetDeviceByFileDescriptor(request.fd);
  if (!device)
    return IPCReply{IPC_EINVAL, ST_TB_TICKS(550)};

  IPCReply ret = IPCReply::None();

  switch (request.command)
  {
  case IPC_CMD_CLOSE:
    // The descriptor may hold the only reference to the device, so close it before letting go.
    ret = device->Close(request.fd);
    // if the fd is not a special IOS FD, we need to reset it too
    if (request.fd < IPC_MAX_FDS)
      SetDescriptor(request.fd, nullptr);
    break;
  case IPC_CMD_READ:
    ret = device->Read(ReadWriteRequest{GetSystem(), request.address});
    break;
  case IPC_CMD_WRITE:
    ret = device->Write(ReadWriteRequest{GetSystem(), request.address});
    break;
  case IPC_CMD_SEEK:
    ret = device->Seek(SeekRequest{GetSystem(), request.address});
    break;
  case IPC_CMD_IOCTL:
    ret = device->IOCtl(IOCtlRequest{GetSystem(), request.address});
    break;
  case IPC_CMD_IOCTLV:
    ret = device->IOCtlV(IOCtlVRequest{GetSystem(), request.address});
    break;
  default:
    ASSERT_MSG(IOS, false, "Unexpected command: %#x", std::to_underlying(request.command));
    ret = IPCReply{IPC_EINVAL, ST_TB_TICKS(978)};
    break;
  }


  return ret;
}

void EmulationKernel::ExecuteIPCCommand(const u32 address)
{
  Request request{GetSystem(), address};
  IPCReply result = HandleIPCCommand(request);

  if (!result.has_reply)
    return;

  // Ensure replies happen in order
  auto& core_timing = GetSystem().GetCoreTiming();
  const s64 ticks_until_last_reply = m_last_reply_time - ct_ticks(&core_timing);
  if (ticks_until_last_reply > 0)
    result.reply_delay_ticks += ticks_until_last_reply;
  m_last_reply_time = ct_ticks(&core_timing) + result.reply_delay_ticks;

  EnqueueIPCReply(request, result.return_value, result.reply_delay_ticks);
}

// Happens AS SOON AS IPC gets a new pointer!
void EmulationKernel::EnqueueIPCRequest(u32 address)
{
  // Based on hardware tests, IOS takes between 5µs and 10µs to acknowledge an IPC request.
  // Console 1: 456 TB ticks before ACK
  // Console 2: 658 TB ticks before ACK
  ct_schedule_event(&GetSystem().GetCoreTiming(), ST_TB_TICKS(500), s_event_enqueue,
                    address | ENQUEUE_REQUEST_FLAG, CT_FROM_CPU);
}

// Called to send a reply to an IOS syscall
void EmulationKernel::EnqueueIPCReply(const Request& request, const s32 return_value,
                                      s64 cycles_in_future, ct_from_t from)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, static_cast<u32>(return_value), request.address + 4);
  // IOS writes back the command that was responded to in the FD field.
  mem_write_u32(&memory, request.command, request.address + 8);
  // IOS also overwrites the command type with the reply type.
  mem_write_u32(&memory, IPC_REPLY, request.address);
  ct_schedule_event(&system.GetCoreTiming(), cycles_in_future, s_event_enqueue, request.address,
                    from);
}

void EmulationKernel::HandleIPCEvent(u64 userdata)
{
  const u32 address = static_cast<u32>(userdata);
  if (userdata & ENQUEUE_REQUEST_FLAG)
    u32_deque_push_back_growing(&m_request_queue, &address);
  else
    u32_deque_push_back_growing(&m_reply_queue, &address);

  UpdateIPC();
}

void EmulationKernel::UpdateIPC()
{
  wii_ipc_t* const wii_ipc = &m_system.GetWiiIPC();
  if (m_ipc_paused || !wii_ipc_is_ready(wii_ipc))
    return;

  if (!u32_deque_empty(&m_request_queue))
  {
    const u32 command = *u32_deque_front(&m_request_queue);
    wii_ipc_clear_x1(wii_ipc);
    wii_ipc_generate_ack(wii_ipc, command);
    u32_deque_pop_front(&m_request_queue);
    ExecuteIPCCommand(command);
    return;
  }

  if (!u32_deque_empty(&m_reply_queue))
  {
    const u32 reply = *u32_deque_front(&m_reply_queue);
    wii_ipc_generate_reply(wii_ipc, reply);
    DEBUG_LOG(IOS, "<<-- Reply to IPC Request @ %#010x", reply);
    u32_deque_pop_front(&m_reply_queue);
    return;
  }
}

void EmulationKernel::UpdateDevices()
{
  // Check if a hardware device must be updated
  for (u32 i = 0; i < m_device_count; i++)
  {
    if (m_devices[i].device->IsOpened())
    {
      m_devices[i].device->Update();
    }
  }
}

void EmulationKernel::DoState(pointer_wrap_t* p)
{
  DO_RETRO_DEQUE(p, u32_deque, &m_request_queue);
  DO_RETRO_DEQUE(p, u32_deque, &m_reply_queue);
  POINTER_WRAP_DO(p, m_last_reply_time);
  pointer_wrap_do_bool(p, &m_ipc_paused);
  POINTER_WRAP_DO(p, m_title_id);
  POINTER_WRAP_DO(p, m_ppc_uid);
  POINTER_WRAP_DO(p, m_ppc_gid);

  m_iosc.DoState(p);
  m_fs->DoState(p);

  if (m_title_id == Titles::MIOS)
    return;

  if (m_socket_manager)
    m_socket_manager->DoState(p);

  for (u32 i = 0; i < m_device_count; i++)
    m_devices[i].device->DoState(p);

  if (pointer_wrap_is_read(p))
  {
    for (u32 i = 0; i < IPC_MAX_FDS; i++)
    {
      u32 exists = 0;
      POINTER_WRAP_DO(p, exists);
      if (exists)
      {
        auto device_type = Device::DeviceType::Static;
        POINTER_WRAP_DO(p, device_type);
        switch (device_type)
        {
        case Device::DeviceType::Static:
        {
          char device_name[64];
          pointer_wrap_do_cstring(p, device_name, sizeof(device_name));
          SetDescriptor(i, GetDeviceByName(device_name));
          break;
        }
        case Device::DeviceType::OH0:
        {
          OH0Device* const device = new OH0Device(*this, "");
          SetDescriptor(i, device);
          device->DoState(p);
          break;
        }
        }
      }
    }
  }
  else
  {
    for (Device* descriptor : m_fdmap)
    {
      u32 exists = descriptor ? 1 : 0;
      POINTER_WRAP_DO(p, exists);
      if (exists)
      {
        auto device_type = descriptor->GetDeviceType();
        POINTER_WRAP_DO(p, device_type);
        if (device_type == Device::Device::DeviceType::Static)
        {
          // written, which leaves it as it is
          pointer_wrap_do_cstring(p, const_cast<char*>(descriptor->GetDeviceName()), 0);
        }
        else
        {
          descriptor->DoState(p);
        }
      }
    }
  }
}

IOSC& Kernel::GetIOSC()
{
  return m_iosc;
}

static void FinishPPCBootstrap(Core::System& system, u64 userdata, s64 cycles_late)
{
  // See Kernel::BootstrapPPC
  const bool is_ancast = userdata == 1;
  if (is_ancast)
    ReleasePPCAncast(system);
  else
    ReleasePPC(system);

  ASSERT(core_is_cpu_thread());
  SConfig::OnTitleDirectlyBooted();

  INFO_LOG(IOS, "Bootstrapping done.");
}

void Init(Core::System& system)
{
  auto& core_timing = system.GetCoreTiming();

  s_event_enqueue =
      ct_register_event(&core_timing, "IPCEvent", [](Core::System& system_, u64 userdata, s64) {
        auto* ios = system_.GetIOS();
        if (ios)
          ios->HandleIPCEvent(userdata);
      });

  ESDevice::InitializeEmulationState(core_timing);

  s_event_finish_ppc_bootstrap =
      ct_register_event(&core_timing, "IOSFinishPPCBootstrap", FinishPPCBootstrap);

  s_event_finish_ios_boot = ct_register_event(
      &core_timing, "IOSFinishIOSBoot",
      [](Core::System& system_, u64 ios_title_id, s64) { FinishIOSBoot(system_, ios_title_id); });

  DIDevice::s_finish_executing_di_command =
      ct_register_event(&core_timing, "FinishDICommand", DIDevice::FinishDICommandCallback);

  // Start with IOS80 to simulate part of the Wii boot process.
  system.SetIOS(new EmulationKernel(system, Titles::SYSTEM_MENU_IOS));
  // On a Wii, boot2 launches the system menu IOS, which then launches the system menu
  // (which bootstraps the PPC). Bootstrapping the PPC results in memory values being set up.
  // This means that the constants in the 0x3100 region are always set up by the time
  // a game is launched. This is necessary because booting games from the game list skips
  // a significant part of a Wii's boot process.
  SetupMemory(system.GetMemory(), Titles::SYSTEM_MENU_IOS, MemorySetupType::Full);
}

void Shutdown(Core::System& system)
{
  system.SetIOS(nullptr);
  ESDevice::FinalizeEmulationState();
}

// Based on a hardware test, a device takes at least ~2700 ticks to reply to an IPC request.
// Depending on how much work a command performs, this can take much longer (10000+)
// especially if the NAND filesystem is accessed.
//
// Because we currently don't emulate timing very accurately, we should not return
// the minimum possible reply time (~960 ticks from the kernel or ~2700 from devices)
// but an average value, otherwise we are going to be much too fast in most cases.
IPCReply::IPCReply(s32 return_value_) : IPCReply(return_value_, ST_TB_TICKS(4000))
{
}

IPCReply::IPCReply(s32 return_value_, u64 reply_delay_ticks_)
    : return_value(return_value_), reply_delay_ticks(reply_delay_ticks_), has_reply(true)
{
}
}  // namespace IOS::HLE
