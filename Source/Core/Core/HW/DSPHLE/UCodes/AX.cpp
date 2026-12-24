// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/UCodes/AX.h"

#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Core.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/MailHandler.h"
#include "Core/HW/DSPHLE/UCodes/AXStructs.h"
#include "Core/HW/Memmap.h"

#define AX_GC
#include "Core/HW/DSPHLE/UCodes/AXVoice.h"

namespace DSP::HLE
{
AXUCode::AXUCode(dsp_hle_t* dsphle, u32 crc, bool dummy) : UCodeInterface(dsphle, crc)
{
}

AXUCode::AXUCode(dsp_hle_t* dsphle, u32 crc) : AXUCode(dsphle, crc, false)
{
  INFO_LOG(DSPHLE, "Instantiating AXUCode: crc=%08x", crc);

  dsp_accel_init(&m_accelerator, &dsp_hle_get_system(dsphle).GetDSP(), DSP_ACCEL_AXGC, NULL);
}

AXUCode::~AXUCode() = default;

void AXUCode::Initialize()
{
  InitializeShared();
}

void AXUCode::InitializeShared()
{
  dsp_mail_push(m_mail_handler, DSP_INIT, true, 0);

  LoadResamplingCoefficients(false, 0);
}

bool AXUCode::LoadResamplingCoefficients(bool require_same_checksum, u32 desired_checksum)
{
  constexpr size_t raw_coeffs_size = 0x800 * 2;
  m_coeffs_loaded = false;

  const std::string filenames[2] = {
      std::string(common_file_user_path(D_GCUSER_IDX)) + "dsp_coef.bin",
      std::string(common_file_sys_directory()) + "/GC/dsp_coef.bin",
  };

  for (const std::string& filename : filenames)
  {
    INFO_LOG(DSPHLE, "Checking for polyphase resampling coeffs at %s", filename.c_str());

    if (common_file_size(filename.c_str()) != raw_coeffs_size)
      continue;

    // read in place: the table is used only once marked loaded
    rfile_read_first(filename.c_str(), m_coeffs, raw_coeffs_size);

    u32 checksum = common_hash_adler32(reinterpret_cast<const u8*>(m_coeffs), raw_coeffs_size);
    if (require_same_checksum && checksum != desired_checksum)
      continue;

    for (size_t i = 0; i < 0x800; ++i)
      m_coeffs[i] = common_swap16(m_coeffs[i]);

    INFO_LOG(DSPHLE, "Using polyphase resampling coeffs from %s", filename.c_str());
    m_coeffs_loaded = true;
    m_coeffs_checksum = checksum;
    return true;
  }

  return false;
}

void AXUCode::SignalWorkEnd()
{
  // Signal end of processing
  // TODO: figure out how many cycles this is actually supposed to take

  // The Clone Wars hangs upon initial boot if this interrupt happens too quickly after submitting a
  // command list. When played in DSP-LLE, the interrupt lags by about 160,000 cycles, though any
  // value greater than or equal to 814 will work here. In other games, the lag can be as small as
  // 50,000 cycles (in Metroid Prime) and as large as 718,092 cycles (in Tales of Symphonia!).

  // On the PowerPC side, hthh_ discovered that The Clone Wars tracks a "AXCommandListCycles"
  // variable which matches the aforementioned 160,000 cycles. It's initialized to ~2500 cycles for
  // a minimal, empty command list, so that should be a safe number for pretty much anything a game
  // does.

  // For more information, see https://bugs.dolphin-emu.org/issues/10265.
  constexpr int AX_EMPTY_COMMAND_LIST_CYCLES = 2500;

  dsp_mail_push(m_mail_handler, DSP_YIELD, true, AX_EMPTY_COMMAND_LIST_CYCLES);
}

void AXUCode::HandleCommandList()
{
  // Temp variables for addresses computation
  u16 addr_hi, addr_lo;
  u16 addr2_hi, addr2_lo;
  u16 size;

  u32 pb_addr = 0;

  u32 curr_idx = 0;
  bool end = false;
  while (!end)
  {
    u16 cmd = m_cmdlist[curr_idx++];

    switch (cmd)
    {
      // Some of these commands are unknown, or unused in this AX HLE.
      // We still need to skip their arguments using "curr_idx += N".

    case CMD_SETUP:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetupProcessing(HILO_TO_32(addr));
      break;

    case CMD_DL_AND_VOL_MIX:
    {
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      u16 vol_main = m_cmdlist[curr_idx++];
      u16 vol_auxa = m_cmdlist[curr_idx++];
      u16 vol_auxb = m_cmdlist[curr_idx++];
      DownloadAndMixWithVolume(HILO_TO_32(addr), vol_main, vol_auxa, vol_auxb);
      break;
    }

    case CMD_PB_ADDR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      pb_addr = HILO_TO_32(addr);
      break;

    case CMD_PROCESS:
      ProcessPBList(pb_addr);
      break;

    case CMD_MIX_AUXA:
    case CMD_MIX_AUXB:
      // These two commands are handled almost the same internally.
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      MixAUXSamples(cmd - CMD_MIX_AUXA, HILO_TO_32(addr), HILO_TO_32(addr2));
      break;

    case CMD_UPLOAD_LRS:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      UploadLRS(HILO_TO_32(addr));
      break;

    case CMD_SET_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetMainLR(HILO_TO_32(addr));
      break;

    case CMD_UNK_08:
      curr_idx += 10;
      break;  // TODO: check

    case CMD_MIX_AUXB_NOWRITE:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      MixAUXSamples(1, 0, HILO_TO_32(addr));
      break;

    case CMD_UNK_0A:
    case CMD_UNK_0B:
    case CMD_UNK_0C:
      // nop in all 6 known ucodes we handle here
      break;

    case CMD_MORE:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      size = m_cmdlist[curr_idx++];

      CopyCmdList(HILO_TO_32(addr), size);
      curr_idx = 0;
      break;

    case CMD_OUTPUT:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      OutputSamples(HILO_TO_32(addr2), HILO_TO_32(addr));
      break;

    case CMD_END:
      end = true;
      break;

    case CMD_MIX_AUXB_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      MixAUXBLR(HILO_TO_32(addr), HILO_TO_32(addr2));
      break;

    case CMD_SET_OPPOSITE_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetOppositeLR(HILO_TO_32(addr));
      break;

    case CMD_COMPRESSOR:
    {
      // 0x4e8a8b21 doesn't have this command, but it doesn't range-check
      // the value properly and ends up jumping into a mixer function
      ASSERT(m_crc != 0x4e8a8b21);
      u16 threshold = m_cmdlist[curr_idx++];
      u16 frames = m_cmdlist[curr_idx++];
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      RunCompressor(threshold, frames, HILO_TO_32(addr), 5);
      break;
    }

    // Send the contents of AUXA LRS and AUXB S to RAM, and
    // mix data to MAIN LR and AUXB LR.
    case CMD_SEND_AUX_AND_MIX:
    {
      // Address for AUXA LRS upload
      u16 auxa_lrs_up_hi = m_cmdlist[curr_idx++];
      u16 auxa_lrs_up_lo = m_cmdlist[curr_idx++];

      // Address for AUXB S upload
      u16 auxb_s_up_hi = m_cmdlist[curr_idx++];
      u16 auxb_s_up_lo = m_cmdlist[curr_idx++];

      // Address to read data for Main L
      u16 main_l_dl_hi = m_cmdlist[curr_idx++];
      u16 main_l_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for Main R
      u16 main_r_dl_hi = m_cmdlist[curr_idx++];
      u16 main_r_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for AUXB L
      u16 auxb_l_dl_hi = m_cmdlist[curr_idx++];
      u16 auxb_l_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for AUXB R
      u16 auxb_r_dl_hi = m_cmdlist[curr_idx++];
      u16 auxb_r_dl_lo = m_cmdlist[curr_idx++];

      SendAUXAndMix(HILO_TO_32(auxa_lrs_up), HILO_TO_32(auxb_s_up), HILO_TO_32(main_l_dl),
                    HILO_TO_32(main_r_dl), HILO_TO_32(auxb_l_dl), HILO_TO_32(auxb_r_dl));
      break;
    }

    default:
      ERROR_LOG(DSPHLE, "Unknown command in AX command list: %04x", (unsigned)cmd);
      end = true;
      break;
    }
  }
}

AXMixControl AXUCode::ConvertMixerControl(u32 mixer_control)
{
  u32 ret = 0;

  // TODO: find other UCode versions with different mixer_control values
  if (m_crc == 0x4e8a8b21)
  {
    if (mixer_control & 0x0010)
    {
      // DPL2 mixing
      ret |= MIX_MAIN_L | MIX_MAIN_R;
      if ((mixer_control & 0x0006) == 0)
        ret |= MIX_AUXB_L | MIX_AUXB_R;
      if ((mixer_control & 0x0007) == 1)
        ret |= MIX_AUXA_L | MIX_AUXA_R | MIX_AUXA_S;
    }
    else
    {
      // non-DPL2 mixing
      ret |= MIX_MAIN_L | MIX_MAIN_R;
      if (mixer_control & 0x0001)
        ret |= MIX_AUXA_L | MIX_AUXA_R;
      if (mixer_control & 0x0002)
        ret |= MIX_AUXB_L | MIX_AUXB_R;
      if (mixer_control & 0x0004)
      {
        ret |= MIX_MAIN_S;
        if (ret & MIX_AUXA_L)
          ret |= MIX_AUXA_S;
        if (ret & MIX_AUXB_L)
          ret |= MIX_AUXB_S;
      }
    }
    if (mixer_control & 0x0008)
      ret |= MIX_ALL_RAMPS;
  }
  else
  {
    // newer GameCube ucodes
    if (mixer_control & 0x0001)
      ret |= MIX_MAIN_L;
    if (mixer_control & 0x0002)
      ret |= MIX_MAIN_R;
    if (mixer_control & 0x0004)
      ret |= MIX_MAIN_S;
    if (mixer_control & 0x0008)
      ret |= MIX_MAIN_L_RAMP | MIX_MAIN_R_RAMP | MIX_MAIN_S_RAMP;

    if (mixer_control & 0x0010)
      ret |= MIX_AUXA_L;
    if (mixer_control & 0x0020)
      ret |= MIX_AUXA_R;
    if (mixer_control & 0x0040)
      ret |= MIX_AUXA_L_RAMP | MIX_AUXA_R_RAMP;
    if (mixer_control & 0x0080)
      ret |= MIX_AUXA_S;
    if (mixer_control & 0x0100)
      ret |= MIX_AUXA_S_RAMP;

    if (mixer_control & 0x0200)
      ret |= MIX_AUXB_L;
    if (mixer_control & 0x0400)
      ret |= MIX_AUXB_R;
    if (mixer_control & 0x0800)
      ret |= MIX_AUXB_L_RAMP | MIX_AUXB_R_RAMP;
    if (mixer_control & 0x1000)
      ret |= MIX_AUXB_S;
    if (mixer_control & 0x2000)
      ret |= MIX_AUXB_S_RAMP;

    // TODO: 0x4000 is used for Dolby Pro 2 sound mixing
    // It selects the input surround channel for all AUXB mixing channels.
    // This will only matter once we have ITD support.
  }

  return (AXMixControl)ret;
}

void AXUCode::SetupProcessing(u32 init_addr)
{
  const BufferDesc buffers[9] = {
      {m_samples_main_left, 32}, {m_samples_main_right, 32}, {m_samples_main_surround, 32},
      {m_samples_auxA_left, 32}, {m_samples_auxA_right, 32}, {m_samples_auxA_surround, 32},
      {m_samples_auxB_left, 32}, {m_samples_auxB_right, 32}, {m_samples_auxB_surround, 32},
  };
  InitMixingBuffers<5 /*ms*/>(init_addr, buffers);
}

void AXUCode::DownloadAndMixWithVolume(u32 addr, u16 vol_main, u16 vol_auxa, u16 vol_auxb)
{
  int* buffers_main[3] = {m_samples_main_left, m_samples_main_right, m_samples_main_surround};
  int* buffers_auxa[3] = {m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround};
  int* buffers_auxb[3] = {m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround};
  int** buffers[3] = {buffers_main, buffers_auxa, buffers_auxb};
  u16 volumes[3] = {vol_main, vol_auxa, vol_auxb};

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  for (u32 i = 0; i < 3; ++i)
  {
    int* ptr =
        reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, addr, 3 * 5 * 32 * sizeof(int)));
    // a buffer that is not in emulated memory is not mixed
    if (!ptr)
      continue;
    u16 volume = volumes[i];
    for (u32 j = 0; j < 3; ++j)
    {
      int* buffer = buffers[i][j];
      for (u32 k = 0; k < 5 * 32; ++k)
      {
        s64 sample = (s64)(s32)common_swap32(*ptr++);
        sample *= volume;
        buffer[k] += (s32)(sample >> 15);
      }
    }
  }
}

