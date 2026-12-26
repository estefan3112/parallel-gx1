/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* High-level emulation for the libaesnd ucode, used by homebrew
 * libaesnd is part of devkitPro's libogc, released under the Zlib license */

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/HW/Memmap.h"

#define MAIL_PREFIX              0xface0000
#define MAIL_PROCESS_FIRST_VOICE (MAIL_PREFIX | 0x0010)
#define MAIL_PROCESS_NEXT_VOICE  (MAIL_PREFIX | 0x0020)
#define MAIL_GET_PB_ADDRESS      (MAIL_PREFIX | 0x0080)
#define MAIL_SEND_SAMPLES        (MAIL_PREFIX | 0x0100)
#define MAIL_TERMINATE           (MAIL_PREFIX | 0xdead)

/* The formats: these bits, of which the last is only in the 2020 release and after */
#define VOICE_STEREO   0x00000001
#define VOICE_16_BIT   0x00000002
#define VOICE_UNSIGNED 0x00000004

#define VOICE_FORMAT_MASK_OLD 3
#define VOICE_FORMAT_MASK_NEW 7

/* In the pre-2020 versions; the DSP uses none of the flags for looping, playing once and
 * streaming */
#define VOICE_PAUSE_OLD 0x00000004
/* Changed in the 2020 version to account for the different formats */
#define VOICE_PAUSE_NEW 0x00000008

/* These did not change between versions */
#define VOICE_FINISHED 0x00100000
#define VOICE_RUNNING  0x40000000

/* 1<<4 = scale gain by 1/1,    2<<2 = PCM decoding from ARAM, 1<<0 = 8-bit reads */
#define ACCELERATOR_FORMAT_8_BIT 0x0019
/* 0<<4 = scale gain by 1/2048, 2<<2 = PCM decoding from ARAM, 2<<0 = 16-bit reads */
#define ACCELERATOR_FORMAT_16_BIT 0x000a
/* Multiply samples by 0x100/1 = 0x100 (for ACCELERATOR_FORMAT_8_BIT) */
#define ACCELERATOR_GAIN_8_BIT 0x0100
/* Multiply samples by 0x800/2048 = 1 (for ACCELERATOR_FORMAT_16_BIT) */
#define ACCELERATOR_GAIN_16_BIT 0x0800

/* Copied from libaesnd/aesndlib.c's aesndpb_t (specifically the first 64 bytes); saved whole in
 * states */
#pragma pack(push, 1)
typedef struct aesnd_pb
{
   u32 out_buf;

   u32 buf_start;
   u32 buf_end;
   u32 buf_curr;

   u16 yn1;
   u16 yn2;
   u16 pds;

   /* Note: only u16-aligned, not u32-aligned.
    * libogc's version has separate u16 freq_l and freq_h fields. */
   u32 freq;
   u16 counter;

   s16 left;
   s16 right;
   u16 volume_l;
   u16 volume_r;

   u32 delay;

   u32 flags;
   u8 pad[20];
} aesnd_pb_t;
#pragma pack(pop)

typedef char aesnd_pb_size[sizeof(aesnd_pb_t) == 0x40 ? 1 : -1];

/* Number of 16-bit stereo samples in the output buffer: 2ms of sample data */
#define NUM_OUTPUT_SAMPLES 96

typedef struct aesnd_ucode
{
   dsp_ucode_t base;

   /* the left channel comes first */
   bool swap_left_right;
   bool new_flags;

   bool next_mail_is_pb_addr;
   u32 pb_addr;
   aesnd_pb_t pb;
   s16 output[NUM_OUTPUT_SAMPLES * 2];
   dsp_accelerator_t accelerator;
   bool has_shown_unsupported_format;
} aesnd_ucode_t;

/* ---- The parameter block, of which the microcode takes this much */

#define AESND_PB_BYTES 44

