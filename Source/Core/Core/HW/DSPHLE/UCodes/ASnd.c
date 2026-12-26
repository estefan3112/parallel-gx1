/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* High-level emulation for the libasnd ucode, used by older homebrew
 * libasnd is copyright 2008 Hermes <www.entuwii.net> and released under the BSD-3-Clause license */

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"

/* "fill the internal sample buffer and process the voice internally" */
#define MAIL_INPUT_SAMPLES 0x0111
/* "get samples from the external buffer to the internal buffer and process the voice mixing the
 * samples internally" (not used) */
#define MAIL_INPUT_SAMPLES_2 0x0112
/* "get the address of the voice datas buffer (CHANNEL DATAS)" (actually sets it) */
#define MAIL_SET_VOICE_DATA_BUFFER 0x0123
/* "process the voice mixing the samples internally" */
#define MAIL_INPUT_NEXT_SAMPLES 0x0222
/* "send the samples for the internal buffer to the external buffer" */
#define MAIL_SEND_SAMPLES 0x0666
/* "special: to dump the IROM Datas (remember disable others functions from the interrupt vector to
 * use) (CMBH+0x8000) contains the address of IROM" (not used) */
#define MAIL_ROM_DUMP_WORD 0x0777
/* "Used for test" (not used) */
#define MAIL_TEST      0x0888
#define MAIL_TERMINATE 0x0999

/* Note that there are additional flags used on the powerpc side (UPDATEADD, UPDATE, and VOLUPDATE)
 * that are not relevant to the DSP side.
 * The old flags are used in the 2008 and 2009 versions, while the new ones are used in the 2011
 * and 2020 versions. */
#define OLD_FLAGS_VOICE_PAUSE        (1 << 5)
#define OLD_FLAGS_VOICE_LOOP         (1 << 2)
#define OLD_FLAGS_SAMPLE_FORMAT_MASK 3

#define NEW_FLAGS_VOICE_PAUSE        (1 << 9)
#define NEW_FLAGS_VOICE_LOOP         (1 << 8)
#define NEW_FLAGS_SAMPLE_FORMAT_MASK 7
/* The upper 16 bits: used on the PowerPC side as an enabled flag (if 0, then the voice isn't
 * active), and on the DSP side as the step in bytes after each read. */
#define FLAGS_SAMPLE_FORMAT_BYTES_SHIFT 16

#define SAMPLE_RATE 48000

/* The input sample buffer is of 0x20 bytes, aligned to as many in main memory. The DSP itself
 * operates on 16-bit words, of which that is 0x10. */
#define INPUT_BYTES     0x20
#define INPUT_BYTE_MASK (INPUT_BYTES - 1)
#define INPUT_WORDS     (INPUT_BYTES / 2)
#define INPUT_WORD_MASK (INPUT_WORDS - 1)

/* Number of 16-bit stereo samples in the output buffer */
#define NUM_OUTPUT_SAMPLES 1024

/* Copied from libasnd/asndlib.c's t_sound_data; saved whole in states */
typedef struct asnd_voice
{
   /* output buffer 4096 bytes aligned to 32 */
   u32 out_buf;
   /* samples per delay to start (48000 == 1sec) */
   u32 delay_samples;
   /* 2008/2009 versions: (step<<16) | (loop<<2) | (type & 3) used in DSP side
    * 2011/2020 versions: (step<<16) | (statuses<<8) | (type & 7) used in DSP side */
   u32 flags;
   /* internal addr counter */
   u32 start_addr;
   /* end voice physical pointer (bytes without alignment, but remember it reads in blocks of 32
    * bytes (use padding to the end)) */
   u32 end_addr;
   /* freq operation */
   u32 freq;
   /* internally used to store de last sample played */
   s16 left, right;
   /* internally used to convert freq to 48000Hz samples */
   u32 counter;
   /* volume (from 0 to 256) */
   u16 volume_l, volume_r;
   /* initial voice2 physical pointer (bytes aligned 32 bytes) (to do a ring) */
   u32 start_addr2;
   /* end voice2 physical pointer (as end_addr) */
   u32 end_addr2;
   /* volume (from 0 to 256) for voice 2 */
   u16 volume2_l, volume2_r;
   /* initial voice physical pointer backup (bytes aligned to 32 bytes): It is used for test
    * pointers purpose */
   u32 backup_addr;
   /* voice tick counter - not used by DSP code */
   u32 tick_counter;
   /* callback - not used by DSP code */
   u32 cb;
   u32 pad;
} asnd_voice_t;