// Determines if this version of the UCode has a PBLowPassFilter in its AXPB layout.
static bool HasLpf(u32 crc)
{
  return crc != 0x4E8A8B21;
}

// Read a PB from MRAM/ARAM
void AXUCode::ReadPB(memory_manager_t& memory, u32 addr, AXPB& pb)
{
  if (HasLpf(m_crc))
  {
    u16* dst = (u16*)&pb;
    mem_copy_from_emu_swapped16(&memory, dst, addr, sizeof(pb));
  }
  else
  {
    // Skip lpf field.

    char* dst = (char*)&pb;

    constexpr size_t lpf_off = offsetof(AXPB, lpf);
    constexpr size_t lc_off = offsetof(AXPB, loop_counter);

    mem_copy_from_emu_swapped16(&memory, (u16*)dst, addr, lpf_off);
    memset(dst + lpf_off, 0, lc_off - lpf_off);
    mem_copy_from_emu_swapped16(&memory, (u16*)(dst + lc_off), addr + lpf_off, sizeof(pb) - lc_off);
  }
}

// Write a PB back to MRAM/ARAM
void AXUCode::WritePB(memory_manager_t& memory, u32 addr, const AXPB& pb)
{
  if (HasLpf(m_crc))
  {
    const u16* src = (const u16*)&pb;
    mem_copy_to_emu_swapped16(&memory, addr, src, sizeof(pb));
  }
  else
  {
    // We skip lpf in this layout.

    const char* src = (const char*)&pb;
    constexpr size_t lpf_off = offsetof(AXPB, lpf);
    constexpr size_t lc_off = offsetof(AXPB, loop_counter);

    mem_copy_to_emu_swapped16(&memory, addr, (const u16*)src, lpf_off);
    mem_copy_to_emu_swapped16(&memory, addr + lpf_off, (const u16*)(src + lc_off),
                              sizeof(pb) - lc_off);
  }
}

