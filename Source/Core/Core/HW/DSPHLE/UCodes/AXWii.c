/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* High-level emulation for the Wii's AX UCode: the GameCube's (AX.c), with another bus, the
 * Wii Remotes' speakers, frames of 3 ms, and commands and parameter blocks of its own. */

#include "Core/HW/DSPHLE/UCodes/AX.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"

typedef struct ax_wii_ucode
{
   ax_ucode_t ax;

   s32 auxc_samples[3][AX_WII_SAMPLES];
   /* main 0, aux 0, main 1, aux 1, ... */
   s32 wm_samples[AX_WM_BUFFERS][AX_WM_SAMPLES];

   /* Are we implementing an old version of AXWii which still has updates? */
   bool old_axwii;
   /* Late AXWii versions support Wiimote filtering and a biquad filter. */
   bool new_filter;

   /* Last volume values for MAIN and AUX. Used to generate volume ramps to
    * interpolate nicely between old and new volume values. */
   u16 last_main_volume;
   u16 last_aux_volumes[3];
} ax_wii_ucode_t;

#define AX_WII
#include "Core/HW/DSPHLE/UCodes/AXVoice.h"

enum
{
   CMD_SETUP = 0x00,
   CMD_ADD_TO_LR = 0x01,
   CMD_SUB_TO_LR = 0x02,
   CMD_ADD_SUB_TO_LR = 0x03,
   CMD_PROCESS = 0x04,
   CMD_MIX_AUXA = 0x05,
   CMD_MIX_AUXB = 0x06,
   CMD_MIX_AUXC = 0x07,
   CMD_UPL_AUXA_MIX_LRSC = 0x08,
   CMD_UPL_AUXB_MIX_LRSC = 0x09,
   CMD_COMPRESSOR = 0x0A,
   CMD_OUTPUT = 0x0B, /* without a volume in the old versions */
   CMD_OUTPUT_DPL2 = 0x0C,
   CMD_WM_OUTPUT = 0x0D,
   CMD_END = 0x0E,

   /* The old versions have this one more, and those from CMD_PROCESS on after it */
   CMD_PB_ADDR_OLD = 0x04,
   CMD_PB_ADDR = 0x10000 /* no word is */
};

/* ---- The voices */

static u32 ax_wii_convert_mixer_control(u32 control)
{
   u32 mix = 0;
   u32 bus;

   /* 5 bits a bus, the main one's at the bottom, the others' at 16, 21 and 26 */
   for (bus = 0; bus < 4; bus++)
   {
      const u32 left     = bus * 3 + AX_LEFT;
      const u32 right    = bus * 3 + AX_RIGHT;
      const u32 surround = bus * 3 + AX_SURROUND;
      const u32 bits     = bus ? control >> (11 + 5 * bus) : control;
      if (bits & 0x01)
         mix |= AX_MIX(left);
      if (bits & 0x02)
         mix |= AX_MIX(right);
      if (bits & 0x04)
         mix |= AX_MIX(left) | AX_MIX(right) | AX_MIX_RAMP(left) | AX_MIX_RAMP(right);
      if (bits & 0x08)
         mix |= AX_MIX(surround);
      if (bits & 0x10)
         mix |= AX_MIX(surround) | AX_MIX_RAMP(surround);
   }
   return mix;
}

/* A part of a PB that is in emulated memory, of which not all versions have every one */
typedef struct ax_pb_part
{
   u16 offset; /* in ax_pb_wii_t */
   u16 memory; /* in emulated memory */
   u16 size;
} ax_pb_part_t;

/* The Wii PB memory layout changed twice: the updates went, then the high-pass filter became a
 * biquad one and the remote got a filter. What is there is one behind another in all of them. For
 * HLE, we use the largest struct version, and leave what a version does not have zero.
 *
 * The microcodes 0xfa450138 (whose PB is 0x120 bytes), 0x347112ba and 0x4cc52064 (0x140) read
 * theirs from just these places. Those of 0xd9c4bf34 and 0xadbc06bd are not checked: they come
 * between the first and the others. */