typedef char asnd_voice_size[sizeof(asnd_voice_t) == 0x40 ? 1 : -1];

typedef struct asnd_ucode
{
   dsp_ucode_t base;

   /* the right channel comes first */
   bool swap_left_right;
   bool new_flags;

   bool next_mail_is_voice_addr;
   u32 voice_addr;
   asnd_voice_t voice;

   /* The uCode allocates twice as much as it reads into. The rest is only read in an edge-case of
    * the 16-bit stereo formats, which add 1 to an index after masking it; this probably doesn't
    * happen in practice, as it would require the buffer address starting at 2 instead of 0. */
   u16 input[INPUT_WORDS * 2];
   u16 output[NUM_OUTPUT_SAMPLES * 2];
} asnd_ucode_t;

/* ---- The voice, in emulated memory: all of 32 bits but these pairs of 16 */

#define ASND_VOICE_WORDS (sizeof(asnd_voice_t) / sizeof(u32))

static bool asnd_is_pair(size_t word)
{
   return word == offsetof(asnd_voice_t, left) / sizeof(u32) ||
          word == offsetof(asnd_voice_t, volume_l) / sizeof(u32) ||
          word == offsetof(asnd_voice_t, volume2_l) / sizeof(u32);
}

/* A big endian word there to a host one, or back */
static u32 asnd_swap_word(size_t word, u32 value)
{
   value = common_swap32(value);
   return asnd_is_pair(word) ? (value >> 16) | (value << 16) : value;
}

static void asnd_read_voice(asnd_ucode_t *asnd)
{
   const u8 *const memory =
         mem_get_pointer_for_range(asnd->base.memory, asnd->voice_addr, sizeof(asnd->voice));
   u32 *const words = (u32*)&asnd->voice;
   size_t i;
   memset(&asnd->voice, 0, sizeof(asnd->voice));
   if (!memory)
      return;
   memcpy(words, memory, sizeof(asnd->voice));
   for (i = 0; i < ASND_VOICE_WORDS; i++)
      words[i] = asnd_swap_word(i, words[i]);
}

static void asnd_write_voice(asnd_ucode_t *asnd)
{
   u8 *const memory =
         mem_get_pointer_for_range(asnd->base.memory, asnd->voice_addr, sizeof(asnd->voice));
   const u32 *const words = (const u32*)&asnd->voice;
   size_t i;
   for (i = 0; memory && i < ASND_VOICE_WORDS; i++)
   {
      const u32 value = asnd_swap_word(i, words[i]);
      memcpy(memory + i * 4, &value, sizeof(value));
   }
}

/* ---- The samples */

static void asnd_read_input(asnd_ucode_t *asnd)
{
   /* The microcode has this twice, once without the mask, for an address that is aligned. */
   mem_copy_from_emu_swapped16(asnd->base.memory, asnd->input,
         asnd->voice.start_addr & ~(u32)INPUT_BYTE_MASK, INPUT_BYTES);
}

