// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Emulated/WiiSpeak.h"

#include <algorithm>
#include <retro_miscellaneous.h>

#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
bool WiiSpeakState::IsSampleOn() const
{
  return retro_atomic_load_acquire_int(&sample_on) != 0;
}

bool WiiSpeakState::IsMuted() const
{
  return retro_atomic_load_acquire_int(&mute) != 0;
}

u32 WiiSpeakState::GetDefaultSamplingRate() const
{
  return DEFAULT_SAMPLING_RATE;
}

namespace
{
class MicrophoneWiiSpeak final : public Microphone
{
public:
  explicit MicrophoneWiiSpeak(const WiiSpeakState& sampler)
      : Microphone(sampler)
  {
  }

private:
  s16 GetVolumeModifier() const override
  {
    return config_get_s16(&Config::MAIN_WII_SPEAK_VOLUME_MODIFIER);
  }
  bool AreSamplesByteSwapped() const override { return true; }

  bool IsMicrophoneMuted() const override { return config_get_bool(&Config::MAIN_WII_SPEAK_MUTED); }
  u32 GetStreamSize() const override { return BUFF_SIZE_SAMPLES * 500; }
};
}  // namespace

WiiSpeak::WiiSpeak()
{
  m_id = u64(m_vid) << 32 | u64(m_pid) << 16 | u64(9) << 8 | u64(1);
}

WiiSpeak::~WiiSpeak()
{
  delete m_microphone;
}

DeviceDescriptor WiiSpeak::GetDeviceDescriptor() const
{
  return m_device_descriptor;
}

static const ConfigDescriptor WII_SPEAK_CONFIGS[] = {{0x9, 0x2, 0x0030, 0x1, 0x1, 0x0, 0x80, 0x32}};
static const InterfaceDescriptor WII_SPEAK_INTERFACES[] = {
    {0x9, 0x4, 0x0, 0x0, 0x0, 0xFF, 0xFF, 0xFF, 0x0},
    {0x9, 0x4, 0x0, 0x01, 0x03, 0xFF, 0xFF, 0xFF, 0x0}};

size_t WiiSpeak::GetConfigurations(ConfigDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, WII_SPEAK_CONFIGS, ARRAY_SIZE(WII_SPEAK_CONFIGS), sizeof(*out));
}

size_t WiiSpeak::GetInterfaces(u8 config, InterfaceDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, WII_SPEAK_INTERFACES, ARRAY_SIZE(WII_SPEAK_INTERFACES),
                         sizeof(*out));
}

size_t WiiSpeak::GetEndpoints(u8 config, u8 iface, u8 alt, EndpointDescriptor* out,
                              size_t max) const
{
  static const EndpointDescriptor endpoints[] = {{0x7, 0x5, ENDPOINT_AUDIO_IN, 0x1, 0x0020, 0x1},
                                                 {0x7, 0x5, ENDPOINT_DATA_OUT, 0x2, 0x0020, 0},
                                                 {0x7, 0x5, ENDPOINT_AUDIO_OUT, 0x1, 0x0040, 0x1}};
  return CopyDescriptors(out, max, endpoints, ARRAY_SIZE(endpoints), sizeof(*out));
}

bool WiiSpeak::Attach()
{
  if (m_device_attached)
    return true;

  DEBUG_LOG(IOS_USB, "[%04x:%04x] Opening device", (unsigned)m_vid, (unsigned)m_pid);
  if (!m_microphone)
  {
    m_microphone = new MicrophoneWiiSpeak(m_sampler);
    m_microphone->Initialize();
  }
  m_device_attached = true;
  return true;
}

bool WiiSpeak::AttachAndChangeInterface(const u8 iface)
{
  if (!Attach())
    return false;

  if (iface != m_active_interface)
    return ChangeInterface(iface) == 0;

  return true;
}

int WiiSpeak::CancelTransfer(const u8 endpoint)
{
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Cancelling transfers (endpoint %#x)", (unsigned)m_vid,
           (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)endpoint);

  return IPC_SUCCESS;
}

int WiiSpeak::ChangeInterface(const u8 iface)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Changing interface to %u", (unsigned)m_vid, (unsigned)m_pid,
            (unsigned)m_active_interface, (unsigned)iface);
  m_active_interface = iface;
  return 0;
}