static u32 ax_wii_pb_parts(u32 crc, ax_pb_part_t *parts)
{
   const u32 no_remote_iir = offsetof(ax_pb_wii_t, remote_iir);
   const u32 updates     = offsetof(ax_pb_wii_t, updates);
   const u32 updates_end = updates + sizeof(ax_pb_updates_wii_t);
   /* the high-pass filter is a bit smaller than the biquad one that took its place */
   const u32 gap     = offsetof(ax_pb_wii_t, biquad) + sizeof(ax_pb_high_pass_filter_t);
   const u32 gap_end = offsetof(ax_pb_wii_t, biquad) + sizeof(ax_pb_biquad_filter_t);

   parts[0].offset = 0;
   parts[0].memory = 0;
   switch (crc)
   {
   case 0x7699af32:
   case 0xfa450138:
      parts[0].size   = gap;
      parts[1].offset = gap_end;
      parts[1].memory = gap;
      parts[1].size   = no_remote_iir - gap_end;
      return 2;
   case 0x347112ba:
   case 0x4cc52064:
      /* no updates */
      parts[0].size   = updates;
      parts[1].offset = updates_end;
      parts[1].memory = updates;
      parts[1].size   = sizeof(ax_pb_wii_t) - updates_end;
      return 2;
   default:
      /* no updates and no biquad filter: 0xd9c4bf34 and 0xadbc06bd, and those not known */
      parts[0].size   = updates;
      parts[1].offset = updates_end;
      parts[1].memory = updates;
      parts[1].size   = gap - updates_end;
      parts[2].offset = gap_end;
      parts[2].memory = gap - (updates_end - updates);
      parts[2].size   = no_remote_iir - gap_end;
      return 3;
   }
}

static void ax_wii_process_pb_list(ax_wii_ucode_t *wii, u32 pb_address)
{
   ax_ucode_t *const ax    = &wii->ax;
   const s16 *const coeffs = ax->coeffs_loaded ? ax->coeffs : NULL;
   ax_pb_part_t parts[3];
   const u32 num_parts = ax_wii_pb_parts(ax->base.crc, parts);
   s32 *buffers[AX_WII_BUFFERS];
   const size_t size = parts[num_parts - 1].memory + parts[num_parts - 1].size;
   u32 voices;
   u32 i;

   for (i = 0; i < AX_WII_BUFFERS; i++)
      buffers[i] = i < AX_AUXC ? ax->samples[i] : wii->auxc_samples[i - AX_AUXC];

   for (voices = 0; pb_address && voices < AX_MAX_VOICES; voices++)
   {
      u8 *const memory  = mem_get_pointer_for_range(ax->base.memory, pb_address, size);
      const u8 *updates = NULL;
      u32 has_updates   = 0;
      ax_pb_wii_t pb;
      u32 ms;

      /* the list ends with one that is not in emulated memory */
      if (!memory)
         return;

      for (i = 0; wii->old_axwii && i < ARRAY_SIZE(pb.updates.num_updates); i++)
         has_updates |=
               common_read_be16(memory + offsetof(ax_pb_wii_t, updates.num_updates) + i * 2);
      /* a voice that is off and stays off is left where it is */
      if (!has_updates && common_read_be16(memory + offsetof(ax_pb_wii_t, running)) != 1)
      {
         pb_address = common_read_be32(memory + offsetof(ax_pb_wii_t, next_pb_hi));
         continue;
      }

      memset(&pb, 0, sizeof(pb));
      for (i = 0; i < num_parts; i++)
         ax_copy_words((u8*)&pb + parts[i].offset, memory + parts[i].memory, parts[i].size);

      if (has_updates)
      {
         updates = mem_get_pointer_for_range(ax->base.memory, HILO_TO_32(pb.updates.data),
               PB_UPDATES_MAX * sizeof(ax_pb_update_t));
         for (ms = 0; ms < 3; ms++)
         {
            if (updates)
               ax_apply_updates(&pb, updates, ms);
            ax_process_voice(ax, &pb, buffers, ms, AX_SAMPLES_PER_MS,
                  ax_wii_convert_mixer_control(HILO_TO_32(pb.mixer_control)), coeffs);
         }
      }
      else
         ax_process_voice(ax, &pb, buffers, 0, AX_WII_SAMPLES,
               ax_wii_convert_mixer_control(HILO_TO_32(pb.mixer_control)), coeffs);

      for (i = 0; i < num_parts; i++)
         ax_copy_words(memory + parts[i].memory, (const u8*)&pb + parts[i].offset, parts[i].size);
      pb_address = HILO_TO_32(pb.next_pb);
   }
}