void AXUCode::ProcessPBList(u32 pb_addr)
{
  // Samples per millisecond. In theory DSP sampling rate can be changed from
  // 32KHz to 48KHz, but AX always process at 32KHz.
  constexpr u32 spms = 32;

  AXPB pb;

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  while (pb_addr)
  {
    AXBuffers buffers = {{m_samples_main_left, m_samples_main_right, m_samples_main_surround,
                          m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
                          m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround}};

    ReadPB(memory, pb_addr, pb);

    PBUpdate updates[PB_UPDATES_MAX];
    LoadPBUpdates(memory, pb, updates);

    for (int curr_ms = 0; curr_ms < 5; ++curr_ms)
    {
      ApplyUpdatesForMs(curr_ms, pb, pb.updates.num_updates, updates);

      ProcessVoice(&m_accelerator, pb, buffers, spms, ConvertMixerControl(pb.mixer_control),
                   m_coeffs_loaded ? m_coeffs : nullptr, false);

      // Forward the buffers
      for (auto& ptr : buffers.ptrs)
        ptr += spms;
    }

    WritePB(memory, pb_addr, pb);
    pb_addr = HILO_TO_32(pb.next_pb);
  }
}

void AXUCode::MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr)
{
  int* buffers[3] = {nullptr};

  switch (aux_id)
  {
  case 0:
    buffers[0] = m_samples_auxA_left;
    buffers[1] = m_samples_auxA_right;
    buffers[2] = m_samples_auxA_surround;
    break;

  case 1:
    buffers[0] = m_samples_auxB_left;
    buffers[1] = m_samples_auxB_right;
    buffers[2] = m_samples_auxB_surround;
    break;
  }

  // First, we need to send the contents of our AUX buffers to the CPU.
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  if (write_addr)
  {
    for (auto& buffer : buffers)
    {
      mem_copy_to_emu_swapped32(&memory, write_addr, buffer, 5 * 32 * sizeof(int));
      write_addr += 5 * 32 * sizeof(int);
    }
  }

  // Then, we read the new temp from the CPU and add to our current
  // temp.
  int* ptr = reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, read_addr,
                                                              sizeof(m_samples_main_left) +
                                                                  sizeof(m_samples_main_right) +
                                                                  sizeof(m_samples_main_surround)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;

  for (auto& sample : m_samples_main_left)
    sample += (int)common_swap32(*ptr++);
  for (auto& sample : m_samples_main_right)
    sample += (int)common_swap32(*ptr++);
  for (auto& sample : m_samples_main_surround)
    sample += (int)common_swap32(*ptr++);
}

