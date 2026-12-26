/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/HW/Memmap.h"

#define REQUEST_MAIL 0xabba0000

enum
{
   GBA_WAITING_FOR_REQUEST = 0,
   GBA_WAITING_FOR_ADDRESS,
   GBA_WAITING_FOR_NEXT_TASK
};

typedef struct gba_ucode
{
   dsp_ucode_t base;
   u32 mail_state;
} gba_ucode_t;

void dsp_ucode_process_gba_crypto(struct memory_manager *memory, u32 address)
{
   /* Nonce challenge (first read from GBA, hence already little-endian) */
   const u32 challenge = mem_read_u32_swap(memory, address);
   /* Palette of pulsing logo on GBA during transmission [0,6] */
   const u32 logo_palette = mem_read_u32(memory, address + 4);
   /* Speed and direction of palette interpolation [-4,4] */
   const s16 logo_speed = (s8)mem_read_u32(memory, address + 8);
   /* Length of JoyBoot program to upload */
   const u32 length = mem_read_u32(memory, address + 12);
   /* Address to return results to game */
   const u32 dest_addr = mem_read_u32(memory, address + 16);
   /* Unwrap key from challenge using 'sedo' magic number (to encrypt JoyBoot program) */
   const u32 key = challenge ^ 0x6f646573;
   u16 palette_speed_coded;
   s32 length_no_header;
   u16 packet_pair_count;
   u32 t1, t2, t3;

   mem_write_u32(memory, key, dest_addr);

   /* Pack palette parameters */
   if (logo_speed < 0)
      palette_speed_coded = (u16)(((-logo_speed + 2) * 2) | (logo_palette << 4));
   else if (logo_speed == 0)
      palette_speed_coded = (u16)((logo_palette * 2) | 0x70);
   else
      palette_speed_coded = (u16)(((logo_speed - 1) * 2) | (logo_palette << 4));

   /* JoyBoot ROMs start with a padded header; this is the length beyond that header */
   length_no_header = (s32)(common_align_up_u32(length, 8) - 0x200);

   /* The JoyBus protocol transmits in 4-byte packets while flipping a state flag;
    * so the GBA BIOS counts the program length in 8-byte packet-pairs */
   packet_pair_count = (u16)(length_no_header < 0 ? 0 : length_no_header / 8);
   palette_speed_coded |= (packet_pair_count & 0x4000) >> 14;

   /* Pack together encoded transmission parameters */
   t1 = ((((u32)packet_pair_count << 16) | 0x3f80) & 0x3f80ffff) * 2;
   t1 += (u32)((s16)(s8)(t1 >> 8) & packet_pair_count) << 16;
   t2 = ((u32)(palette_speed_coded & 0xff) << 16) + (t1 & 0xff0000) + ((t1 >> 8) & 0xffff00);
   t3 = (u32)palette_speed_coded << 16 | ((t2 << 8) & 0xff000000) | (t1 >> 16) | 0x80808080;

   /* Wrap with 'Kawa' or 'sedo' (Kawasedo is the author of the BIOS cipher) */
   t3 ^= (t3 & 0x200) != 0 ? 0x6f646573 : 0x6177614b;
   mem_write_u32(memory, t3, dest_addr + 4);
}

static void gba_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, DSP_INIT, false, 0);
}

static void gba_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   gba_ucode_t *const gba = (gba_ucode_t*)ucode;

   if (ucode->upload_in_progress)
   {
      /* The GBA ucode ignores the first 3 mails (mram_dest_addr, mram_size, mram_dram_addr)
       * but we currently don't handle that (they're read when they shouldn't be, but DSP HLE
       * doesn't implement them so it's fine). */
      dsp_ucode_prepare_boot(ucode, mail);
      return;
   }

   switch (gba->mail_state)
   {
   case GBA_WAITING_FOR_REQUEST:
      if (mail == REQUEST_MAIL)
         gba->mail_state = GBA_WAITING_FOR_ADDRESS;
      else
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "GBAUCode - Expected request mail but got %08x", (unsigned)mail);
      break;
   case GBA_WAITING_FOR_ADDRESS:
      dsp_ucode_process_gba_crypto(ucode->memory, mail & 0x0fffffff);
      dsp_mail_push(ucode->mail_handler, DSP_DONE, false, 0);
      gba->mail_state = GBA_WAITING_FOR_NEXT_TASK;
      break;
   case GBA_WAITING_FOR_NEXT_TASK:
      /* The GBA uCode checks that the high word is cdd1, so we compare the full mail with
       * MAIL_NEW_UCODE/MAIL_RESET without doing masking */
      if (mail == MAIL_NEW_UCODE)
         ucode->upload_in_progress = true;
      else if (mail == MAIL_RESET)
         dsp_hle_set_ucode(ucode->hle, UCODE_ROM);
      else
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "GBAUCode - unknown 0xcdd1 command: %08x", (unsigned)mail);
      break;
   }
}

static void gba_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   dsp_ucode_do_state_shared(ucode, p);
   POINTER_WRAP_DO(p, ((gba_ucode_t*)ucode)->mail_state);
}

const dsp_ucode_ops_t dsp_ucode_gba = {sizeof(gba_ucode_t), NULL, gba_initialize, gba_handle_mail,
      dsp_ucode_update_interrupt, gba_do_state};