static void aesnd_read_pb(aesnd_ucode_t *aesnd)
{
   aesnd_pb_t *const pb = &aesnd->pb;
   const u8 *const memory =
         mem_get_pointer_for_range(aesnd->base.memory, aesnd->pb_addr, AESND_PB_BYTES);
   if (!memory)
   {
      memset(pb, 0, AESND_PB_BYTES);
      return;
   }
   pb->out_buf   = common_read_be32(memory + 0);
   pb->buf_start = common_read_be32(memory + 4);
   pb->buf_end   = common_read_be32(memory + 8);
   pb->buf_curr  = common_read_be32(memory + 12);
   pb->yn1       = common_read_be16(memory + 16);
   pb->yn2       = common_read_be16(memory + 18);
   pb->pds       = common_read_be16(memory + 20);
   pb->freq      = common_read_be32(memory + 22);
   pb->counter   = common_read_be16(memory + 26);
   pb->left      = (s16)common_read_be16(memory + 28);
   pb->right     = (s16)common_read_be16(memory + 30);
   pb->volume_l  = common_read_be16(memory + 32);
   pb->volume_r  = common_read_be16(memory + 34);
   pb->delay     = common_read_be32(memory + 36);
   pb->flags     = common_read_be32(memory + 40);
}

static void aesnd_write_pb(aesnd_ucode_t *aesnd)
{
   const aesnd_pb_t *const pb = &aesnd->pb;
   u8 *const memory =
         mem_get_pointer_for_range(aesnd->base.memory, aesnd->pb_addr, AESND_PB_BYTES);
   if (!memory)
      return;
   common_write_be32(memory + 0, pb->out_buf);
   common_write_be32(memory + 4, pb->buf_start);
   common_write_be32(memory + 8, pb->buf_end);
   common_write_be32(memory + 12, pb->buf_curr);
   common_write_be16(memory + 16, pb->yn1);
   common_write_be16(memory + 18, pb->yn2);
   common_write_be16(memory + 20, pb->pds);
   common_write_be32(memory + 22, pb->freq);
   common_write_be16(memory + 26, pb->counter);
   common_write_be16(memory + 28, (u16)pb->left);
   common_write_be16(memory + 30, (u16)pb->right);
   common_write_be16(memory + 32, pb->volume_l);
   common_write_be16(memory + 34, pb->volume_r);
   common_write_be32(memory + 36, pb->delay);
   common_write_be32(memory + 40, pb->flags);
}

/* ---- The samples */

static void aesnd_setup_accelerator(aesnd_ucode_t *aesnd, bool is_16_bit)
{
   dsp_accelerator_t *const acc = &aesnd->accelerator;
   const aesnd_pb_t *const pb   = &aesnd->pb;
   acc->sample_format = is_16_bit ? ACCELERATOR_FORMAT_16_BIT : ACCELERATOR_FORMAT_8_BIT;
   acc->gain          = is_16_bit ? ACCELERATOR_GAIN_16_BIT : ACCELERATOR_GAIN_8_BIT;
   dsp_accel_set_start_address(acc, pb->buf_start);
   dsp_accel_set_end_address(acc, pb->buf_end);
   dsp_accel_set_current_address(acc, pb->buf_curr);
   acc->yn1 = (s16)pb->yn1;
   dsp_accel_set_yn2(acc, (s16)pb->yn2);
   dsp_accel_set_pred_scale(acc, pb->pds);
}

