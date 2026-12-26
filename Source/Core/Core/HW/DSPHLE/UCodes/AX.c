/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPHLE/UCodes/AX.h"

#include <string.h>

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"

#define AX_GC
#include "Core/HW/DSPHLE/UCodes/AXVoice.h"

/* CPU sends 0xBABE0000 | cmdlist_size to the DSP */
#define MAIL_CMDLIST      0xBABE0000
#define MAIL_CMDLIST_MASK 0xFFFF0000

/* The first version, whose PBs have no low pass filter, and whose mixer_control differs */
#define AX_CRC_FIRST 0x4e8a8b21

/* A frame's command list goes on to at most this many others. Real games have few: one that has
 * more goes round in a circle. */
#define AX_MAX_CMDLISTS 256

enum
{
   AX_WAITING_FOR_CMDLIST_SIZE = 0,
   AX_WAITING_FOR_CMDLIST_ADDRESS,
   AX_WAITING_FOR_NEXT_TASK
};

enum
{
   CMD_SETUP = 0x00,
   CMD_DL_AND_VOL_MIX = 0x01,
   CMD_PB_ADDR = 0x02,
   CMD_PROCESS = 0x03,
   CMD_MIX_AUXA = 0x04,
   CMD_MIX_AUXB = 0x05,
   CMD_UPLOAD_LRS = 0x06,
   CMD_SET_LR = 0x07,
   CMD_UNK_08 = 0x08,
   CMD_MIX_AUXB_NOWRITE = 0x09,
   CMD_UNK_0A = 0x0A,
   CMD_UNK_0B = 0x0B,
   CMD_UNK_0C = 0x0C,
   CMD_MORE = 0x0D,
   CMD_OUTPUT = 0x0E,
   CMD_END = 0x0F,
   CMD_MIX_AUXB_LR = 0x10,
   CMD_SET_OPPOSITE_LR = 0x11,
   CMD_COMPRESSOR = 0x12,
   CMD_SEND_AUX_AND_MIX = 0x13
};

/* ---- The command list */

u16 ax_next_word(ax_ucode_t *ax)
{
   return ax->cmdlist_pos < AX_CMDLIST_WORDS ? ax->cmdlist[ax->cmdlist_pos++] : 0;
}

u32 ax_next_address(ax_ucode_t *ax)
{
   const u32 high = ax_next_word(ax);
   return (high << 16) | ax_next_word(ax);
}

bool ax_copy_cmdlist(ax_ucode_t *ax, u32 address, u32 size)
{
   const u8 *list;
   if (size >= AX_CMDLIST_WORDS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "Command list at %08x is too large: size=%u", (unsigned)address, (unsigned)size);
      return false;
   }
   if (++ax->cmdlist_count > AX_MAX_CMDLISTS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "The command list at %08x is one of too many", (unsigned)address);
      return false;
   }

   list = mem_get_pointer_for_range(ax->base.memory, address, size * sizeof(u16));
   if (!list)
      return false;
   ax_copy_words(ax->cmdlist, list, size * sizeof(u16));
   ax->cmdlist_pos = 0;
   return true;
}

/* ---- Samples in emulated memory */

const u8 *ax_lend_samples(ax_ucode_t *ax, u32 address, u32 count)
{
   return mem_get_pointer_for_range(ax->base.memory, address, count * sizeof(s32));
}

void ax_upload_samples(ax_ucode_t *ax, u32 address, const s32 *samples, u32 count)
{
   mem_copy_to_emu_swapped32(ax->base.memory, address, samples, count * sizeof(s32));
}

void ax_add_samples(s32 *to, const u8 *from, u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
      to[i] = (s32)((u32)to[i] + common_read_be32(from + i * 4));
}

void ax_sub_samples(s32 *to, const u8 *from, u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
      to[i] = (s32)((u32)to[i] - common_read_be32(from + i * 4));
}

void ax_add_samples_with_ramp(s32 *to, const u8 *from, const u16 *volumes, u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      const s64 sample = (s64)(s32)common_read_be32(from + i * 4) * volumes[i];
      to[i]            = (s32)((u32)to[i] + (u32)(sample >> 15));
   }
}