void AXUCode::UploadLRS(u32 dst_addr)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();

  for (const auto& samples : {m_samples_main_left, m_samples_main_right, m_samples_main_surround})
  {
    mem_copy_to_emu_swapped32(&memory, dst_addr, samples, 5 * 32 * sizeof(int));
    dst_addr += 5 * 32 * sizeof(int);
  }
}

void AXUCode::SetMainLR(u32 src_addr)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  int* ptr =
      reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, src_addr, 5 * 32 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = (int)common_swap32(*ptr++);
    m_samples_main_left[i] = samp;
    m_samples_main_right[i] = samp;
    m_samples_main_surround[i] = 0;
  }
}

void AXUCode::RunCompressor(u16 threshold, u16 release_frames, u32 table_addr, u32 millis)
{
  // check for L/R samples reaching the threshold: the microcode compares the magnitude with it
  // (abs, cmp) and triggers on the carry, which is set from the threshold up
  bool triggered = false;
  for (u32 i = 0; i < 32 * millis; ++i)
  {
    const s64 left = m_samples_main_left[i];
    const s64 right = m_samples_main_right[i];
    if ((left < 0 ? -left : left) >= threshold || (right < 0 ? -right : right) >= threshold)
    {
      triggered = true;
      break;
    }
  }

  const u32 frame_byte_size = 32 * millis * sizeof(s16);
  u32 table_offset = 0;
  if (triggered)
  {
    // one attack frame based on previous frame
    table_offset = m_compressor_pos * frame_byte_size;
    // next frame will start release
    m_compressor_pos = release_frames;
  }
  else if (m_compressor_pos)
  {
    // release
    --m_compressor_pos;
    // the release ramps are located after the attack ramps
    constexpr u32 ATTACK_ENTRY_COUNT = 11;
    table_offset = (ATTACK_ENTRY_COUNT + m_compressor_pos) * frame_byte_size;
  }
  else
  {
    return;
  }

  // apply the selected ramp
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  u16* ramp = reinterpret_cast<u16*>(
      mem_get_pointer_for_range(&memory, table_addr + table_offset, 32 * millis * sizeof(u16)));
  // a buffer that is not in emulated memory is not mixed
  if (!ramp)
    return;
  for (u32 i = 0; i < 32 * millis; ++i)
  {
    u16 coef = common_swap16(*ramp++);
    m_samples_main_left[i] = (s64(m_samples_main_left[i]) * coef) >> 15;
    m_samples_main_right[i] = (s64(m_samples_main_right[i]) * coef) >> 15;
  }
}