/* ---- The commands */

/* Generate a volume ramp of a frame from vol1 to vol2: step i is vol1 + (vol2 - vol1) *
 * (i + 1) / AX_WII_SAMPLES rounded down, exactly, so that it ends on vol2. The whole part of the
 * step and its remainder are carried apart. */
static void ax_wii_volume_ramp(u16 *output, u16 *last_volume, u16 volume)
{
   const s32 n     = AX_WII_SAMPLES;
   const s32 delta = (s32)volume - (s32)*last_volume;
   s32 step        = delta / n;
   s32 step_rem    = delta - step * n;
   s32 curr        = *last_volume;
   s32 curr_rem    = 0;
   s32 i;

   if (step_rem < 0)
   {
      step--;
      step_rem += n;
   }
   for (i = 0; i < n; i++)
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
   *last_volume = volume;
}

static void ax_wii_setup_processing(ax_wii_ucode_t *wii, u32 address)
{
   const u8 *const init = mem_get_pointer_for_range(wii->ax.base.memory, address,
         (AX_WII_BUFFERS + AX_WM_BUFFERS) * 3 * sizeof(u16));
   u32 i;
   for (i = 0; i < AX_GC_BUFFERS; i++)
      ax_init_buffer(wii->ax.samples[i], init, i, AX_WII_SAMPLES);
   for (i = 0; i < 3; i++)
      ax_init_buffer(wii->auxc_samples[i], init, AX_AUXC + i, AX_WII_SAMPLES);
   for (i = 0; i < AX_WM_BUFFERS; i++)
      ax_init_buffer(wii->wm_samples[i], init, AX_WII_BUFFERS + i, AX_WM_SAMPLES);
}

static void ax_wii_add_to_lr(ax_ucode_t *ax, u32 address, bool negative)
{
   const u8 *const from = ax_lend_samples(ax, address, AX_WII_SAMPLES);
   u32 i;
   if (!from)
      return;
   for (i = AX_LEFT; i <= AX_RIGHT; i++)
   {
      if (negative)
         ax_sub_samples(ax->samples[AX_MAIN + i], from, AX_WII_SAMPLES);
      else
         ax_add_samples(ax->samples[AX_MAIN + i], from, AX_WII_SAMPLES);
   }
}

static void ax_wii_add_sub_to_lr(ax_ucode_t *ax, u32 address)
{
   const u8 *const from = ax_lend_samples(ax, address, 2 * AX_WII_SAMPLES);
   if (!from)
      return;
   ax_add_samples(ax->samples[AX_MAIN + AX_LEFT], from, AX_WII_SAMPLES);
   ax_sub_samples(ax->samples[AX_MAIN + AX_RIGHT], from + AX_WII_SAMPLES * 4, AX_WII_SAMPLES);
}

/* The buffers of an aux bus go to the CPU, and what it made of the last ones into the main ones */
static void ax_wii_mix_aux_samples(ax_wii_ucode_t *wii, u32 aux)
{
   ax_ucode_t *const ax    = &wii->ax;
   const u16 volume        = ax_next_word(ax);
   const u32 write_address = ax_next_address(ax);
   const u32 read_address  = ax_next_address(ax);
   const u32 bytes         = AX_WII_SAMPLES * sizeof(s32);
   u16 volume_ramp[AX_WII_SAMPLES];
   const u8 *from;
   u32 i;

   ax_wii_volume_ramp(volume_ramp, &wii->last_aux_volumes[aux], volume);
   for (i = 0; write_address && i < 3; i++)
      ax_upload_samples(ax, write_address + i * bytes,
            aux == 2 ? wii->auxc_samples[i] : ax->samples[AX_AUXA + aux * 3 + i],
            AX_WII_SAMPLES);

   from = ax_lend_samples(ax, read_address, 3 * AX_WII_SAMPLES);
   for (i = 0; from && i < 3; i++)
      ax_add_samples_with_ramp(
            ax->samples[AX_MAIN + i], from + i * bytes, volume_ramp, AX_WII_SAMPLES);
}