void ax_output_samples(ax_ucode_t *ax, u32 address, const s32 *left, const s32 *right, u32 count)
{
   u8 *const out =
         mem_get_pointer_for_range(ax->base.memory, address, count * 2 * sizeof(s16));
   u32 i;
   if (!out)
      return;
   for (i = 0; i < count; i++)
   {
      common_write_be16(out + i * 4, (u16)dsp_saturate_s16(right[i]));
      common_write_be16(out + i * 4 + 2, (u16)dsp_saturate_s16(left[i]));
   }
}

void ax_init_buffer(s32 *buffer, const u8 *init, u32 index, u32 count)
{
   u32 value = 0;
   u32 delta = 0;
   u32 i;
   if (init)
   {
      value = common_read_be32(init + index * 6);
      delta = (u32)(s16)common_read_be16(init + index * 6 + 4);
   }
   /* a buffer that starts with silence stays so */
   if (!value)
      delta = 0;
   for (i = 0; i < count; i++)
      buffer[i] = (s32)(value + i * delta);
}

/* ---- The polyphase coefficients */

static bool ax_load_coeffs(ax_ucode_t *ax, bool require_same_checksum, u32 desired_checksum)
{
   u32 i;
   ax->coeffs_loaded = false;

   for (i = 0; i < 2; i++)
   {
      char path[PATH_MAX_LENGTH];
      u32 checksum;
      u32 j;

      strlcpy(path, i ? common_file_sys_directory() : common_file_user_path(D_GCUSER_IDX),
            sizeof(path));
      strlcat(path, i ? "/GC/dsp_coef.bin" : "dsp_coef.bin", sizeof(path));
      if (common_file_size(path) != sizeof(ax->coeffs))
         continue;
      /* read in place: the table is used only once marked loaded */
      if (!rfile_read_first(path, ax->coeffs, sizeof(ax->coeffs)))
         continue;

      checksum = common_hash_adler32((const u8*)ax->coeffs, sizeof(ax->coeffs));
      if (require_same_checksum && checksum != desired_checksum)
         continue;

      for (j = 0; j < AX_COEFFS; j++)
         ax->coeffs[j] = (s16)common_swap16((u16)ax->coeffs[j]);
      common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "Using polyphase resampling coeffs from %s", path);
      ax->coeffs_loaded   = true;
      ax->coeffs_checksum = checksum;
      return true;
   }
   return false;
}

/* ---- The voices */