void AXUCode::OutputSamples(u32 lr_addr, u32 surround_addr)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_to_emu_swapped32(&memory, surround_addr, m_samples_main_surround, 5 * 32 * sizeof(int));

  // 32 samples per ms, 5 ms, 2 channels
  short buffer[5 * 32 * 2];

  // Output samples clamped to 16 bits and interlaced RLRLRLRLRL...
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    s16 left = ClampS16(m_samples_main_left[i]);
    s16 right = ClampS16(m_samples_main_right[i]);

    buffer[2 * i + 0] = common_swap16(right);
    buffer[2 * i + 1] = common_swap16(left);
  }

  mem_copy_to_emu(&memory, lr_addr, buffer, sizeof(buffer));
}

void AXUCode::MixAUXBLR(u32 ul_addr, u32 dl_addr)
{
  // Upload AUXB L/R
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_to_emu_swapped32(&memory, ul_addr, m_samples_auxB_left, sizeof(m_samples_auxB_left));
  mem_copy_to_emu_swapped32(&memory, ul_addr + sizeof(m_samples_auxB_left), m_samples_auxB_right,
                            sizeof(m_samples_auxB_right));

  // Mix AUXB L/R to MAIN L/R, and replace AUXB L/R: the right one goes in inverted (the microcode
  // negates it before the add), as for the surround a Dolby Pro Logic II decoder takes from the
  // difference of the two
  int* ptr =
      reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, dl_addr, 2 * 5 * 32 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = common_swap32(*ptr++);
    m_samples_auxB_left[i] = samp;
    m_samples_main_left[i] += samp;
  }
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = common_swap32(*ptr++);
    m_samples_auxB_right[i] = samp;
    m_samples_main_right[i] -= samp;
  }
}