static void ax_wii_upload_aux_mix_lrsc(ax_wii_ucode_t *wii, u32 aux)
{
   ax_ucode_t *const ax    = &wii->ax;
   s32(*const buffers)[AX_GC_SAMPLES] = &ax->samples[AX_AUXA + aux * 3];
   const u16 volume        = ax_next_word(ax);
   const u32 aux_address   = ax_next_address(ax);
   const u32 auxc_address  = ax_next_address(ax);
   u16 volume_ramp[AX_WII_SAMPLES];
   u32 i;

   for (i = 0; i < 3; i++)
      ax_upload_samples(
            ax, aux_address + i * AX_WII_SAMPLES * sizeof(s32), buffers[i], AX_WII_SAMPLES);
   ax_upload_samples(
         ax, auxc_address, wii->auxc_samples[aux ? AX_SURROUND : AX_RIGHT], AX_WII_SAMPLES);

   ax_wii_volume_ramp(volume_ramp, &wii->last_aux_volumes[aux], volume);
   for (i = 0; i < 4; i++)
   {
      s32 *const to        = i < 3 ? ax->samples[AX_MAIN + i] : wii->auxc_samples[AX_LEFT];
      const u8 *const from = ax_lend_samples(ax, ax_next_address(ax), AX_WII_SAMPLES);
      u32 j;
      if (!from)
         continue;
      ax_add_samples_with_ramp(to, from, volume_ramp, AX_WII_SAMPLES);
      /* the microcode downloads each to the left buffer first, where the last one stays */
      for (j = 0; i == 3 && j < AX_WII_SAMPLES; j++)
         buffers[AX_LEFT][j] = (s32)common_read_be32(from + j * 4);
   }
}

static void ax_wii_output(ax_wii_ucode_t *wii, u16 volume, bool upload_auxc)
{
   ax_ucode_t *const ax       = &wii->ax;
   s32 *const left            = ax->samples[AX_MAIN + AX_LEFT];
   s32 *const right           = ax->samples[AX_MAIN + AX_RIGHT];
   const u32 surround_address = ax_next_address(ax);
   const u32 lr_address       = ax_next_address(ax);
   u16 volume_ramp[AX_WII_SAMPLES];
   u32 i;

   ax_wii_volume_ramp(volume_ramp, &wii->last_main_volume, volume);

   ax_upload_samples(ax, surround_address, ax->samples[AX_MAIN + AX_SURROUND], AX_WII_SAMPLES);
   if (upload_auxc)
      ax_upload_samples(ax, surround_address + AX_WII_SAMPLES * sizeof(s32),
            wii->auxc_samples[AX_LEFT], AX_WII_SAMPLES);

   /* Apply the global volume, and clamp to 16 bits. */
   for (i = 0; i < AX_WII_SAMPLES; i++)
   {
      left[i]  = dsp_saturate_s16(((s64)left[i] * volume_ramp[i]) >> 15);
      right[i] = dsp_saturate_s16(((s64)right[i] * volume_ramp[i]) >> 15);
   }
   ax_output_samples(ax, lr_address, left, right, AX_WII_SAMPLES);
   dsp_mail_push(ax->base.mail_handler, DSP_SYNC, true, 0);
}

static void ax_wii_output_wm(ax_wii_ucode_t *wii)
{
   u32 i, j;
   for (i = 0; i < 4; i++)
   {
      const s32 *const in = wii->wm_samples[i * 2];
      u8 *const out       = mem_get_pointer_for_range(
            wii->ax.base.memory, ax_next_address(&wii->ax), AX_WM_SAMPLES * sizeof(s16));
      for (j = 0; out && j < AX_WM_SAMPLES; j++)
         common_write_be16(out + j * 2, (u16)dsp_saturate_s16(in[j]));
   }
}