static u32 ax_convert_mixer_control(u32 crc, u32 control)
{
   u32 mix = 0;

   /* TODO: find other UCode versions with different mixer_control values */
   if (crc == AX_CRC_FIRST)
   {
      mix |= AX_MIX(AX_MAIN + AX_LEFT) | AX_MIX(AX_MAIN + AX_RIGHT);
      if (control & 0x0010)
      {
         /* DPL2 mixing */
         if ((control & 0x0006) == 0)
            mix |= AX_MIX(AX_AUXB + AX_LEFT) | AX_MIX(AX_AUXB + AX_RIGHT);
         if ((control & 0x0007) == 1)
            mix |= AX_MIX(AX_AUXA + AX_LEFT) | AX_MIX(AX_AUXA + AX_RIGHT) |
                  AX_MIX(AX_AUXA + AX_SURROUND);
      }
      else
      {
         /* non-DPL2 mixing */
         if (control & 0x0001)
            mix |= AX_MIX(AX_AUXA + AX_LEFT) | AX_MIX(AX_AUXA + AX_RIGHT);
         if (control & 0x0002)
            mix |= AX_MIX(AX_AUXB + AX_LEFT) | AX_MIX(AX_AUXB + AX_RIGHT);
         if (control & 0x0004)
         {
            mix |= AX_MIX(AX_MAIN + AX_SURROUND);
            if (control & 0x0001)
               mix |= AX_MIX(AX_AUXA + AX_SURROUND);
            if (control & 0x0002)
               mix |= AX_MIX(AX_AUXB + AX_SURROUND);
         }
      }
      if (control & 0x0008)
         mix |= 0xAAAAAA; /* every ramp */
      return mix;
   }

   /* newer GameCube ucodes */
   if (control & 0x0001)
      mix |= AX_MIX(AX_MAIN + AX_LEFT);
   if (control & 0x0002)
      mix |= AX_MIX(AX_MAIN + AX_RIGHT);
   if (control & 0x0004)
      mix |= AX_MIX(AX_MAIN + AX_SURROUND);
   if (control & 0x0008)
      mix |= AX_MIX_RAMP(AX_MAIN + AX_LEFT) | AX_MIX_RAMP(AX_MAIN + AX_RIGHT) |
            AX_MIX_RAMP(AX_MAIN + AX_SURROUND);

   if (control & 0x0010)
      mix |= AX_MIX(AX_AUXA + AX_LEFT);
   if (control & 0x0020)
      mix |= AX_MIX(AX_AUXA + AX_RIGHT);
   if (control & 0x0040)
      mix |= AX_MIX_RAMP(AX_AUXA + AX_LEFT) | AX_MIX_RAMP(AX_AUXA + AX_RIGHT);
   if (control & 0x0080)
      mix |= AX_MIX(AX_AUXA + AX_SURROUND);
   if (control & 0x0100)
      mix |= AX_MIX_RAMP(AX_AUXA + AX_SURROUND);

   if (control & 0x0200)
      mix |= AX_MIX(AX_AUXB + AX_LEFT);
   if (control & 0x0400)
      mix |= AX_MIX(AX_AUXB + AX_RIGHT);
   if (control & 0x0800)
      mix |= AX_MIX_RAMP(AX_AUXB + AX_LEFT) | AX_MIX_RAMP(AX_AUXB + AX_RIGHT);
   if (control & 0x1000)
      mix |= AX_MIX(AX_AUXB + AX_SURROUND);
   if (control & 0x2000)
      mix |= AX_MIX_RAMP(AX_AUXB + AX_SURROUND);

   /* TODO: 0x4000 is used for Dolby Pro 2 sound mixing
    * It selects the input surround channel for all AUXB mixing channels.
    * This will only matter once we have ITD support. */
   return mix;
}

static void ax_process_pb_list(ax_ucode_t *ax, u32 pb_address)
{
   /* the first version has no low pass filter in its PBs */
   const size_t lpf      = offsetof(ax_pb_t, lpf);
   const size_t lpf_size = ax->base.crc == AX_CRC_FIRST ? sizeof(ax_pb_low_pass_filter_t) : 0;
   const size_t size     = sizeof(ax_pb_t) - lpf_size;
   const s16 *const coeffs = ax->coeffs_loaded ? ax->coeffs : NULL;
   s32 *buffers[AX_GC_BUFFERS];
   u32 voices;
   u32 i;

   for (i = 0; i < AX_GC_BUFFERS; i++)
      buffers[i] = ax->samples[i];

   for (voices = 0; pb_address && voices < AX_MAX_VOICES; voices++)
   {
      u8 *const memory   = mem_get_pointer_for_range(ax->base.memory, pb_address, size);
      const u8 *updates  = NULL;
      u32 has_updates    = 0;
      ax_pb_t pb;
      u32 ms;

      /* the list ends with one that is not in emulated memory */
      if (!memory)
         return;

      for (i = 0; i < ARRAY_SIZE(pb.updates.num_updates); i++)
         has_updates |= common_read_be16(memory + offsetof(ax_pb_t, updates.num_updates) + i * 2);
      /* a voice that is off and stays off is left where it is */
      if (!has_updates && common_read_be16(memory + offsetof(ax_pb_t, running)) != 1)
      {
         pb_address = common_read_be32(memory + offsetof(ax_pb_t, next_pb_hi));
         continue;
      }

      ax_copy_words(&pb, memory, lpf);
      memset(&pb.lpf, 0, lpf_size);
      ax_copy_words((u8*)&pb + lpf + lpf_size, memory + lpf, size - lpf);

      if (has_updates)
         updates = mem_get_pointer_for_range(ax->base.memory, HILO_TO_32(pb.updates.data),
               PB_UPDATES_MAX * sizeof(ax_pb_update_t));
      for (ms = 0; ms < 5; ms++)
      {
         if (updates)
            ax_apply_updates(&pb, updates, ms);
         ax_process_voice(ax, &pb, buffers, ms, AX_SAMPLES_PER_MS,
               ax_convert_mixer_control(ax->base.crc, pb.mixer_control), coeffs);
      }

      ax_copy_words(memory, &pb, lpf);
      ax_copy_words(memory + lpf, (const u8*)&pb + lpf + lpf_size, size - lpf);
      pb_address = HILO_TO_32(pb.next_pb);
   }
}

