// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HSP/HSP_DeviceGBPlayer.h"

#include <cinttypes>
#include <cstring>

#if defined(HAS_LIBMGBA)
#include "Core/HW/GBACore.h"

#include <mgba/internal/gba/gba.h>
#endif

#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

namespace
{

enum class GBPRegister : u8
{
  Test = 0x10,
  Video = 0x11,
  Control = 0x14,
  SIOControl = 0x15,
  Audio = 0x18,
  SIOData = 0x19,
  Keypad = 0x1c,
  IRQ = 0x1d,
};

constexpr u16 IRQ_ASSERTED = 0x8000;

constexpr u8 CONTROL_CART_IS_GB = 0x01;
constexpr u8 CONTROL_CART_INSERTED = 0x02;
constexpr u8 CONTROL_3V = 0x04;
constexpr u8 CONTROL_5V = 0x08;
constexpr u8 CONTROL_MASK_IRQ = 0x10;
// constexpr u8 CONTROL_SLEEP = 0x20;
// constexpr u8 CONTROL_LINK_CABLE = 0x40;
// constexpr u8 CONTROL_LINK_ENABLE = 0x80;

constexpr u32 AV_ADDRESS_MASK = 0xfe0;

}  // namespace

namespace HSP
{

enum class CHSPDevice_GBPlayer::IRQ : int
{
  Link = 0,
  GamePak = 1,
  Sleep = 2,
  Serial = 3,
  Video = 4,
  Audio = 5,
};

#if defined(HAS_LIBMGBA)

class GBPlayerBackend
{
public:
  GBPlayerBackend(Core::System&, CHSPDevice_GBPlayer*);

  GBPlayerBackend(const GBPlayerBackend&) = delete;
  GBPlayerBackend(GBPlayerBackend&&) = delete;
  GBPlayerBackend& operator=(const GBPlayerBackend&) = delete;
  GBPlayerBackend& operator=(GBPlayerBackend&&) = delete;
  ~GBPlayerBackend();

  void Reset();
  void Stop();

  bool IsLoaded() const;
  bool IsGBA() const;

  void SetKeys(u16 keys);

  u8 ReadSIOControl();
  void WriteSIOControl(u8);

  u32 ReadSIOData();
  void WriteSIOData(u32);

  void DoState(pointer_wrap_t* p);

private:
  Core::System& m_system;
  CHSPDevice_GBPlayer* const m_player;

  static constexpr std::size_t AUDIO_CHANNEL_COUNT = 2;

  HW::GBA::Core m_gba_core;

  struct AVStream : mAVStream
  {
    GBPlayerBackend* player;
  } m_av_stream{};

  // A 4096 Hz event.
  ct_event_type_t* m_update_event = nullptr;

  void HandleUpdateEvent(s64 cycles_late);
  static void UpdateEvent(Core::System& system, u64 userdata, s64 cycles_late);

  void UpdateAudio();
  void UpdateVideoAndScheduleNextUpdate(s64 cycles_late);

  // Prepare data in the AV_REGION_SIZE-sized buffers of CHSPDevice_GBPlayer.
  // IRQs trigger the game to read it.
  void PrepareScanlineData();
  void PrepareAudioData();

  // Read mGBA's sample buffer into our below PWM audio buffer.
  void ProcessAudioBuffer();

  u8 m_audio_buffer[AV_REGION_SIZE * 4] = {};
  u16 m_audio_buffer_read_pos = 0;
  u16 m_audio_buffer_write_pos = 0;

  // Used to calculate event times that don't drift.
  u16 m_audio_irq_phase = 0;

  // Set to 0 by mGBA thread upon new frame.
  u16 m_current_scanline_index = GBA_VIDEO_VERTICAL_PIXELS;

  s64 m_frame_start_ticks = 0;

  // GBA button input.
  u16 m_keys = 0;

  u16 m_audio_l_remainder = 0;
  u16 m_audio_r_remainder = 0;