static void ax_wii_run_commands(ax_ucode_t *ax)
{
   ax_wii_ucode_t *const wii = (ax_wii_ucode_t*)ax;
   u32 pb_address            = 0;
   u16 threshold, frames;
   u16 volume;
   u32 address;

   while (ax->cmdlist_pos < AX_CMDLIST_WORDS)
   {
      u32 cmd = ax_next_word(ax);
      if (wii->old_axwii && cmd >= CMD_PB_ADDR_OLD)
         cmd = cmd == CMD_PB_ADDR_OLD ? CMD_PB_ADDR : cmd - 1;

      switch (cmd)
      {
      case CMD_SETUP:
         ax_wii_setup_processing(wii, ax_next_address(ax));
         break;

      case CMD_ADD_TO_LR:
      case CMD_SUB_TO_LR:
         ax_wii_add_to_lr(ax, ax_next_address(ax), cmd == CMD_SUB_TO_LR);
         break;

      case CMD_ADD_SUB_TO_LR:
         ax_wii_add_sub_to_lr(ax, ax_next_address(ax));
         break;

      case CMD_PB_ADDR:
         pb_address = ax_next_address(ax);
         break;

      case CMD_PROCESS:
         ax_wii_process_pb_list(wii, wii->old_axwii ? pb_address : ax_next_address(ax));
         break;

      case CMD_MIX_AUXA:
      case CMD_MIX_AUXB:
      case CMD_MIX_AUXC:
         ax_wii_mix_aux_samples(wii, cmd - CMD_MIX_AUXA);
         break;

      case CMD_UPL_AUXA_MIX_LRSC:
      case CMD_UPL_AUXB_MIX_LRSC:
         ax_wii_upload_aux_mix_lrsc(wii, cmd - CMD_UPL_AUXA_MIX_LRSC);
         break;

      case CMD_COMPRESSOR:
         threshold = ax_next_word(ax);
         frames    = ax_next_word(ax);
         address   = ax_next_address(ax);
         ax_run_compressor(ax, threshold, frames, address, AX_WII_SAMPLES);
         break;

      case CMD_OUTPUT:
      case CMD_OUTPUT_DPL2:
         volume = 0x8000;
         if (!wii->old_axwii && ax->base.crc != 0xd9c4bf34)
            volume = ax_next_word(ax);
         ax_wii_output(wii, volume, cmd == CMD_OUTPUT_DPL2);
         break;

      case CMD_WM_OUTPUT:
         ax_wii_output_wm(wii);
         break;

      case CMD_END:
         return;

      default:
         /* not known: the next word may be */
         break;
      }
   }
}

/* ---- */

static void ax_wii_construct(dsp_ucode_t *ucode)
{
   ax_wii_ucode_t *const wii = (ax_wii_ucode_t*)ucode;
   u32 i;

   wii->ax.run_commands  = ax_wii_run_commands;
   wii->old_axwii        = ucode->crc == 0xfa450138 || ucode->crc == 0x7699af32;
   wii->new_filter       = ucode->crc == 0x347112ba || ucode->crc == 0x4cc52064;
   wii->last_main_volume = 0x8000;
   for (i = 0; i < 3; i++)
      wii->last_aux_volumes[i] = 0x8000;
   dsp_accel_init(&wii->ax.accelerator, ucode->mail_handler->dsp, DSP_ACCEL_AXWII, NULL);
}

static void ax_wii_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   ax_wii_ucode_t *const wii = (ax_wii_ucode_t*)ucode;
   u32 i;

   ax_do_state(ucode, p);
   POINTER_WRAP_DO(p, wii->auxc_samples);
   /* the main ones, then the aux ones */
   for (i = 0; i < AX_WM_BUFFERS; i++)
      POINTER_WRAP_DO(p, wii->wm_samples[(i & 3) * 2 + i / 4]);
   POINTER_WRAP_DO(p, wii->last_main_volume);
   POINTER_WRAP_DO(p, wii->last_aux_volumes);
}

const dsp_ucode_ops_t dsp_ucode_axwii = {sizeof(ax_wii_ucode_t), ax_wii_construct, ax_initialize,
      ax_handle_mail, ax_update, ax_wii_do_state};