/* ---- The commands */

static void ax_setup_processing(ax_ucode_t *ax, u32 address)
{
   const u8 *const init =
         mem_get_pointer_for_range(ax->base.memory, address, AX_GC_BUFFERS * 3 * sizeof(u16));
   u32 i;
   for (i = 0; i < AX_GC_BUFFERS; i++)
      ax_init_buffer(ax->samples[i], init, i, AX_GC_SAMPLES);
}

/* A left, a right and a surround buffer, added to those of each bus with its volume */
static void ax_download_and_mix(ax_ucode_t *ax, u32 address, const u16 *volumes)
{
   const u8 *const from = ax_lend_samples(ax, address, 3 * AX_GC_SAMPLES);
   u32 bus, i, j;
   if (!from)
      return;
   for (bus = 0; bus < 3; bus++)
   {
      s32 *const to = ax->samples[bus * 3];
      for (i = 0; i < 3; i++)
      {
         s32 *const buffer = to + i * AX_GC_SAMPLES;
         const u8 *samples = from + i * AX_GC_SAMPLES * 4;
         for (j = 0; j < AX_GC_SAMPLES; j++)
         {
            const s64 sample = (s64)(s32)common_read_be32(samples + j * 4) * volumes[bus];
            buffer[j]        = (s32)((u32)buffer[j] + (u32)(sample >> 15));
         }
      }
   }
}

/* The buffers of a bus go to the CPU, and what it made of the last ones into the main ones */
static void ax_mix_aux_samples(ax_ucode_t *ax, u32 bus, u32 write_address, u32 read_address)
{
   const u8 *from;
   /* a bus has its three buffers behind one another, as emulated memory has them */
   if (write_address)
      ax_upload_samples(ax, write_address, ax->samples[bus], 3 * AX_GC_SAMPLES);
   from = ax_lend_samples(ax, read_address, 3 * AX_GC_SAMPLES);
   if (from)
      ax_add_samples(ax->samples[AX_MAIN], from, 3 * AX_GC_SAMPLES);
}

/* The main left and right buffers from memory, the left one's sign turned with @opposite */
static void ax_set_main_lr(ax_ucode_t *ax, u32 address, bool opposite)
{
   const u8 *const from = ax_lend_samples(ax, address, AX_GC_SAMPLES);
   u32 i;
   if (!from)
      return;
   for (i = 0; i < AX_GC_SAMPLES; i++)
   {
      const u32 sample                          = common_read_be32(from + i * 4);
      ax->samples[AX_MAIN + AX_LEFT][i]     = (s32)(opposite ? 0 - sample : sample);
      ax->samples[AX_MAIN + AX_RIGHT][i]    = (s32)sample;
      ax->samples[AX_MAIN + AX_SURROUND][i] = 0;
   }
}

void ax_run_compressor(
      ax_ucode_t *ax, u16 threshold, u16 release_frames, u32 table_address, u32 samples)
{
   s32 *const left           = ax->samples[AX_MAIN + AX_LEFT];
   s32 *const right          = ax->samples[AX_MAIN + AX_RIGHT];
   const u32 frame_byte_size = samples * sizeof(s16);
   /* the release ramps are located after the attack ramps */
   const u32 attack_entry_count = 11;
   u32 table_offset             = 0;
   bool triggered               = false;
   const u8 *ramp;
   u32 i;

   /* check for L/R samples reaching the threshold: the microcode compares the magnitude with it
    * (abs, cmp) and triggers on the carry, which is set from the threshold up */
   for (i = 0; i < samples && !triggered; i++)
   {
      const s64 l = left[i];
      const s64 r = right[i];
      triggered   = (l < 0 ? -l : l) >= threshold || (r < 0 ? -r : r) >= threshold;
   }

   if (triggered)
   {
      /* one attack frame based on previous frame */
      table_offset = ax->compressor_pos * frame_byte_size;
      /* next frame will start release */
      ax->compressor_pos = release_frames;
   }
   else if (ax->compressor_pos)
   {
      /* release */
      ax->compressor_pos--;
      table_offset = (attack_entry_count + ax->compressor_pos) * frame_byte_size;
   }
   else
      return;

   /* apply the selected ramp */
   ramp = mem_get_pointer_for_range(ax->base.memory, table_address + table_offset, frame_byte_size);
   if (!ramp)
      return;
   for (i = 0; i < samples; i++)
   {
      const u16 coef = common_read_be16(ramp + i * 2);
      left[i]        = (s32)(((s64)left[i] * coef) >> 15);
      right[i]       = (s32)(((s64)right[i] * coef) >> 15);
   }
}