/* The voice's second buffer, as set by the PowerPC side, in place of the one that ended */
static void asnd_change_buffer(asnd_ucode_t *asnd)
{
   asnd_voice_t *const voice = &asnd->voice;
   voice->volume_l           = voice->volume2_l;
   voice->volume_r           = voice->volume2_r;
   voice->end_addr           = voice->end_addr2;
   voice->start_addr         = voice->start_addr2;
   voice->backup_addr        = voice->start_addr2;

   if (!(voice->flags & (asnd->new_flags ? NEW_FLAGS_VOICE_LOOP : OLD_FLAGS_VOICE_LOOP)))
   {
      voice->start_addr2 = 0;
      voice->end_addr2   = 0;
   }
}

/* The sample at start_addr in one of the 8 formats sample_selector picks from; the first value
 * goes to $ax0.h, the second to $ax1.h */
static void asnd_read_sample(const asnd_ucode_t *asnd, u32 format, s16 *first, s16 *second)
{
   const u32 address = asnd->voice.start_addr;
   const u16 *input  = &asnd->input[(address >> 1) & INPUT_WORD_MASK];
   u16 sample        = input[0];

   switch (format)
   {
   case 1: /* mono_16bits */
      *first = *second = (s16)sample;
      break;
   case 2: /* stereo_8bits */
   case 6: /* stereo_8bits_unsigned */
      if (format == 6)
         sample ^= 0x8080;
      *first  = (s16)(sample & 0xff00);
      *second = (s16)(u16)(sample << 8);
      break;
   case 3: /* stereo_16bits */
      *first  = (s16)sample;
      *second = (s16)input[1];
      break;
   case 5: /* mono_16bits_le */
      *first = *second = (s16)common_swap16(sample);
      break;
   case 7: /* stereo_16bits_le */
      *first  = (s16)common_swap16(sample);
      *second = (s16)common_swap16(input[1]);
      break;
   default: /* 0, mono_8bits, and 4, mono_8bits_unsigned */
      sample = (u16)((address & 1) ? sample << 8 : sample & 0xff00);
      if (format == 4)
         sample ^= 0x8000; /* Flip the sign bit - effectively adding 0x8000 */
      *first = *second = (s16)sample;
      break;
   }
}

static s16 asnd_mix(u16 output, s16 sample)
{
   return (s16)dsp_saturate_s16((s32)(s16)output + sample);
}