int WiiSpeak::GetNumberOfAltSettings(u8 iface)
{
  return 0;
}

int WiiSpeak::SetAltSetting(u8 alt_setting)
{
  return 0;
}

int WiiSpeak::SubmitTransfer(CtrlMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int WiiSpeak::SubmitTransfer(BulkMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int WiiSpeak::SubmitTransfer(IntrMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int WiiSpeak::SubmitTransfer(IsoMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int WiiSpeak::HandleTransfer(CtrlMessage* cmd)
{
  DEBUG_LOG(IOS_USB,
            "[%04x:%04x %u] Control: bRequestType=%02x bRequest=%02x wValue=%04x"
            " wIndex=%04x wLength=%04x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface,
            (unsigned)cmd->request_type, (unsigned)cmd->request, (unsigned)cmd->value,
            (unsigned)cmd->index, (unsigned)cmd->length);

  switch (cmd->request_type << 8 | cmd->request)
  {
  case USBHDR(DIR_DEVICE2HOST, TYPE_STANDARD, REC_INTERFACE, REQUEST_GET_INTERFACE):
  {
    constexpr u8 data{1};
    cmd->FillBuffer(&data, sizeof(data));
    cmd->ScheduleTransferCompletion(1, 100);
    break;
  }
  case USBHDR(DIR_HOST2DEVICE, TYPE_STANDARD, REC_INTERFACE, REQUEST_SET_INTERFACE):
  {
    INFO_LOG(IOS_USB, "[%04x:%04x %u] REQUEST_SET_INTERFACE index=%04x value=%04x", (unsigned)m_vid,
             (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)cmd->index,
             (unsigned)cmd->value);
    if (static_cast<u8>(cmd->index) != m_active_interface)
    {
      const int ret = ChangeInterface(static_cast<u8>(cmd->index));
      if (ret < 0)
      {
        ERROR_LOG(IOS_USB, "[%04x:%04x %u] Failed to change interface to %u", (unsigned)m_vid,
                  (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)cmd->index);
        return ret;
      }
    }
    const int ret = SetAltSetting(static_cast<u8>(cmd->value));
    if (ret == 0)
      cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, cmd->length);
    return ret;
  }
  case USBHDR(DIR_HOST2DEVICE, TYPE_VENDOR, REC_INTERFACE, 0):
  {
    init = false;
    cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
    break;
  }
  case USBHDR(DIR_DEVICE2HOST, TYPE_VENDOR, REC_INTERFACE, REQUEST_GET_DESCRIPTOR):
  {
    if (!init)
    {
      constexpr u8 data{0};
      cmd->FillBuffer(&data, sizeof(data));
      cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
      init = true;
    }
    else
    {
      constexpr u8 data{1};
      cmd->FillBuffer(&data, sizeof(data));
      cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
    }
    break;
  }
  case USBHDR(DIR_HOST2DEVICE, TYPE_VENDOR, REC_INTERFACE, 1):
    SetRegister(cmd);
    cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
    break;
  case USBHDR(DIR_DEVICE2HOST, TYPE_VENDOR, REC_INTERFACE, 2):
    GetRegister(cmd);
    cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
    break;
  default:
    NOTICE_LOG(IOS_USB, "Unknown command");
    cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
  }

  return IPC_SUCCESS;
}

int WiiSpeak::HandleTransfer(BulkMessage* cmd)
{
  cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
  return IPC_SUCCESS;
}

int WiiSpeak::HandleTransfer(IntrMessage* cmd)
{
  cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, IPC_SUCCESS);
  return IPC_SUCCESS;
}

int WiiSpeak::HandleTransfer(IsoMessage* cmd)
{
  auto& system = cmd->GetEmulationKernel().GetSystem();
  auto& memory = system.GetMemory();

  u8* packets = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
  if (packets == nullptr)
  {
    ERROR_LOG(IOS_USB, "Wii Speak command invalid");
    return IPC_EINVAL;
  }

  switch (cmd->endpoint)
  {
  case ENDPOINT_AUDIO_IN:
  {
    // Transfer: Wii Speak -> Wii
    u16 size = 0;
    if (m_microphone && m_microphone->HasData(cmd->length / sizeof(s16)))
      size = m_microphone->ReadIntoBuffer(packets, cmd->length);
    if (const u16 remainder = cmd->SetPacketsReturnValueFromSize(size); remainder != 0)
    {
      WARN_LOG(IOS_USB, "Wii Speak data truncated, %u byte(s) lost in isochronous message",
               (unsigned)remainder);
    }
    break;
  }
  case ENDPOINT_AUDIO_OUT:
    // Transfer: Wii -> Wii Speak
    break;
  default:
    WARN_LOG(IOS_USB, "Wii Speak unsupported isochronous transfer (endpoint=%02x)",
             (unsigned)cmd->endpoint);
    break;
  }

  // Transferring too slow causes the visual cue to not appear,
  // while transferring too fast results in more choppy audio.
  DEBUG_LOG(IOS_USB, "Wii Speak isochronous transfer: length=%04x endpoint=%02x num_packets=%02x",
            cmd->length, (unsigned)cmd->endpoint, (unsigned)cmd->num_packets);

  // According to the Wii Speak specs on wiibrew, it's "USB 2.0 Full-speed Device Module",
  // so the length of a single frame should be 1 ms.
  //
  // Monster Hunter 3 and the Wii Speak Channel use cmd->length=0x100, allowing 256/2 samples
  // (i.e. 128 samples in 16-bit mono) per frame transfer. The Microphone class opens the
  // frontend microphone with a sample rate of 8000.
  //
  // Based on USB sniffing using Wireshark + Dolphin USB passthrough:
  //  - 125 frames are received per second (i.e. timing 8 ms per frame)
  //  - however, the cmd->length=0x80 which doesn't match the HLE emulation
  //  - each frame having 8 packets of 0x10 bytes
  //
  // Let's sample at a reasonable speed.
  const u32 transfer_timing = 2000;
  cmd->ScheduleTransferCompletion(IPC_SUCCESS, transfer_timing);
  return IPC_SUCCESS;
}

void WiiSpeak::SetRegister(CtrlMessage* cmd)
{
  auto& system = cmd->GetEmulationKernel().GetSystem();
  auto& memory = system.GetMemory();
  const u8 reg = mem_read_u8(&memory, cmd->data_address + 1) & ~1;
  const u16 arg1 = mem_read_u16(&memory, cmd->data_address + 2);
  const u16 arg2 = mem_read_u16(&memory, cmd->data_address + 4);

  DEBUG_LOG(IOS_USB, "Wii Speak register set (reg=%02x, arg1=%04x, arg2=%04x)", (unsigned)reg,
            (unsigned)arg1, (unsigned)arg2);

  switch (reg)
  {
  case SAMPLER_STATE:
    retro_atomic_store_release_int(&m_sampler.sample_on, arg1 != 0);
    break;
  case SAMPLER_FREQ:
    switch (arg1)
    {
    case FREQ_8KHZ:
      m_sampler.freq = 8000;
      break;
    case FREQ_11KHZ:
      m_sampler.freq = 11025;
      break;
    case FREQ_RESERVED:
    default:
      WARN_LOG(IOS_USB,
               "Wii Speak unsupported SAMPLER_FREQ set (arg1=%04x, arg2=%04x) defaulting "
               "to FREQ_16KHZ",
               (unsigned)arg1, (unsigned)arg2);
      [[fallthrough]];
    case FREQ_16KHZ:
      m_sampler.freq = 16000;
      break;
    }
    if (m_microphone)
      m_microphone->SetSamplingRate(m_sampler.freq);
    break;
  case SAMPLER_GAIN:
    WARN_LOG(IOS_USB, "Wii Speak SAMPLER_GAIN set (arg1=%04x, arg2=%04x) not implemented",
             (unsigned)arg1, (unsigned)arg2);
    switch (arg1 & ~0x300)
    {
    case GAIN_00dB:
      m_sampler.gain = 0;
      break;
    case GAIN_15dB:
      m_sampler.gain = 15;
      break;
    case GAIN_30dB:
      m_sampler.gain = 30;
      break;
    default:
      WARN_LOG(IOS_USB,
               "Wii Speak unsupported SAMPLER_GAIN set (arg1=%04x, arg2=%04x) defaulting "
               "to GAIN_36dB",
               (unsigned)arg1, (unsigned)arg2);
      [[fallthrough]];
    case GAIN_36dB:
      m_sampler.gain = 36;
      break;
    }
    break;
  case EC_STATE:
    m_sampler.ec_reset = !!arg1;
    break;
  case SP_STATE:
    switch (arg1)
    {
    case SP_ENABLE:
      m_sampler.sp_on = arg2 == 0;
      break;
    case SP_SIN:
    case SP_SOUT:
    case SP_RIN:
      break;
    default:
      WARN_LOG(IOS_USB, "Wii Speak unsupported SP_STATE set (arg1=%04x, arg2=%04x)", (unsigned)arg1,
               (unsigned)arg2);
      break;
    }
    break;
  case SAMPLER_MUTE:
    retro_atomic_store_release_int(&m_sampler.mute, arg1 != 0);
    break;
  default:
    WARN_LOG(IOS_USB, "Wii Speak unsupported register set (reg=%02x, arg1=%04x, arg2=%04x)",
             (unsigned)reg, (unsigned)arg1, (unsigned)arg2);
    break;
  }
}

void WiiSpeak::GetRegister(CtrlMessage* cmd) const
{
  auto& system = cmd->GetEmulationKernel().GetSystem();
  auto& memory = system.GetMemory();
  const u8 reg = mem_read_u8(&memory, cmd->data_address + 1) & ~1;
  const u32 arg1 = cmd->data_address + 2;
  const u32 arg2 = cmd->data_address + 4;

  DEBUG_LOG(IOS_USB, "Wii Speak register get (reg=%02x, arg1=%08x, arg2=%08x)", (unsigned)reg, arg1,
            arg2);

  switch (reg)
  {
  case SAMPLER_STATE:
    mem_write_u16(&memory, m_sampler.IsSampleOn() ? 1 : 0, arg1);
    break;
  case SAMPLER_FREQ:
    switch (m_sampler.freq)
    {
    case 8000:
      mem_write_u16(&memory, FREQ_8KHZ, arg1);
      break;
    case 11025:
      mem_write_u16(&memory, FREQ_11KHZ, arg1);
      break;
    default:
      WARN_LOG(IOS_USB,
               "Wii Speak unsupported SAMPLER_FREQ get (arg1=%04x, arg2=%04x) defaulting "
               "to FREQ_16KHZ",
               arg1, arg2);
      [[fallthrough]];
    case 16000:
      mem_write_u16(&memory, FREQ_16KHZ, arg1);
      break;
    }
    break;
  case SAMPLER_GAIN:
    switch (m_sampler.gain)
    {
    case 0:
      mem_write_u16(&memory, 0x300 | GAIN_00dB, arg1);
      break;
    case 15:
      mem_write_u16(&memory, 0x300 | GAIN_15dB, arg1);
      break;
    case 30:
      mem_write_u16(&memory, 0x300 | GAIN_30dB, arg1);
      break;
    default:
      WARN_LOG(IOS_USB,
               "Wii Speak unsupported SAMPLER_GAIN get (arg1=%04x, arg2=%04x) defaulting "
               "to GAIN_36dB",
               arg1, arg2);
      [[fallthrough]];
    case 36:
      mem_write_u16(&memory, 0x300 | GAIN_36dB, arg1);
      break;
    }
    break;
  case EC_STATE:
    mem_write_u16(&memory, m_sampler.ec_reset ? 1 : 0, arg1);
    break;
  case SP_STATE:
    switch (mem_read_u16(&memory, arg1))
    {
    case SP_ENABLE:
      mem_write_u16(&memory, 1, arg2);
      break;
    case SP_SIN:
      break;
    case SP_SOUT:
      // TODO: Find how it was measured and how accurate it was
      // mem_write_u16(&memory, 0x39B0, arg2);  // 6dB
      mem_write_u16(&memory, m_microphone->GetLoudnessLevel(), arg2);
      break;
    case SP_RIN:
      break;
    default:
      WARN_LOG(IOS_USB, "Wii Speak unsupported SP_STATE get (arg1=%04x, arg2=%04x)", arg1, arg2);
      break;
    }
    break;
  case SAMPLER_MUTE:
    mem_write_u16(&memory, m_sampler.IsMuted() ? 1 : 0, arg1);
    break;
  default:
    WARN_LOG(IOS_USB, "Wii Speak unsupported register get (reg=%02x, arg1=%08x, arg2=%08x)",
             (unsigned)reg, arg1, arg2);
    break;
  }
}
}  // namespace IOS::HLE::USB