static void ax_mix_auxb_lr(ax_ucode_t *ax, u32 upload_address, u32 download_address)
{
   s32 *const auxb = ax->samples[AX_AUXB + AX_LEFT];
   const u8 *from;
   u32 i;

   /* the left one, then the right one, as they are there */
   ax_upload_samples(ax, upload_address, auxb, 2 * AX_GC_SAMPLES);

   /* Mix AUXB L/R to MAIN L/R, and replace AUXB L/R: the right one goes in inverted (the
    * microcode negates it before the add), as for the surround a Dolby Pro Logic II decoder
    * takes from the difference of the two */
   from = ax_lend_samples(ax, download_address, 2 * AX_GC_SAMPLES);
   if (!from)
      return;
   for (i = 0; i < 2 * AX_GC_SAMPLES; i++)
      auxb[i] = (s32)common_read_be32(from + i * 4);
   ax_add_samples(ax->samples[AX_MAIN + AX_LEFT], from, AX_GC_SAMPLES);
   ax_sub_samples(ax->samples[AX_MAIN + AX_RIGHT], from + AX_GC_SAMPLES * 4, AX_GC_SAMPLES);
}

/* Send the contents of AUXA LRS and AUXB S to RAM, and
 * mix data to MAIN LR and AUXB LR. */
static void ax_send_aux_and_mix(ax_ucode_t *ax)
{
   static const u8 targets[4] = {
         AX_MAIN + AX_LEFT, AX_MAIN + AX_RIGHT, AX_AUXB + AX_LEFT, AX_AUXB + AX_RIGHT};
   const u32 auxa_address = ax_next_address(ax);
   const u32 auxb_address = ax_next_address(ax);
   u32 i;

   ax_upload_samples(ax, auxa_address, ax->samples[AX_AUXA], 3 * AX_GC_SAMPLES);
   ax_upload_samples(ax, auxb_address, ax->samples[AX_AUXB + AX_SURROUND], AX_GC_SAMPLES);
   for (i = 0; i < 4; i++)
   {
      const u8 *const from = ax_lend_samples(ax, ax_next_address(ax), AX_GC_SAMPLES);
      if (from)
         ax_add_samples(ax->samples[targets[i]], from, AX_GC_SAMPLES);
   }
}