static void asnd_mix_voice(asnd_ucode_t *asnd)
{
   asnd_voice_t *const voice = &asnd->voice;
   const u32 format          = voice->flags &
         (asnd->new_flags ? NEW_FLAGS_SAMPLE_FORMAT_MASK : OLD_FLAGS_SAMPLE_FORMAT_MASK);
   const u32 step     = voice->flags >> FLAGS_SAMPLE_FORMAT_BYTES_SHIFT;
   u16 *output        = asnd->output;
   const u16 *out_end = asnd->output + NUM_OUTPUT_SAMPLES * 2;

   if (voice->flags & (asnd->new_flags ? NEW_FLAGS_VOICE_PAUSE : OLD_FLAGS_VOICE_PAUSE))
      return;
   if (voice->start_addr == 0)
   {
      asnd_change_buffer(asnd);
      if (voice->start_addr == 0)
         return;
   }

   /* Note: We don't handle masking/sign extension from use of $ac0.h and $ac1.h, as this isn't
    * something that should happen if the PowerPC code is using the library normally.
    * This applies throughout. */
   if (voice->delay_samples != 0)
   {
      voice->right = 0;
      voice->left  = 0;
      /* The rest of the delay goes by, or all samples but one of the frame. No sample is mixed in
       * this frame then: the microcode is commented with "load remanent samples to be processed in
       * AXL0", but they use "MRR $AX0.L, $AC1.L" when the remaining samples are in $AC1.M. */
      voice->delay_samples -= voice->delay_samples < NUM_OUTPUT_SAMPLES ?
            voice->delay_samples :
            NUM_OUTPUT_SAMPLES - 1;
      output = asnd->output + NUM_OUTPUT_SAMPLES * 2;
   }

   asnd_read_input(asnd);
   while (output != out_end)
   {
      s16 new_l, new_r;

      output[0] = (u16)asnd_mix(output[0], voice->right);
      output[1] = (u16)asnd_mix(output[1], voice->left);
      output += 2;

      /* "adds the counter with the voice frequency and test if it >=48000 to get the next
       * sample" */
      voice->counter += voice->freq;
      if (voice->counter < SAMPLE_RATE)
         continue;

      if (voice->freq <= SAMPLE_RATE)
      {
         /* get_sample: "fast method" */
         voice->counter -= SAMPLE_RATE;
         voice->start_addr += step;
      }
      else
      {
         /* get_sample2: "slow method". It reads each block it passes, of which the last stays. */
         u32 block   = 0;
         bool passed = false;
         while (voice->counter >= SAMPLE_RATE)
         {
            voice->counter -= SAMPLE_RATE;
            voice->start_addr += step;
            if ((voice->start_addr & INPUT_BYTE_MASK) == 0)
            {
               block  = voice->start_addr;
               passed = true;
            }
         }
         if (passed)
            mem_copy_from_emu_swapped16(asnd->base.memory, asnd->input, block, INPUT_BYTES);
      }

      if (voice->start_addr >= voice->end_addr)
      {
         /* get_new_buffer */
         asnd_change_buffer(asnd);
         if (voice->start_addr == 0)
         {
            /* zero_samples */
            voice->right = 0;
            voice->left  = 0;
            continue;
         }
         asnd_read_input(asnd);
      }
      /* jump_load_smp_addr: at the start of a block it is read */
      if (((voice->start_addr >> 1) & INPUT_WORD_MASK) == 0)
         mem_copy_from_emu_swapped16(
               asnd->base.memory, asnd->input, voice->start_addr, INPUT_BYTES);

      /* Most versions of the ASnd ucode have the right channel come before the left channel.
       * The Desert Bus and 2024 versions swapped the left and right input channels so that left
       * comes first, and then right, matching mp3/ogg files. */
      if (asnd->swap_left_right)
         asnd_read_sample(asnd, format, &new_r, &new_l);
      else
         asnd_read_sample(asnd, format, &new_l, &new_r);

      /* out_samp: "multiply sample x volume" */
      voice->left  = (s16)(((s32)new_l * voice->volume_l) >> 8);
      voice->right = (s16)(((s32)new_r * voice->volume_r) >> 8);
   }

   /* end_process */
   if (voice->start_addr == 0)
      asnd_change_buffer(asnd);
}

static void asnd_process_voice(asnd_ucode_t *asnd)
{
   asnd_mix_voice(asnd);
   asnd_write_voice(asnd);
   dsp_mail_push(asnd->base.mail_handler, DSP_SYNC, true, 0);
}

/* ---- The mails */

static void asnd_warn(const char *what, u32 mail)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__, "ASndUCode - %s: %08x",
         what, (unsigned)mail);
}