static void aesnd_mix_voice(aesnd_ucode_t *aesnd)
{
   /* All of the coefficients (COEF_A1_0 at ffa0 - COEF_A2_7 at ffaf) are set to 0 */
   static const s16 coefs[16] = {0};
   aesnd_pb_t *const pb         = &aesnd->pb;
   dsp_accelerator_t *const acc = &aesnd->accelerator;
   const u32 format =
         pb->flags & (aesnd->new_flags ? VOICE_FORMAT_MASK_NEW : VOICE_FORMAT_MASK_OLD);
   const bool stereo     = (format & VOICE_STEREO) != 0;
   const u16 sign        = (format & VOICE_UNSIGNED) ? 0x8000 : 0;
   u32 remaining_samples = NUM_OUTPUT_SAMPLES;
   s16 *output           = aesnd->output;

   if ((pb->flags & (aesnd->new_flags ? VOICE_PAUSE_NEW : VOICE_PAUSE_OLD)) ||
         !(pb->flags & VOICE_RUNNING) || !pb->buf_start)
      return;

   /* The EDuke32 Wii version does not support 16-but unsigned stereo, and also has broken
    * handling of all mono formats. */
   if (aesnd->base.crc == AESND_EDUKE32 && !aesnd->has_shown_unsupported_format &&
         (!stereo || format == (VOICE_STEREO | VOICE_16_BIT | VOICE_UNSIGNED)))
   {
      aesnd->has_shown_unsupported_format = true;
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "EDuke32 Wii aesndlib uCode does not correctly handle this sample format: "
            "%u (flags: %08x)",
            (unsigned)format, (unsigned)pb->flags);
   }
   aesnd_setup_accelerator(aesnd, (format & VOICE_16_BIT) != 0);

   /* Note: We don't handle masking/sign extension from use of $ac0.h and $ac1.h, as this isn't
    * something that should happen if the PowerPC code is using the library normally.
    * This applies throughout. */
   if (pb->delay != 0)
   {
      /* delay_loop
       * This is implemented with a BLOOP and then a read from the loop counter stack register in
       * the actual uCode. I'm not 100% sure how it works/if it works correctly there.
       * The sample at which the delay ends is counted, but not gone past. */
      const u32 passed = pb->delay < NUM_OUTPUT_SAMPLES ? pb->delay : NUM_OUTPUT_SAMPLES;
      remaining_samples -= passed;
      pb->delay -= passed;
      output += (pb->delay ? passed : passed - 1) * 2;
   }

   /* no_delay - operates in set40 mode */
   for (; remaining_samples != 0; remaining_samples--)
   {
      u32 counter;

      output[0] = (s16)dsp_saturate_s16(output[0] + pb->right);
      output[1] = (s16)dsp_saturate_s16(output[1] + pb->left);
      output += 2;

      counter     = pb->counter + pb->freq;
      pb->counter = (u16)counter;
      counter >>= 16;
      if (counter)
      {
         s16 first  = 0;
         s16 second = 0;
         s16 new_l, new_r;

         /* jrge $ar3 (using select_mixer table) */
         for (; counter; counter--)
         {
            first  = (s16)dsp_accel_read_sample(acc, coefs);
            second = stereo ? (s16)dsp_accel_read_sample(acc, coefs) : first;
         }
         first  = (s16)(first ^ sign);
         second = (s16)(second ^ sign);

         /* The 2012 version swapped the left and right input channels so that left comes first,
          * and then right. Before, right came before left. The 2012 version didn't update comments
          * for it, though. */
         new_l = aesnd->swap_left_right ? first : second;
         new_r = aesnd->swap_left_right ? second : first;

         /* mix_samples, clamping from set40 mode */
         pb->left  = (s16)dsp_saturate_s16(((s32)new_l * pb->volume_l) >> 8);
         pb->right = (s16)dsp_saturate_s16(((s32)new_r * pb->volume_r) >> 8);
      }
   }

   /* mixer_end - back to set16 mode */
   pb->pds      = acc->pred_scale;
   pb->yn2      = (u16)acc->yn2;
   pb->yn1      = (u16)acc->yn1;
   pb->buf_curr = acc->current_address;
}

static void aesnd_process_voice(aesnd_ucode_t *aesnd)
{
   aesnd_mix_voice(aesnd);
   /* finish_voice */
   aesnd->pb.flags |= VOICE_FINISHED;
   aesnd_write_pb(aesnd);
   dsp_mail_push(aesnd->base.mail_handler, DSP_SYNC, true, 0);
}

/* ---- The mails */