static void ax_run_commands(ax_ucode_t *ax)
{
   u32 pb_address = 0;
   u32 address, address2;
   u16 volumes[3];
   u16 threshold, frames;
   u32 i;

   while (ax->cmdlist_pos < AX_CMDLIST_WORDS)
   {
      const u16 cmd = ax_next_word(ax);
      switch (cmd)
      {
      case CMD_SETUP:
         ax_setup_processing(ax, ax_next_address(ax));
         break;

      case CMD_DL_AND_VOL_MIX:
         address = ax_next_address(ax);
         for (i = 0; i < 3; i++)
            volumes[i] = ax_next_word(ax);
         ax_download_and_mix(ax, address, volumes);
         break;

      case CMD_PB_ADDR:
         pb_address = ax_next_address(ax);
         break;

      case CMD_PROCESS:
         ax_process_pb_list(ax, pb_address);
         break;

      case CMD_MIX_AUXA:
      case CMD_MIX_AUXB:
         address  = ax_next_address(ax);
         address2 = ax_next_address(ax);
         ax_mix_aux_samples(ax, cmd == CMD_MIX_AUXA ? AX_AUXA : AX_AUXB, address, address2);
         break;

      case CMD_UPLOAD_LRS:
         ax_upload_samples(ax, ax_next_address(ax), ax->samples[AX_MAIN], 3 * AX_GC_SAMPLES);
         break;

      case CMD_SET_LR:
         ax_set_main_lr(ax, ax_next_address(ax), false);
         break;

      case CMD_UNK_08: /* TODO: check */
         ax->cmdlist_pos += 10;
         break;

      case CMD_MIX_AUXB_NOWRITE:
         ax_mix_aux_samples(ax, AX_AUXB, 0, ax_next_address(ax));
         break;

      case CMD_UNK_0A:
      case CMD_UNK_0B:
      case CMD_UNK_0C:
         /* nop in all 6 known ucodes we handle here */
         break;

      case CMD_MORE:
         address = ax_next_address(ax);
         if (!ax_copy_cmdlist(ax, address, ax_next_word(ax)))
            return;
         break;

      case CMD_OUTPUT:
         address  = ax_next_address(ax);
         address2 = ax_next_address(ax);
         ax_upload_samples(ax, address, ax->samples[AX_MAIN + AX_SURROUND], AX_GC_SAMPLES);
         ax_output_samples(ax, address2, ax->samples[AX_MAIN + AX_LEFT],
               ax->samples[AX_MAIN + AX_RIGHT], AX_GC_SAMPLES);
         break;

      case CMD_END:
         return;

      case CMD_MIX_AUXB_LR:
         address  = ax_next_address(ax);
         address2 = ax_next_address(ax);
         ax_mix_auxb_lr(ax, address, address2);
         break;

      case CMD_SET_OPPOSITE_LR:
         ax_set_main_lr(ax, ax_next_address(ax), true);
         break;

      case CMD_COMPRESSOR:
         /* 0x4e8a8b21 doesn't have this command, but it doesn't range-check
          * the value properly and ends up jumping into a mixer function */
         threshold = ax_next_word(ax);
         frames    = ax_next_word(ax);
         address   = ax_next_address(ax);
         if (ax->base.crc != AX_CRC_FIRST)
            ax_run_compressor(ax, threshold, frames, address, AX_GC_SAMPLES);
         break;

      case CMD_SEND_AUX_AND_MIX:
         ax_send_aux_and_mix(ax);
         break;

      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "Unknown command in AX command list: %04x", (unsigned)cmd);
         return;
      }
   }
}

/* ---- The mails */

static void ax_signal_work_end(ax_ucode_t *ax)
{
   /* Signal end of processing
    * TODO: figure out how many cycles this is actually supposed to take
    *
    * One game hangs upon initial boot if this interrupt happens too quickly after submitting a
    * command list. When played in DSP-LLE, the interrupt lags by about 160,000 cycles, though any
    * value greater than or equal to 814 will work here. In other games, the lag can be as small
    * as 50,000 cycles and as large as 718,092 cycles.
    *
    * On the PowerPC side, hthh_ discovered that that game tracks a "AXCommandListCycles"
    * variable which matches the aforementioned 160,000 cycles. It's initialized to ~2500 cycles
    * for a minimal, empty command list, so that should be a safe number for pretty much anything
    * a game does.
    *
    * For more information, see https://bugs.dolphin-emu.org/issues/10265. */
   const int empty_command_list_cycles = 2500;
   dsp_mail_push(ax->base.mail_handler, DSP_YIELD, true, empty_command_list_cycles);
}