static void asnd_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   asnd_ucode_t *const asnd               = (asnd_ucode_t*)ucode;
   dsp_mail_handler_t *const mail_handler = ucode->mail_handler;

   if (ucode->upload_in_progress)
   {
      dsp_ucode_prepare_boot(ucode, mail);
      return;
   }
   if (asnd->next_mail_is_voice_addr)
   {
      asnd->voice_addr              = mail;
      asnd->next_mail_is_voice_addr = false;
      /* No mail is sent in response */
      return;
   }
   if ((mail & TASK_MAIL_MASK) == TASK_MAIL_TO_DSP)
   {
      /* No mail is sent in response to any of these */
      if (mail == MAIL_NEW_UCODE)
         ucode->upload_in_progress = true;
      else if (mail == MAIL_RESET)
         dsp_hle_set_ucode(ucode->hle, UCODE_ROM);
      else
         asnd_warn("unknown 0xcdd1 command", mail);
      return;
   }

   /* The ucode only checks the lower word (as long as the upper word is not 0xCDD1). */
   switch (mail & 0xffff)
   {
   case MAIL_INPUT_SAMPLES:
      asnd_read_voice(asnd);
      memset(asnd->output, 0, sizeof(asnd->output));
      asnd_process_voice(asnd);
      break;
   case MAIL_INPUT_SAMPLES_2:
      asnd_warn("MAIL_INPUT_SAMPLES_2, not normally used", mail);
      asnd_read_voice(asnd);
      mem_copy_from_emu_swapped16(
            ucode->memory, asnd->output, asnd->voice.out_buf, sizeof(asnd->output));
      asnd_process_voice(asnd);
      break;
   case MAIL_SET_VOICE_DATA_BUFFER:
      asnd->next_mail_is_voice_addr = true;
      /* No mail is sent in response */
      break;
   case MAIL_INPUT_NEXT_SAMPLES:
      asnd_read_voice(asnd);
      asnd_process_voice(asnd);
      break;
   case MAIL_SEND_SAMPLES:
      mem_copy_to_emu_swapped16(
            ucode->memory, asnd->voice.out_buf, asnd->output, sizeof(asnd->output));
      dsp_mail_push(mail_handler, DSP_SYNC, true, 0);
      break;
   case MAIL_ROM_DUMP_WORD:
      asnd_warn("MAIL_ROM_DUMP_WORD, not normally used", mail);
      /* Reads instruction at 0x8000 | (mail >> 16), and sends it back in DMBL. DMBH is 0. */
      dsp_mail_push(mail_handler, 0x00000000, false, 0); /* DIRQ is not set */
      break;
   case MAIL_TEST:
      asnd_warn("MAIL_TEST, not normally used", mail);
      /* Runs `lri $ac0.m, #0x0` and `andf $ac0.m, #0x1`
       * and then sends $sr in DMBH and $ac0.m in DMBL
       * The exact value of $sr will vary, but this isn't used by anything in practice. */
      dsp_mail_push(mail_handler, 0x22640000, false, 0); /* DIRQ is not set */
      break;
   case MAIL_TERMINATE:
      if (ucode->crc != ASND_2008)
      {
         /* This doesn't actually change the state of the system. */
         dsp_mail_push(mail_handler, DSP_DONE, true, 0);
         break;
      }
      asnd_warn("MAIL_TERMINATE is not supported in this version", mail);
      dsp_mail_push(mail_handler, DSP_SYNC, true, 0);
      break;
   default:
      asnd_warn("unknown command", mail);
      dsp_mail_push(mail_handler, DSP_SYNC, true, 0);
      break;
   }
}

/* ---- */

static void asnd_construct(dsp_ucode_t *ucode)
{
   asnd_ucode_t *const asnd = (asnd_ucode_t*)ucode;
   const u32 crc            = ucode->crc;
   asnd->swap_left_right    = crc == ASND_2008 || crc == ASND_2009 || crc == ASND_2011 ||
         crc == ASND_2020 || crc == ASND_2020_PAD;
   asnd->new_flags = crc != ASND_2008 && crc != ASND_2009;
}

static void asnd_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, DSP_INIT, false, 0);
}

static void asnd_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   asnd_ucode_t *const asnd = (asnd_ucode_t*)ucode;
   dsp_ucode_do_state_shared(ucode, p);
   pointer_wrap_do_bool(p, &asnd->next_mail_is_voice_addr);
   POINTER_WRAP_DO(p, asnd->voice_addr);
   POINTER_WRAP_DO(p, asnd->voice);
   POINTER_WRAP_DO(p, asnd->input);
   POINTER_WRAP_DO(p, asnd->output);
}

const dsp_ucode_ops_t dsp_ucode_asnd = {sizeof(asnd_ucode_t), asnd_construct, asnd_initialize,
      asnd_handle_mail, dsp_ucode_update_interrupt, asnd_do_state};