  // Based on the sample rate from mGBA.
  u8 m_bits_per_sample = 9;
};

/* The player whose updates the event runs: there is one GB Player. */
static GBPlayerBackend* s_player;

void GBPlayerBackend::UpdateEvent(Core::System&, u64, s64 cycles_late)
{
  if (s_player)
    s_player->HandleUpdateEvent(cycles_late);
}

GBPlayerBackend::~GBPlayerBackend()
{
  if (s_player == this)
    s_player = nullptr;
}

GBPlayerBackend::GBPlayerBackend(Core::System& system, CHSPDevice_GBPlayer* gbplayer)
    : m_system{system}, m_player{gbplayer}, m_gba_core{m_system, Config::GBPLAYER_GBA_INDEX}
{
  auto& core_timing = m_system.GetCoreTiming();

  s_player = this;
  m_update_event = ct_register_event(&core_timing, "GBPmGBAUpdate", UpdateEvent);

  m_av_stream.player = this;

  m_av_stream.audioRateChanged = [](mAVStream* ptr, unsigned rate) {
    auto* const stream = static_cast<AVStream*>(ptr);
    auto* const player = stream->player;
    player->ProcessAudioBuffer();

    INFO_LOG(HSP, "GBPlayer: Audio rate changed: %u", rate);

    player->m_bits_per_sample = 24 - MathUtil::IntLog2(rate);
  };
  m_av_stream.postAudioBuffer = [](mAVStream* ptr, struct mAudioBuffer*) {
    auto* const stream = static_cast<AVStream*>(ptr);
    stream->player->ProcessAudioBuffer();
  };
}

void GBPlayerBackend::Reset()
{
  Stop();

  m_gba_core.Start(ct_ticks(&m_system.GetCoreTiming()));

  // Potentially BIOS or ROM could not be loaded.
  if (!m_gba_core.IsStarted())
    return;

  auto* const core = m_gba_core.GetCore();
  core->setAVStream(core, &m_av_stream);

  mCoreCallbacks callbacks{.context = this};

  callbacks.videoFrameEnded = [](void* context) {
    auto* const player = static_cast<GBPlayerBackend*>(context);
    // Signal new frame to the next `Update` invocation.
    player->m_current_scanline_index = 0;
  };

  core->addCoreCallbacks(core, &callbacks);

  // Start the periodic updates.
  UpdateVideoAndScheduleNextUpdate(0);
}

void GBPlayerBackend::Stop()
{
  if (!m_gba_core.IsStarted())
    return;

  m_gba_core.Stop();

  auto& core_timing = m_system.GetCoreTiming();

  ct_remove_event(&core_timing, m_update_event);

  m_audio_buffer_read_pos = 0;
  m_audio_buffer_write_pos = 0;

  m_audio_irq_phase = 0;

  m_current_scanline_index = GBA_VIDEO_VERTICAL_PIXELS;
  m_frame_start_ticks = 0;

  m_keys = 0;

  m_audio_l_remainder = 0;
  m_audio_r_remainder = 0;

  m_bits_per_sample = 9;
}

bool GBPlayerBackend::IsLoaded() const
{
  return true;
}

bool GBPlayerBackend::IsGBA() const
{
  return m_gba_core.IsStarted() && m_gba_core.GetPlatform() == mPLATFORM_GBA;
}

void GBPlayerBackend::PrepareScanlineData()
{
  const u32* const video_buffer = m_gba_core.GetVideoBuffer();
  u16* const scanline_data = m_player->GetScanlineData();

  constexpr u32 scanline_count = 4;

  const u32* color_ptr =
      video_buffer + (m_current_scanline_index * GBA_VIDEO_HORIZONTAL_PIXELS);

  for (u32 i = 0; i != GBA_VIDEO_HORIZONTAL_PIXELS * scanline_count; ++i)
  {
    const u32 color = *(color_ptr++);
    scanline_data[i] = M_RGB8_TO_RGB5(color);
  }

  if (m_current_scanline_index == 0)
    scanline_data[0] |= 0x8000u;

  m_current_scanline_index += scanline_count;
}

void GBPlayerBackend::PrepareAudioData()
{
  u8* const audio_data = m_player->GetAudioData();
  const size_t audio_size = AV_REGION_SIZE;

  // Read from the circular buffer.
  const size_t left = sizeof(m_audio_buffer) - m_audio_buffer_read_pos;
  const size_t count = left < audio_size ? left : audio_size;
  std::memcpy(audio_data, m_audio_buffer + m_audio_buffer_read_pos, count);
  std::memcpy(audio_data + count, m_audio_buffer, audio_size - count);

  m_audio_buffer_read_pos += u16(audio_size);
  m_audio_buffer_read_pos %= sizeof(m_audio_buffer);
}

// Takes 5 bits from a 16-bit PCM sample and converts them into 32 bits of PWM.
//
// The 11 bits that don't get converted are fed into the remainder, which should be used as an
// input to the next invocation of this function to average out quantization errors over time.
//
// Unlike GBI, the Game Boy Player disc is picky about the PWM data.
// Every 32 bit sequence must have any 1 bits be contiguous and leading.
static constexpr u32 SampleToPWM(u16 value, u16* remainder)
{
  const u32 x = value + *remainder;
  const u32 y = x >> 11;
  *remainder = static_cast<u16>(x - (y << 11));
  return u32(0xffff'ffff'0000'0000ull >> y);
}

void GBPlayerBackend::ProcessAudioBuffer()
{
  auto* const audio_buffer = m_gba_core.GetAudioBuffer();

  const u32 pwm_words_per_sample = 1u << (m_bits_per_sample - 5u);

  while (true)
  {
    s16 buffer[256][AUDIO_CHANNEL_COUNT];
    const auto read_count = mAudioBufferRead(audio_buffer, buffer[0], 256);

    if (read_count == 0)
      break;

    for (size_t k = 0; k < read_count; k++)
    {
      const s16 l = buffer[k][0];
      const s16 r = buffer[k][1];
      const u16 l_unsigned = l + 0x8000;
      const u16 r_unsigned = r + 0x8000;

      for (u32 i = 0; i != pwm_words_per_sample; ++i)
      {
        u32 l_pwm = SampleToPWM(l_unsigned, &m_audio_l_remainder);
        u32 r_pwm = SampleToPWM(r_unsigned, &m_audio_r_remainder);

        for (u32 j = 0; j != sizeof(u32); ++j)
        {
          m_audio_buffer[m_audio_buffer_write_pos++] = l_pwm >> 24;
          m_audio_buffer[m_audio_buffer_write_pos++] = r_pwm >> 24;
          l_pwm <<= 8;
          r_pwm <<= 8;
        }
      }

      m_audio_buffer_write_pos %= sizeof(m_audio_buffer);
    }
  }
}

void GBPlayerBackend::SetKeys(u16 keys)
{
  m_keys = keys;
}

void GBPlayerBackend::DoState(pointer_wrap_t* p)
{
  m_gba_core.DoState(p);

  POINTER_WRAP_DO(p, m_audio_irq_phase);

  POINTER_WRAP_DO(p, m_current_scanline_index);
  POINTER_WRAP_DO(p, m_frame_start_ticks);

  POINTER_WRAP_DO(p, m_keys);

  POINTER_WRAP_DO(p, m_audio_l_remainder);
  POINTER_WRAP_DO(p, m_audio_r_remainder);

  POINTER_WRAP_DO(p, m_audio_buffer);
  POINTER_WRAP_DO(p, m_audio_buffer_read_pos);
  POINTER_WRAP_DO(p, m_audio_buffer_write_pos);

  POINTER_WRAP_DO(p, m_bits_per_sample);
}

void GBPlayerBackend::HandleUpdateEvent(s64 cycles_late)
{
  m_gba_core.Flush();
  UpdateAudio();
  UpdateVideoAndScheduleNextUpdate(cycles_late);
}

void GBPlayerBackend::UpdateAudio()
{
  ProcessAudioBuffer();

  const auto audio_buffered =
      (m_audio_buffer_write_pos - m_audio_buffer_read_pos + sizeof(m_audio_buffer)) %
      sizeof(m_audio_buffer);

  if (audio_buffered < AV_REGION_SIZE)
  {
    // Don't IRQ if the audio runs behind somehow.
    // This shouldn't happen as long as mGBA runs for an appropriate number of cycles.
    WARN_LOG(HSP, "GBPlayer: Audio buffer underrun: %" PRIu64 " < %" PRIu64, (u64)audio_buffered,
             (u64)AV_REGION_SIZE);
    return;
  }

  PrepareAudioData();
  m_player->AssertIRQ(CHSPDevice_GBPlayer::IRQ::Audio);
}

void GBPlayerBackend::UpdateVideoAndScheduleNextUpdate(s64 cycles_late)
{
  const s64 ticks_per_second = st_ticks_per_second(&m_system.GetSystemTimers());

  auto& core_timing = m_system.GetCoreTiming();
  const s64 ticks = ct_ticks(&core_timing);

  // mGBA signaled that it has a new frame.
  if (m_current_scanline_index == 0)
  {
    m_frame_start_ticks = ticks;
  }

  // Prepare data and set video IRQ every four scanlines.
  if (m_current_scanline_index < GBA_VIDEO_VERTICAL_PIXELS)
  {
    const s64 current_frame_ticks = ticks - m_frame_start_ticks;
    const u32 current_scanline_gba_ticks = VIDEO_HORIZONTAL_LENGTH * m_current_scanline_index;

    if (current_frame_ticks * GBA_ARM7TDMI_FREQUENCY >=
        current_scanline_gba_ticks * ticks_per_second)
    {
      PrepareScanlineData();
      m_player->AssertIRQ(CHSPDevice_GBPlayer::IRQ::Video);
    }
  }

  constexpr u32 audio_irq_freq =
      GBA_ARM7TDMI_FREQUENCY * AUDIO_CHANNEL_COUNT / CHAR_BIT / AV_REGION_SIZE;

  // Calculate a non-drifting time for the next update.
  // Note: Our video IRQs use audio IRQ timing with some jitter.
  // Sending separately timed video IRQs breaks the game.
  // I think the IRQs can't being cleared fast enough.

  const s64 this_irq_ticks = ticks_per_second * m_audio_irq_phase / audio_irq_freq;

  ++m_audio_irq_phase;
  const s64 next_irq_ticks = ticks_per_second * m_audio_irq_phase / audio_irq_freq;

  m_audio_irq_phase %= audio_irq_freq;

  const auto rel_ticks = next_irq_ticks - this_irq_ticks;

  // Run mGBA and schedule the next followup.
  m_gba_core.SyncJoybus(ticks + rel_ticks, m_keys);
  ct_schedule_event(&core_timing, rel_ticks - cycles_late, m_update_event, 0, CT_FROM_CPU);
}

u8 GBPlayerBackend::ReadSIOControl()
{
  DEBUG_LOG(HSP, "GBPlayer: SIOControl Read");

  return 0;
}

void GBPlayerBackend::WriteSIOControl(u8 value)
{
  DEBUG_LOG(HSP, "GBPlayer: SIOControl Write: 0x%02x", (unsigned)value);
}

u32 GBPlayerBackend::ReadSIOData()
{
  DEBUG_LOG(HSP, "GBPlayer: SIOData Read");

  return 0;
}

void GBPlayerBackend::WriteSIOData(u32 value)
{
  DEBUG_LOG(HSP, "GBPlayer: SIOData Write: 0x%08x", value);
}

#else

class GBPlayerBackend
{
public:
  GBPlayerBackend(Core::System&, CHSPDevice_GBPlayer*) {}

  void Reset() {}
  void Stop() {}

  bool IsLoaded() const { return false; }
  bool IsGBA() const { return false; }

  void SetKeys(u16) {}

  u8 ReadSIOControl() { return 0; }
  void WriteSIOControl(u8) {}

  u32 ReadSIOData() { return 0; }
  void WriteSIOData(u32) {}

  void DoState(pointer_wrap_t*) {}
};

#endif

CHSPDevice_GBPlayer::CHSPDevice_GBPlayer(Core::System& system) : m_system{system}
{
  type = HSP_DEVICE_GBPLAYER;
  m_gbp = new GBPlayerBackend(m_system, this);
}

CHSPDevice_GBPlayer::~CHSPDevice_GBPlayer()
{
  delete m_gbp;
}

void CHSPDevice_GBPlayer::Read(u32 address, u8* data)
{
  switch (GBPRegister(address >> 20))
  {
  case GBPRegister::Test:
  {
    std::memcpy(data, m_test, HSP_TRANSFER_SIZE);
    break;
  }
  case GBPRegister::Control:
  {
    if (m_gbp->IsLoaded())
    {
      m_control |= CONTROL_CART_INSERTED;
      if (m_gbp->IsGBA())
        m_control &= ~CONTROL_CART_IS_GB;
      else
        m_control |= CONTROL_CART_IS_GB;
    }
    else
    {
      m_control &= ~(CONTROL_CART_IS_GB | CONTROL_CART_INSERTED);
    }

    std::memset(data, m_control, HSP_TRANSFER_SIZE);
    break;
  }
  case GBPRegister::IRQ:
  {
    u32 value = m_irq;
    value |= (m_irq & 0xff00) * 0x00010100u;
    value &= 0xffff7fffu;
    value = common_swap32(value);
    for (std::size_t i = 0; i != HSP_TRANSFER_SIZE; i += sizeof(value))
    {
      std::memcpy(data + i, &value, sizeof(value));
    }
    break;
  }
  case GBPRegister::Video:
  {
    u32 scanlines_pos = (address & AV_ADDRESS_MASK) / sizeof(u32);
    for (u32 i = 0; i != HSP_TRANSFER_SIZE; i += sizeof(u32))
    {
      const u16 color = m_scanlines[scanlines_pos++];
      data[i + 0] = data[i + 1] = u8(color >> 8);
      data[i + 2] = data[i + 3] = u8(color);
    }
    break;
  }
  case GBPRegister::Audio:
  {
    u32 audio_pos = (address & AV_ADDRESS_MASK) / sizeof(u32);
    for (u32 i = 0; i != HSP_TRANSFER_SIZE; i += sizeof(u32))
    {
      std::memset(data + i, m_audio[audio_pos++], sizeof(u32));
    }
    break;
  }
  case GBPRegister::SIOControl:
  {
    const u8 value = m_gbp->ReadSIOControl();
    std::memset(data, value, HSP_TRANSFER_SIZE);
    break;
  }
  case GBPRegister::SIOData:
  {
    const u32 value = m_gbp->ReadSIOData();
    for (std::size_t i = 0; i != HSP_TRANSFER_SIZE; i += sizeof(value))
    {
      std::memcpy(data + i, &value, sizeof(value));
    }
    break;
  }
  default:
  {
    WARN_LOG(HSP, "GBPlayer: Unknown read from 0x%08x", address);
    break;
  }
  }
}

void CHSPDevice_GBPlayer::Write(u32 address, const u8* data)
{
  switch (GBPRegister(address >> 20))
  {
  case GBPRegister::Test:
  {
    for (size_t i = 0; i < HSP_TRANSFER_SIZE; i++)
      m_test[i] = data[i] ^ 0xffu;
    break;
  }
  case GBPRegister::Control:
  {
    const u8 value = data[0x1f];

    if (!(m_control & (CONTROL_3V | CONTROL_5V)) && (value & (CONTROL_3V | CONTROL_5V)))
    {
      INFO_LOG(HSP, "GBPlayer: Reset");
      m_gbp->Reset();
    }

    if ((m_control & (CONTROL_3V | CONTROL_5V)) && !(value & (CONTROL_3V | CONTROL_5V)))
    {
      INFO_LOG(HSP, "GBPlayer: Stop");
      m_gbp->Stop();
    }

    m_control = value & 0xFC;
    UpdateInterrupts();
    break;
  }
  case GBPRegister::IRQ:
  {
    const u16 value = common_read_be16(data + 0x1e);
    m_irq &= u16(~value);
    UpdateInterrupts();
    break;
  }
  case GBPRegister::Keypad:
  {
    const u8 value_hi = data[0x1e];  // L/R triggers (need to be flipped).
    const u8 value_lo = data[0x1f];  // All other buttons.
    m_gbp->SetKeys(u16(((value_hi & 0x01u) << 9) | ((value_hi & 0x02u) << 7) | value_lo));
    break;
  }
  case GBPRegister::SIOControl:
  {
    const u8 value = data[0x1f];
    m_gbp->WriteSIOControl(value);
    break;
  }
  case GBPRegister::SIOData:
  {
    const u32 value = common_read_be32(data + 0x1c);
    m_gbp->WriteSIOData(value);
    break;
  }
  default:
  {
    WARN_LOG(HSP, "GBPlayer: Unknown write to 0x%08x", address);
    break;
  }
  }
}

void CHSPDevice_GBPlayer::DoState(pointer_wrap_t* p)
{
  // Fail when trying to load a state with a different HAS_LIBMGBA value.
#if defined(HAS_LIBMGBA)
  pointer_wrap_do_cookie(p, "Have mGBA", 1);
#else
  pointer_wrap_do_cookie(p, "Have mGBA", 0);
#endif

  POINTER_WRAP_DO(p, m_test);
  POINTER_WRAP_DO(p, m_control);
  POINTER_WRAP_DO(p, m_irq);

  POINTER_WRAP_DO(p, m_scanlines);
  POINTER_WRAP_DO(p, m_audio);

  m_gbp->DoState(p);
}

void CHSPDevice_GBPlayer::AssertIRQ(IRQ irq)
{
  // The 6 IRQ types set the even bits: 0x555.
  // FYI: GBPlayer software appears to use the odd bits to mask the even bits.
  const u32 irq_bit_value = 1u << (2u * u32(irq));

  if ((m_irq & irq_bit_value) != 0)
    WARN_LOG(HSP, "GBPlayer: IRQ %u is already set.", u32(irq));

  m_irq |= irq_bit_value | IRQ_ASSERTED;
  UpdateInterrupts();
}

void CHSPDevice_GBPlayer::UpdateInterrupts()
{
  const bool set_interrupt = ((m_control & CONTROL_MASK_IRQ) == 0) && ((m_irq & IRQ_ASSERTED) != 0);
  pi_set_interrupt(&m_system.GetProcessorInterface(), PI_INT_CAUSE_HSP, set_interrupt);
}

}  // namespace HSP

/* The GB Player for C (HSP_Device.h) */
hsp_device_t* hsp_gbplayer_new(void)
{
  return new HSP::CHSPDevice_GBPlayer(Core::System::GetInstance());
}

void hsp_gbplayer_delete(hsp_device_t* device)
{
  delete static_cast<HSP::CHSPDevice_GBPlayer*>(device);
}

void hsp_gbplayer_read(hsp_device_t* device, uint32_t address, uint8_t* data)
{
  static_cast<HSP::CHSPDevice_GBPlayer*>(device)->Read(address, data);
}

void hsp_gbplayer_write(hsp_device_t* device, uint32_t address, const uint8_t* data)
{
  static_cast<HSP::CHSPDevice_GBPlayer*>(device)->Write(address, data);
}

void hsp_gbplayer_do_state(hsp_device_t* device, pointer_wrap_t* p)
{
  static_cast<HSP::CHSPDevice_GBPlayer*>(device)->DoState(p);
}