void ax_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   ax_ucode_t *const ax = (ax_ucode_t*)ucode;

   if (ucode->upload_in_progress)
   {
      dsp_ucode_prepare_boot(ucode, mail);
      return;
   }

   switch (ax->mail_state)
   {
   case AX_WAITING_FOR_CMDLIST_SIZE:
      if ((mail & MAIL_CMDLIST_MASK) == MAIL_CMDLIST)
      {
         /* A command list address is going to be sent next. */
         ax->cmdlist_size = mail & ~MAIL_CMDLIST_MASK;
         ax->mail_state   = AX_WAITING_FOR_CMDLIST_ADDRESS;
      }
      else
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "Unknown mail sent to AX; expected command list: %08x", (unsigned)mail);
      break;

   case AX_WAITING_FOR_CMDLIST_ADDRESS:
      ax->cmdlist_count = 0;
      if (ax_copy_cmdlist(ax, mail, ax->cmdlist_size))
         ax->run_commands(ax);
      ax->cmdlist_size = 0;
      ax_signal_work_end(ax);
      ax->mail_state = AX_WAITING_FOR_NEXT_TASK;
      break;

   case AX_WAITING_FOR_NEXT_TASK:
      if ((mail & TASK_MAIL_MASK) != TASK_MAIL_TO_DSP)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "Rendering task without prefix CDD1: %08x", (unsigned)mail);
         mail = TASK_MAIL_TO_DSP | (mail & ~TASK_MAIL_MASK);
         /* The actual uCode does not check for the CDD1 prefix. */
      }

      switch (mail)
      {
      case MAIL_RESUME:
         /* Acknowledge the resume request */
         dsp_mail_push(ucode->mail_handler, DSP_RESUME, true, 0);
         ax->mail_state = AX_WAITING_FOR_CMDLIST_SIZE;
         break;

      case MAIL_NEW_UCODE:
         /* Relevant when this uCode is resumed after switching. The resume mail is sent by
          * ax_update then. */
         ucode->upload_in_progress = true;
         ax->mail_state            = AX_WAITING_FOR_CMDLIST_SIZE;
         break;

      case MAIL_RESET:
         dsp_hle_set_ucode(ucode->hle, UCODE_ROM);
         break;

      case MAIL_CONTINUE:
         /* We don't have to do anything here - the CPU does not wait for a ACK
          * and sends a cmdlist mail just after. */
         ax->mail_state = AX_WAITING_FOR_CMDLIST_SIZE;
         break;

      default:
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "Unknown task mail: %08x", (unsigned)mail);
         break;
      }
      break;
   }
}

/* ---- */

static void ax_construct(dsp_ucode_t *ucode)
{
   ax_ucode_t *const ax = (ax_ucode_t*)ucode;
   ax->run_commands     = ax_run_commands;
   dsp_accel_init(&ax->accelerator, ucode->mail_handler->dsp, DSP_ACCEL_AXGC, NULL);
}

void ax_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, DSP_INIT, true, 0);
   ax_load_coeffs((ax_ucode_t*)ucode, false, 0);
}

void ax_update(dsp_ucode_t *ucode)
{
   /* Used for UCode switching. */
   if (dsp_ucode_needs_resume_mail(ucode))
      dsp_mail_push(ucode->mail_handler, DSP_RESUME, true, 0);
}

void ax_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   ax_ucode_t *const ax   = (ax_ucode_t*)ucode;
   const bool old_loaded  = ax->coeffs_loaded;
   const u32 old_checksum = ax->coeffs_checksum;

   dsp_ucode_do_state_shared(ucode, p);

   POINTER_WRAP_DO(p, ax->cmdlist);
   POINTER_WRAP_DO(p, ax->cmdlist_size);
   POINTER_WRAP_DO(p, ax->mail_state);
   POINTER_WRAP_DO(p, ax->samples);

   /* the checksum is stored as a flag, then the checksum only when set */
   pointer_wrap_do_bool(p, &ax->coeffs_loaded);
   if (ax->coeffs_loaded)
      POINTER_WRAP_DO(p, ax->coeffs_checksum);

   if (pointer_wrap_is_read(p) && ax->coeffs_loaded &&
         (!old_loaded || old_checksum != ax->coeffs_checksum) &&
         !ax_load_coeffs(ax, true, ax->coeffs_checksum))
   {
      core_display_message("Could not find the DSP polyphase resampling coefficients used by the "
                           "savestate. Aborting load state.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }

   POINTER_WRAP_DO(p, ax->compressor_pos);
   dsp_accel_do_state(&ax->accelerator, p);
}

const dsp_ucode_ops_t dsp_ucode_ax = {
      sizeof(ax_ucode_t), ax_construct, ax_initialize, ax_handle_mail, ax_update, ax_do_state};