void AXUCode::SetOppositeLR(u32 src_addr)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  int* ptr =
      reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, src_addr, 5 * 32 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int inp = common_swap32(*ptr++);
    m_samples_main_left[i] = -inp;
    m_samples_main_right[i] = inp;
    m_samples_main_surround[i] = 0;
  }
}

void AXUCode::SendAUXAndMix(u32 auxa_lrs_up, u32 auxb_s_up, u32 main_l_dl, u32 main_r_dl,
                            u32 auxb_l_dl, u32 auxb_r_dl)
{
  // Upload AUXA LRS
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_to_emu_swapped32(&memory, auxa_lrs_up, m_samples_auxA_left, 32 * 5 * sizeof(int));
  mem_copy_to_emu_swapped32(&memory, auxa_lrs_up + 32 * 5 * sizeof(int), m_samples_auxA_right,
                            32 * 5 * sizeof(int));
  mem_copy_to_emu_swapped32(&memory, auxa_lrs_up + 2 * 32 * 5 * sizeof(int),
                            m_samples_auxA_surround, 32 * 5 * sizeof(int));

  // Upload AUXB S
  mem_copy_to_emu_swapped32(&memory, auxb_s_up, m_samples_auxB_surround,
                            sizeof(m_samples_auxB_surround));

  // Download buffers and addresses
  int* const dl_buffers[4] = {
      m_samples_main_left,
      m_samples_main_right,
      m_samples_auxB_left,
      m_samples_auxB_right,
  };
  const u32 dl_addrs[4] = {
      main_l_dl,
      main_r_dl,
      auxb_l_dl,
      auxb_r_dl,
  };

  // Download and mix
  for (size_t i = 0; i < 4; ++i)
  {
    const int* dl_src = reinterpret_cast<int*>(
        mem_get_pointer_for_range(&memory, dl_addrs[i], 32 * 5 * sizeof(int)));
    // a buffer that is not in emulated memory is not mixed
    if (!dl_src)
      continue;
    for (size_t j = 0; j < 32 * 5; ++j)
      dl_buffers[i][j] += (int)common_swap32(*dl_src++);
  }
}