static void aesnd_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   aesnd_ucode_t *const aesnd = (aesnd_ucode_t*)ucode;

   if (ucode->upload_in_progress)
   {
      dsp_ucode_prepare_boot(ucode, mail);
      return;
   }
   if (aesnd->next_mail_is_pb_addr)
   {
      /* get_pb_address */
      aesnd->pb_addr              = mail;
      aesnd->next_mail_is_pb_addr = false;
      /* No mail is sent in response */
      return;
   }

   switch (mail)
   {
   /* No mail is sent in response to these two. */
   case MAIL_NEW_UCODE:
      ucode->upload_in_progress = true;
      break;
   case MAIL_RESET:
      dsp_hle_set_ucode(ucode->hle, UCODE_ROM);
      break;

   case MAIL_PROCESS_FIRST_VOICE:
      aesnd_read_pb(aesnd);
      memset(aesnd->output, 0, sizeof(aesnd->output));
      aesnd_process_voice(aesnd);
      break;
   case MAIL_PROCESS_NEXT_VOICE:
      aesnd_read_pb(aesnd);
      aesnd_process_voice(aesnd);
      break;
   case MAIL_GET_PB_ADDRESS:
      aesnd->next_mail_is_pb_addr = true;
      /* No mail is sent in response */
      break;
   case MAIL_SEND_SAMPLES:
      mem_copy_to_emu_swapped16(
            ucode->memory, aesnd->pb.out_buf, aesnd->output, sizeof(aesnd->output));
      dsp_mail_push(ucode->mail_handler, DSP_SYNC, true, 0);
      break;
   case MAIL_TERMINATE:
      /* Before the 2022 version, the relevant code looks like this:
       *
       * lrs $acc1.m,@CMBL
       * ...
       * cmpi $acc1.m,#0xdead
       * jeq task_terminate
       *
       * The cmpi instruction always sign-extends, so it will compare $acc1 with 0xff'dead'0000.
       * However, recv_cmd runs in set16 mode, so the load to $acc1 will produce 0x00'dead'0000.
       * This means that the comparison never succeeds, and no mail is sent in response to
       * MAIL_TERMINATE. This means that __dsp_donecallback is never called (since that's
       * normally called in response to DSP_DONE), so __aesnddspinit is never cleared, so
       * AESND_Reset never returns, resulting in a hang. We always send the mail to avoid this
       * hang. (It's possible to exit without calling AESND_Reset, so most homebrew probably
       * isn't affected by this bug in the first place.) */
      if (ucode->crc != AESND_2022_PAD && ucode->crc != AESND_2023)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
               "AESndUCode - MAIL_TERMINATE is broken in this version of the "
               "uCode; this will hang on real hardware or with DSP LLE");
      /* This doesn't actually change the state of the DSP code. */
      dsp_mail_push(ucode->mail_handler, DSP_DONE, true, 0);
      break;
   default:
      /* No mail is sent in this case. The actual uCode halts on unknown cdd1 commands, which I
       * have not implemented. */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "AESndUCode - unknown command: %08x", (unsigned)mail);
      break;
   }
}

/* ---- */

static void aesnd_construct(dsp_ucode_t *ucode)
{
   aesnd_ucode_t *const aesnd = (aesnd_ucode_t*)ucode;
   aesnd->swap_left_right     = ucode->crc != AESND_2010;
   aesnd->new_flags           = ucode->crc != AESND_2010 && ucode->crc != AESND_2012;
   dsp_accel_init(&aesnd->accelerator, ucode->mail_handler->dsp, DSP_ACCEL_AESND, NULL);
}

static void aesnd_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, DSP_INIT, false, 0);
}

static void aesnd_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   aesnd_ucode_t *const aesnd = (aesnd_ucode_t*)ucode;
   dsp_ucode_do_state_shared(ucode, p);
   pointer_wrap_do_bool(p, &aesnd->next_mail_is_pb_addr);
   POINTER_WRAP_DO(p, aesnd->pb_addr);
   POINTER_WRAP_DO(p, aesnd->pb);
   POINTER_WRAP_DO(p, aesnd->output);
   dsp_accel_do_state(&aesnd->accelerator, p);
}

const dsp_ucode_ops_t dsp_ucode_aesnd = {sizeof(aesnd_ucode_t), aesnd_construct, aesnd_initialize,
      aesnd_handle_mail, dsp_ucode_update_interrupt, aesnd_do_state};
