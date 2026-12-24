// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
#define AX_WII  // Used in AXVoice.

#include "Core/HW/DSPHLE/UCodes/AXWii.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/MailHandler.h"
#include "Core/HW/DSPHLE/UCodes/AXStructs.h"
#include "Core/HW/DSPHLE/UCodes/AXVoice.h"
#include "Core/HW/DSPHLE/UCodes/UCodes.h"
#include "Core/HW/Memmap.h"

namespace DSP::HLE
{
AXWiiUCode::AXWiiUCode(dsp_hle_t* dsphle, u32 crc)
    : AXUCode(dsphle, crc, false), m_last_main_volume(0x8000)
{
  INFO_LOG(DSPHLE, "Instantiating AXWiiUCode: crc=%08x", crc);

  for (u16& volume : m_last_aux_volumes)
    volume = 0x8000;

  m_old_axwii = crc == 0xfa450138 || crc == 0x7699af32;
  m_new_filter = crc == 0x347112ba || crc == 0x4cc52064;

  dsp_accel_init(&m_accelerator, &dsp_hle_get_system(dsphle).GetDSP(), DSP_ACCEL_AXWII, NULL);
}

void AXWiiUCode::Initialize()
{
  InitializeShared();
}

void AXWiiUCode::HandleCommandList()
{
  // Temp variables for addresses computation
  u16 addr_hi, addr_lo;
  u16 addr2_hi, addr2_lo;
  u16 volume;

  u32 pb_addr = 0;

  u32 curr_idx = 0;
  bool end = false;
  while (!end)
  {
    u16 cmd = m_cmdlist[curr_idx++];

    if (m_old_axwii)
    {
      switch (cmd)
      {
        // Some of these commands are unknown, or unused in this AX HLE.
        // We still need to skip their arguments using "curr_idx += N".

      case CMD_SETUP_OLD:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        SetupProcessing(HILO_TO_32(addr));
        break;

      case CMD_ADD_TO_LR_OLD:
      case CMD_SUB_TO_LR_OLD:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        AddToLR(HILO_TO_32(addr), cmd == CMD_SUB_TO_LR_OLD);
        break;

      case CMD_ADD_SUB_TO_LR_OLD:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        AddSubToLR(HILO_TO_32(addr));
        break;

      case CMD_PB_ADDR_OLD:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        pb_addr = HILO_TO_32(addr);
        break;

      case CMD_PROCESS_OLD:
        ProcessPBList(pb_addr);
        break;

      case CMD_MIX_AUXA_OLD:
      case CMD_MIX_AUXB_OLD:
      case CMD_MIX_AUXC_OLD:
        volume = m_cmdlist[curr_idx++];
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        addr2_hi = m_cmdlist[curr_idx++];
        addr2_lo = m_cmdlist[curr_idx++];
        MixAUXSamples(cmd - CMD_MIX_AUXA_OLD, HILO_TO_32(addr), HILO_TO_32(addr2), volume);
        break;

      case CMD_UPL_AUXA_MIX_LRSC_OLD:
      case CMD_UPL_AUXB_MIX_LRSC_OLD:
      {
        volume = m_cmdlist[curr_idx++];
        u32 addresses[6] = {
            (u32)(m_cmdlist[curr_idx + 0] << 16) | m_cmdlist[curr_idx + 1],
            (u32)(m_cmdlist[curr_idx + 2] << 16) | m_cmdlist[curr_idx + 3],
            (u32)(m_cmdlist[curr_idx + 4] << 16) | m_cmdlist[curr_idx + 5],
            (u32)(m_cmdlist[curr_idx + 6] << 16) | m_cmdlist[curr_idx + 7],
            (u32)(m_cmdlist[curr_idx + 8] << 16) | m_cmdlist[curr_idx + 9],
            (u32)(m_cmdlist[curr_idx + 10] << 16) | m_cmdlist[curr_idx + 11],
        };
        curr_idx += 12;
        UploadAUXMixLRSC(cmd == CMD_UPL_AUXB_MIX_LRSC_OLD, addresses, volume);
        break;
      }

      case CMD_COMPRESSOR_OLD:
      {
        u16 threshold = m_cmdlist[curr_idx++];
        u16 frames = m_cmdlist[curr_idx++];
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        RunCompressor(threshold, frames, HILO_TO_32(addr), 3);
        break;
      }

      case CMD_OUTPUT_OLD:
      case CMD_OUTPUT_DPL2_OLD:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        addr2_hi = m_cmdlist[curr_idx++];
        addr2_lo = m_cmdlist[curr_idx++];
        OutputSamples(HILO_TO_32(addr2), HILO_TO_32(addr), 0x8000, cmd == CMD_OUTPUT_DPL2_OLD);
        break;

      case CMD_WM_OUTPUT_OLD:
      {
        u32 addresses[4] = {
            (u32)(m_cmdlist[curr_idx + 0] << 16) | m_cmdlist[curr_idx + 1],
            (u32)(m_cmdlist[curr_idx + 2] << 16) | m_cmdlist[curr_idx + 3],
            (u32)(m_cmdlist[curr_idx + 4] << 16) | m_cmdlist[curr_idx + 5],
            (u32)(m_cmdlist[curr_idx + 6] << 16) | m_cmdlist[curr_idx + 7],
        };
        curr_idx += 8;
        OutputWMSamples(addresses);
        break;
      }

      case CMD_END_OLD:
        end = true;
        break;
      }
    }
    else
    {
      switch (cmd)
      {
        // Some of these commands are unknown, or unused in this AX HLE.
        // We still need to skip their arguments using "curr_idx += N".

      case CMD_SETUP:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        SetupProcessing(HILO_TO_32(addr));
        break;

      case CMD_ADD_TO_LR:
      case CMD_SUB_TO_LR:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        AddToLR(HILO_TO_32(addr), cmd == CMD_SUB_TO_LR);
        break;

      case CMD_ADD_SUB_TO_LR:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        AddSubToLR(HILO_TO_32(addr));
        break;

      case CMD_PROCESS:
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        ProcessPBList(HILO_TO_32(addr));
        break;

      case CMD_MIX_AUXA:
      case CMD_MIX_AUXB:
      case CMD_MIX_AUXC:
        volume = m_cmdlist[curr_idx++];
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        addr2_hi = m_cmdlist[curr_idx++];
        addr2_lo = m_cmdlist[curr_idx++];
        MixAUXSamples(cmd - CMD_MIX_AUXA, HILO_TO_32(addr), HILO_TO_32(addr2), volume);
        break;

      case CMD_UPL_AUXA_MIX_LRSC:
      case CMD_UPL_AUXB_MIX_LRSC:
      {
        volume = m_cmdlist[curr_idx++];
        u32 addresses[6] = {
            (u32)(m_cmdlist[curr_idx + 0] << 16) | m_cmdlist[curr_idx + 1],
            (u32)(m_cmdlist[curr_idx + 2] << 16) | m_cmdlist[curr_idx + 3],
            (u32)(m_cmdlist[curr_idx + 4] << 16) | m_cmdlist[curr_idx + 5],
            (u32)(m_cmdlist[curr_idx + 6] << 16) | m_cmdlist[curr_idx + 7],
            (u32)(m_cmdlist[curr_idx + 8] << 16) | m_cmdlist[curr_idx + 9],
            (u32)(m_cmdlist[curr_idx + 10] << 16) | m_cmdlist[curr_idx + 11],
        };
        curr_idx += 12;
        UploadAUXMixLRSC(cmd == CMD_UPL_AUXB_MIX_LRSC, addresses, volume);
        break;
      }

      case CMD_COMPRESSOR:
      {
        u16 threshold = m_cmdlist[curr_idx++];
        u16 frames = m_cmdlist[curr_idx++];
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        RunCompressor(threshold, frames, HILO_TO_32(addr), 3);
        break;
      }

      case CMD_OUTPUT:
      case CMD_OUTPUT_DPL2:
        volume = m_crc == 0xd9c4bf34 ? 0x8000 : m_cmdlist[curr_idx++];
        addr_hi = m_cmdlist[curr_idx++];
        addr_lo = m_cmdlist[curr_idx++];
        addr2_hi = m_cmdlist[curr_idx++];
        addr2_lo = m_cmdlist[curr_idx++];
        OutputSamples(HILO_TO_32(addr2), HILO_TO_32(addr), volume, cmd == CMD_OUTPUT_DPL2);
        break;

      case CMD_WM_OUTPUT:
      {
        u32 addresses[4] = {
            (u32)(m_cmdlist[curr_idx + 0] << 16) | m_cmdlist[curr_idx + 1],
            (u32)(m_cmdlist[curr_idx + 2] << 16) | m_cmdlist[curr_idx + 3],
            (u32)(m_cmdlist[curr_idx + 4] << 16) | m_cmdlist[curr_idx + 5],
            (u32)(m_cmdlist[curr_idx + 6] << 16) | m_cmdlist[curr_idx + 7],
        };
        curr_idx += 8;
        OutputWMSamples(addresses);
        break;
      }

      case CMD_END:
        end = true;
        break;
      }
    }
  }
}

void AXWiiUCode::SetupProcessing(u32 init_addr)
{
  const BufferDesc buffers[20] = {
      {m_samples_main_left, 32}, {m_samples_main_right, 32}, {m_samples_main_surround, 32},
      {m_samples_auxA_left, 32}, {m_samples_auxA_right, 32}, {m_samples_auxA_surround, 32},
      {m_samples_auxB_left, 32}, {m_samples_auxB_right, 32}, {m_samples_auxB_surround, 32},
      {m_samples_auxC_left, 32}, {m_samples_auxC_right, 32}, {m_samples_auxC_surround, 32},

      {m_samples_wm0, 6},        {m_samples_aux0, 6},        {m_samples_wm1, 6},
      {m_samples_aux1, 6},       {m_samples_wm2, 6},         {m_samples_aux2, 6},
      {m_samples_wm3, 6},        {m_samples_aux3, 6},
  };
  InitMixingBuffers<3 /*ms*/>(init_addr, buffers);
}

void AXWiiUCode::AddToLR(u32 val_addr, bool neg)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  int* ptr =
      reinterpret_cast<int*>(mem_get_pointer_for_range(&memory, val_addr, 32 * 3 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (int i = 0; i < 32 * 3; ++i)
  {
    int val = (int)common_swap32(*ptr++);
    if (neg)
      val = -val;

    m_samples_main_left[i] += val;
    m_samples_main_right[i] += val;
  }
}

void AXWiiUCode::AddSubToLR(u32 val_addr)
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  int* ptr = reinterpret_cast<int*>(
      mem_get_pointer_for_range(&memory, val_addr, 2 * 32 * 3 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (int i = 0; i < 32 * 3; ++i)
  {
    int val = (int)common_swap32(*ptr++);
    m_samples_main_left[i] += val;
  }
  for (int i = 0; i < 32 * 3; ++i)
  {
    int val = (int)common_swap32(*ptr++);
    m_samples_main_right[i] -= val;
  }
}

AXMixControl AXWiiUCode::ConvertMixerControl(u32 mixer_control)
{
  u32 ret = 0;

  if (mixer_control & 0x00000001)
    ret |= MIX_MAIN_L;
  if (mixer_control & 0x00000002)
    ret |= MIX_MAIN_R;
  if (mixer_control & 0x00000004)
    ret |= MIX_MAIN_L | MIX_MAIN_R | MIX_MAIN_L_RAMP | MIX_MAIN_R_RAMP;
  if (mixer_control & 0x00000008)
    ret |= MIX_MAIN_S;
  if (mixer_control & 0x00000010)
    ret |= MIX_MAIN_S | MIX_MAIN_S_RAMP;
  if (mixer_control & 0x00010000)
    ret |= MIX_AUXA_L;
  if (mixer_control & 0x00020000)
    ret |= MIX_AUXA_R;
  if (mixer_control & 0x00040000)
    ret |= MIX_AUXA_L | MIX_AUXA_R | MIX_AUXA_L_RAMP | MIX_AUXA_R_RAMP;
  if (mixer_control & 0x00080000)
    ret |= MIX_AUXA_S;
  if (mixer_control & 0x00100000)
    ret |= MIX_AUXA_S | MIX_AUXA_S_RAMP;
  if (mixer_control & 0x00200000)
    ret |= MIX_AUXB_L;
  if (mixer_control & 0x00400000)
    ret |= MIX_AUXB_R;
  if (mixer_control & 0x00800000)
    ret |= MIX_AUXB_L | MIX_AUXB_R | MIX_AUXB_L_RAMP | MIX_AUXB_R_RAMP;
  if (mixer_control & 0x01000000)
    ret |= MIX_AUXB_S;
  if (mixer_control & 0x02000000)
    ret |= MIX_AUXB_S | MIX_AUXB_S_RAMP;
  if (mixer_control & 0x04000000)
    ret |= MIX_AUXC_L;
  if (mixer_control & 0x08000000)
    ret |= MIX_AUXC_R;
  if (mixer_control & 0x10000000)
    ret |= MIX_AUXC_L | MIX_AUXC_R | MIX_AUXC_L_RAMP | MIX_AUXC_R_RAMP;
  if (mixer_control & 0x20000000)
    ret |= MIX_AUXC_S;
  if (mixer_control & 0x40000000)
    ret |= MIX_AUXC_S | MIX_AUXC_S_RAMP;

  return (AXMixControl)ret;
}

void AXWiiUCode::GenerateVolumeRamp(u16* output, u16 vol1, u16 vol2, size_t nvals)
{
  // step i is vol1 + (vol2 - vol1) * (i + 1) / nvals rounded down, exactly, so the ramp ends
  // on vol2: the whole part of the step and its remainder in nvals-ths are carried apart
  const s32 n = (s32)nvals;
  const s32 delta = (s32)vol2 - (s32)vol1;
  s32 step = delta / n;
  s32 step_rem = delta - step * n;
  if (step_rem < 0)
  {
    step--;
    step_rem += n;
  }
  s32 curr = vol1;
  s32 curr_rem = 0;
  for (size_t i = 0; i < nvals; ++i)
  {
    curr += step;
    curr_rem += step_rem;
    if (curr_rem >= n)
    {
      curr_rem -= n;
      curr++;
    }
    output[i] = (u16)curr;
  }
}

void AXWiiUCode::ReadPB(memory_manager_t& memory, u32 addr, AXPBWii& pb)
{
  // The Wii PB memory layout changed twice.
  // For HLE, we use the largest struct version.
  char* dst = (char*)&pb;
  constexpr size_t updates_begin = offsetof(AXPBWii, updates);
  constexpr size_t updates_end = offsetof(AXPBWii, updates) + sizeof(PBUpdatesWii);
  constexpr size_t gap_begin = offsetof(AXPBWii, hpf) + sizeof(PBHighPassFilter);
  constexpr size_t gap_end = offsetof(AXPBWii, biquad) + sizeof(PBBiquadFilter);
  switch (m_crc)
  {
  case 0x7699af32:
  case 0xfa450138:
    // The hpf field is a bit smaller than the biquad. Skip the difference.
    mem_copy_from_emu_swapped16(&memory, (u16*)dst, addr, gap_begin);
    memset(dst + gap_begin, 0, gap_end - gap_begin);
    mem_copy_from_emu_swapped16(&memory, (u16*)(dst + gap_end), addr + gap_begin,
                                sizeof(pb) - gap_end);
    break;
  case 0xd9c4bf34:
  case 0xadbc06bd:
    // Skip updates field and skip gap after hpf.
    mem_copy_from_emu_swapped16(&memory, (u16*)dst, addr, updates_begin);
    memset(dst + updates_begin, 0, sizeof(PBUpdatesWii));
    mem_copy_from_emu_swapped16(&memory, (u16*)(dst + updates_end), addr + updates_begin,
                                gap_begin - updates_end);
    memset(dst + gap_begin, 0, gap_end - gap_begin);
    mem_copy_from_emu_swapped16(&memory, (u16*)(dst + gap_end), addr + gap_begin,
                                sizeof(pb) - gap_end);
    break;
  case 0x347112ba:
  case 0x4cc52064:
    // Just skip updates field.
    mem_copy_from_emu_swapped16(&memory, (u16*)dst, addr, updates_begin);
    memset(dst + updates_begin, 0, sizeof(PBUpdatesWii));
    mem_copy_from_emu_swapped16(&memory, (u16*)(dst + updates_end), addr + updates_begin,
                                sizeof(pb) - updates_end);
    break;
  }
}

void AXWiiUCode::WritePB(memory_manager_t& memory, u32 addr, const AXPBWii& pb)
{
  const char* src = (const char*)&pb;
  constexpr size_t updates_begin = offsetof(AXPBWii, updates);
  constexpr size_t updates_end = offsetof(AXPBWii, updates) + sizeof(PBUpdatesWii);
  constexpr size_t gap_begin = offsetof(AXPBWii, hpf) + sizeof(PBHighPassFilter);
  constexpr size_t gap_end = offsetof(AXPBWii, biquad) + sizeof(PBBiquadFilter);
  switch (m_crc)
  {
  case 0x7699af32:
  case 0xfa450138:
    mem_copy_to_emu_swapped16(&memory, addr, (const u16*)src, gap_begin);
    mem_copy_to_emu_swapped16(&memory, addr + gap_begin, (const u16*)(src + gap_end),
                              sizeof(pb) - gap_end);
    break;
  case 0xd9c4bf34:
  case 0xadbc06bd:
    mem_copy_to_emu_swapped16(&memory, addr, (const u16*)src, updates_begin);
    mem_copy_to_emu_swapped16(&memory, addr + updates_begin, (const u16*)(src + updates_end),
                              gap_begin - updates_end);
    mem_copy_to_emu_swapped16(&memory, addr + gap_begin, (const u16*)(src + gap_end),
                              sizeof(pb) - gap_end);
    break;
  case 0x347112ba:
  case 0x4cc52064:
    mem_copy_to_emu_swapped16(&memory, addr, (const u16*)src, updates_begin);
    mem_copy_to_emu_swapped16(&memory, addr + updates_begin, (const u16*)(src + updates_end),
                              sizeof(pb) - updates_end);
    break;
  }
}

void AXWiiUCode::ProcessPBList(u32 pb_addr)
{
  // Samples per millisecond. In theory DSP sampling rate can be changed from
  // 32KHz to 48KHz, but AX always process at 32KHz.
  constexpr u32 spms = 32;

  AXPBWii pb;

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  while (pb_addr)
  {
    AXBuffers buffers = {{m_samples_main_left, m_samples_main_right, m_samples_main_surround,
                          m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
                          m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround,
                          m_samples_auxC_left, m_samples_auxC_right, m_samples_auxC_surround,
                          m_samples_wm0,       m_samples_aux0,       m_samples_wm1,
                          m_samples_aux1,      m_samples_wm2,        m_samples_aux2,
                          m_samples_wm3,       m_samples_aux3}};

    ReadPB(memory, pb_addr, pb);

    if (m_old_axwii &&
        (pb.updates.num_updates[0] | pb.updates.num_updates[1] | pb.updates.num_updates[2]))
    {
      PBUpdate updates[PB_UPDATES_MAX];
      LoadPBUpdates(memory, pb, updates);
      for (int curr_ms = 0; curr_ms < 3; ++curr_ms)
      {
        ApplyUpdatesForMs(curr_ms, pb, pb.updates.num_updates, updates);
        ProcessVoice(&m_accelerator, pb, buffers, spms,
                     ConvertMixerControl(HILO_TO_32(pb.mixer_control)),
                     m_coeffs_loaded ? m_coeffs : nullptr, m_new_filter);

        // Forward the buffers
        for (auto& ptr : buffers.regular_ptrs)
          ptr += spms;
        for (auto& ptr : buffers.wiimote_ptrs)
          ptr += 6;
      }
    }
    else
    {
      ProcessVoice(&m_accelerator, pb, buffers, 96,
                   ConvertMixerControl(HILO_TO_32(pb.mixer_control)),
                   m_coeffs_loaded ? m_coeffs : nullptr, m_new_filter);
    }

    WritePB(memory, pb_addr, pb);
    pb_addr = HILO_TO_32(pb.next_pb);
  }
}

void AXWiiUCode::MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr, u16 volume)
{
  u16 volume_ramp[96];
  GenerateVolumeRamp(volume_ramp, m_last_aux_volumes[aux_id], volume, 96);
  m_last_aux_volumes[aux_id] = volume;

  int* const main_buffers[3] = {
      m_samples_main_left,
      m_samples_main_right,
      m_samples_main_surround,
  };

  const int* buffers[3] = {};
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

  case 2:
    buffers[0] = m_samples_auxC_left;
    buffers[1] = m_samples_auxC_right;
    buffers[2] = m_samples_auxC_surround;
    break;
  }

  // Send the content of AUX buffers to the CPU
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  if (write_addr)
  {
    for (const auto& buffer : buffers)
    {
      mem_copy_to_emu_swapped32(&memory, write_addr, buffer, 3 * 32 * sizeof(int));
      write_addr += 3 * 32 * sizeof(int);
    }
  }

  // Then read the buffers from the CPU and add to our main buffers.
  const int* ptr = reinterpret_cast<int*>(
      mem_get_pointer_for_range(&memory, read_addr, 3 * 3 * 32 * sizeof(int)));
  // a buffer that is not in emulated memory is not mixed
  if (!ptr)
    return;
  for (auto& main_buffer : main_buffers)
  {
    for (u32 j = 0; j < 3 * 32; ++j)
    {
      s64 sample = (s64)(s32)common_swap32(*ptr++);
      sample *= volume_ramp[j];
      main_buffer[j] += (s32)(sample >> 15);
    }
  }
}

void AXWiiUCode::UploadAUXMixLRSC(int aux_id, u32* addresses, u16 volume)
{
  int* aux_left = aux_id ? m_samples_auxB_left : m_samples_auxA_left;
  int* aux_right = aux_id ? m_samples_auxB_right : m_samples_auxA_right;
  int* aux_surround = aux_id ? m_samples_auxB_surround : m_samples_auxA_surround;
  int* auxc_buffer = aux_id ? m_samples_auxC_surround : m_samples_auxC_right;

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_to_emu_swapped32(&memory, addresses[0], aux_left, 96 * sizeof(int));
  mem_copy_to_emu_swapped32(&memory, addresses[0] + 96 * sizeof(int), aux_right, 96 * sizeof(int));
  mem_copy_to_emu_swapped32(&memory, addresses[0] + 2 * 96 * sizeof(int), aux_surround,
                            96 * sizeof(int));

  mem_copy_to_emu_swapped32(&memory, addresses[1], auxc_buffer, 96 * sizeof(int));

  u16 volume_ramp[96];
  GenerateVolumeRamp(volume_ramp, m_last_aux_volumes[aux_id], volume, 96);
  m_last_aux_volumes[aux_id] = volume;

  int* mix_dest[4] = {m_samples_main_left, m_samples_main_right, m_samples_main_surround,
                      m_samples_auxC_left};
  for (u32 mix_i = 0; mix_i < 4; ++mix_i)
  {
    mem_copy_from_emu_swapped32(&memory, aux_left, addresses[2 + mix_i], 96 * sizeof(int));

    for (u32 i = 0; i < 96; ++i)
    {
      s64 sample = (s64)(s32)aux_left[i];
      sample *= volume_ramp[i];
      mix_dest[mix_i][i] += (s32)(sample >> 15);
    }
  }
}

void AXWiiUCode::OutputSamples(u32 lr_addr, u32 surround_addr, u16 volume, bool upload_auxc)
{
  u16 volume_ramp[96];
  GenerateVolumeRamp(volume_ramp, m_last_main_volume, volume, 96);
  m_last_main_volume = volume;

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  mem_copy_to_emu_swapped32(&memory, surround_addr, m_samples_main_surround, 3 * 32 * sizeof(int));

  if (upload_auxc)
  {
    mem_copy_to_emu_swapped32(&memory, surround_addr + 3 * 32 * sizeof(int), m_samples_auxC_left,
                              3 * 32 * sizeof(int));
  }

  // Clamp internal buffers to 16 bits.
  for (size_t i = 0; i < 96; ++i)
  {
    // Cast to s64 to avoid overflow.
    s64 left = m_samples_main_left[i];
    s64 right = m_samples_main_right[i];

    // Apply global volume.
    left = (left * volume_ramp[i]) >> 15;
    right = (right * volume_ramp[i]) >> 15;

    m_samples_main_left[i] = ClampS16(left);
    m_samples_main_right[i] = ClampS16(right);
  }

  s16 buffer[3 * 32 * 2];
  for (size_t i = 0; i < 3 * 32; ++i)
  {
    buffer[2 * i] = common_swap16(m_samples_main_right[i]);
    buffer[2 * i + 1] = common_swap16(m_samples_main_left[i]);
  }

  mem_copy_to_emu(&memory, lr_addr, buffer, sizeof(buffer));
  dsp_mail_push(m_mail_handler, DSP_SYNC, true, 0);
}

void AXWiiUCode::OutputWMSamples(u32* addresses)
{
  int* buffers[] = {m_samples_wm0, m_samples_wm1, m_samples_wm2, m_samples_wm3};

  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  for (u32 i = 0; i < 4; ++i)
  {
    int* in = buffers[i];
    u16* out = reinterpret_cast<u16*>(
        mem_get_pointer_for_range(&memory, addresses[i], 3 * 6 * sizeof(s16)));
    // a buffer that is not in emulated memory is not mixed
    if (!out)
      continue;
    for (u32 j = 0; j < 3 * 6; ++j)
    {
      s16 sample = ClampS16(in[j]);
      out[j] = common_swap16((u16)sample);
    }
  }
}

void AXWiiUCode::DoState(pointer_wrap_t* p)
{
  DoStateShared(p);
  DoAXState(p);

  POINTER_WRAP_DO(p, m_samples_auxC_left);
  POINTER_WRAP_DO(p, m_samples_auxC_right);
  POINTER_WRAP_DO(p, m_samples_auxC_surround);

  POINTER_WRAP_DO(p, m_samples_wm0);
  POINTER_WRAP_DO(p, m_samples_wm1);
  POINTER_WRAP_DO(p, m_samples_wm2);
  POINTER_WRAP_DO(p, m_samples_wm3);

  POINTER_WRAP_DO(p, m_samples_aux0);
  POINTER_WRAP_DO(p, m_samples_aux1);
  POINTER_WRAP_DO(p, m_samples_aux2);
  POINTER_WRAP_DO(p, m_samples_aux3);

  POINTER_WRAP_DO(p, m_last_main_volume);
  POINTER_WRAP_DO(p, m_last_aux_volumes);
}
}  // namespace DSP::HLE