void AXUCode::HandleMail(u32 mail)
{
  if (m_upload_setup_in_progress)
  {
    PrepareBootUCode(mail);
    return;
  }

  switch (m_mail_state)
  {
  case MailState::WaitingForCmdListSize:
    if ((mail & MAIL_CMDLIST_MASK) == MAIL_CMDLIST)
    {
      // A command list address is going to be sent next.
      m_cmdlist_size = static_cast<u16>(mail & ~MAIL_CMDLIST_MASK);
      m_mail_state = MailState::WaitingForCmdListAddress;
    }
    else
    {
      ERROR_LOG(DSPHLE, "Unknown mail sent to AX::HandleMail; expected command list: %08x", mail);
    }
    break;

  case MailState::WaitingForCmdListAddress:
    CopyCmdList(mail, m_cmdlist_size);
    HandleCommandList();
    m_cmdlist_size = 0;
    SignalWorkEnd();
    m_mail_state = MailState::WaitingForNextTask;
    break;

  case MailState::WaitingForNextTask:
    if ((mail & TASK_MAIL_MASK) != TASK_MAIL_TO_DSP)
    {
      WARN_LOG(DSPHLE, "Rendering task without prefix CDD1: %08x", mail);
      mail = TASK_MAIL_TO_DSP | (mail & ~TASK_MAIL_MASK);
      // The actual uCode does not check for the CDD1 prefix.
    }

    switch (mail)
    {
    case MAIL_RESUME:
      // Acknowledge the resume request
      dsp_mail_push(m_mail_handler, DSP_RESUME, true, 0);
      m_mail_state = MailState::WaitingForCmdListSize;
      break;

    case MAIL_NEW_UCODE:
      m_upload_setup_in_progress = true;
      // Relevant when this uCode is resumed after switching.
      // The resume mail is sent via the NeedsResumeMail() check above
      // (and the flag corresponding to it is set by PrepareBootUCode).
      m_mail_state = MailState::WaitingForCmdListSize;
      break;

    case MAIL_RESET:
      dsp_hle_set_ucode(m_dsphle, UCODE_ROM);
      break;

    case MAIL_CONTINUE:
      // We don't have to do anything here - the CPU does not wait for a ACK
      // and sends a cmdlist mail just after.
      m_mail_state = MailState::WaitingForCmdListSize;
      break;

    default:
      WARN_LOG(DSPHLE, "Unknown task mail: %08x", mail);
      break;
    }
    break;
  }
}

void AXUCode::CopyCmdList(u32 addr, u16 size)
{
  if (size >= sizeof(m_cmdlist) / sizeof(m_cmdlist[0]))
  {
    ERROR_LOG(DSPHLE, "Command list at %08x is too large: size=%u", addr, (unsigned)size);
    return;
  }

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_from_emu_swapped16(&memory, m_cmdlist, addr, size * sizeof(u16));
}

void AXUCode::Update()
{
  // Used for UCode switching.
  if (NeedsResumeMail())
  {
    dsp_mail_push(m_mail_handler, DSP_RESUME, true, 0);
  }
}

void AXUCode::DoAXState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_cmdlist);
  POINTER_WRAP_DO(p, m_cmdlist_size);
  POINTER_WRAP_DO(p, m_mail_state);

  POINTER_WRAP_DO(p, m_samples_main_left);
  POINTER_WRAP_DO(p, m_samples_main_right);
  POINTER_WRAP_DO(p, m_samples_main_surround);
  POINTER_WRAP_DO(p, m_samples_auxA_left);
  POINTER_WRAP_DO(p, m_samples_auxA_right);
  POINTER_WRAP_DO(p, m_samples_auxA_surround);
  POINTER_WRAP_DO(p, m_samples_auxB_left);
  POINTER_WRAP_DO(p, m_samples_auxB_right);
  POINTER_WRAP_DO(p, m_samples_auxB_surround);

  // the checksum is stored as a flag, then the checksum only when set
  const bool old_loaded = m_coeffs_loaded;
  const u32 old_checksum = m_coeffs_checksum;
  pointer_wrap_do_bool(p, &m_coeffs_loaded);
  if (m_coeffs_loaded)
    POINTER_WRAP_DO(p, m_coeffs_checksum);

  if (pointer_wrap_is_read(p) && m_coeffs_loaded &&
      (!old_loaded || old_checksum != m_coeffs_checksum))
  {
    if (!LoadResamplingCoefficients(true, m_coeffs_checksum))
    {
      Core::DisplayMessage("Could not find the DSP polyphase resampling coefficients used by the "
                           "savestate. Aborting load state.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
    }
  }

  POINTER_WRAP_DO(p, m_compressor_pos);

  dsp_accel_do_state(&m_accelerator, p);
}

void AXUCode::DoState(pointer_wrap_t* p)
{
  DoStateShared(p);
  DoAXState(p);
}
}  // namespace DSP::HLE
