/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* High-level emulation for the family of UCodes ("DAC", "Zelda") of Nintendo's own games. */

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include <stddef.h>
#include <string.h>

#if defined(_M_X86_64)
#include <emmintrin.h>
#elif defined(_M_ARM_64)
#include <arm_neon.h>
#endif

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/DSP.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"

/* These flags modify the behavior of the HLE implementation based on the UCode
 * version. When introducing a new flag, please recheck the behavior of each
 * UCode version. */
enum
{
   /* UCode for Wii where no ARAM is present. Instead of using ARAM, DMAs from
    * MRAM are used to transfer sound data. */
   NO_ARAM = 0x00000001,

   /* Multiply by two the computed Dolby positional volumes. Some UCodes do
    * not do that (Zelda TWW for example), others do (Zelda TP, SMG). */
   MAKE_DOLBY_LOUDER = 0x00000002,

   /* Light version of the UCode: no Dolby mixing, different synchronization
    * protocol, etc. */
   LIGHT_PROTOCOL = 0x00000004,

   /* If set, only consider 4 of the 6 non-Dolby mixing outputs. Early
    * versions of the Zelda UCode only had 4. */
   FOUR_MIXING_DESTS = 0x00000008,

   /* Handle smaller VPBs that are missing their 0x40-0x80 area. Very early
    * versions of the Zelda UCode used 0x80 sized VPBs. */
   TINY_VPB = 0x00000010,

   /* If set, interpret non-Dolby mixing parameters as step/current volume
    * instead of target/current volume. */
   VOLUME_EXPLICIT_STEP = 0x00000020,

   /* If set, handle synchronization per-frame instead of per-16-voices. */
   SYNC_PER_FRAME = 0x00000040,

   /* If set, does not support command 0D. TODO: rename. */
   NO_CMD_0D = 0x00000080,

   /* If set, command 0C is used for GBA crypto. This was used before the GBA
    * UCode and UCode switching was available. */
   SUPPORTS_GBA_CRYPTO = 0x00000100,

   /* If set, command 0C is used for an unknown purpose. TODO: rename. */
   WEIRD_CMD_0C = 0x00000200,

   /* If set, command 0D (unknown purpose) is combined with the render command,
    * which as such takes two more command arguments. TODO: rename. */
   COMBINED_CMD_0D = 0x00000400,

   /* If set, each frame starts by mixing the back (surround) buffers into the front buffers,
    * which they replace, and clearing them; else the front buffers are cleared and the back
    * ones decay. */
   BACK_MIXED_INTO_FRONT = 0x00000800,

   /* If set, a Dolby voice's reverb volume is scaled by the master volume twice: the reverb
    * factor is first multiplied by it (a 1.15 product), then applied to the quadrant volumes it
    * has already scaled. Checked against 0x56D36052's code. */
   DOLBY_REVERB_TIMES_MASTER = 0x00001000,

   /* If set, a Dolby voice's volume steps to its target in 32 steps over the first 64 samples
    * and holds for the last 16, as 0x56D36052's mixer does, instead of ramping over all 80. */
   DOLBY_VOLUME_IN_32_STEPS = 0x00002000
};

static const struct
{
   u32 crc;
   u32 flags;
} s_versions[] = {
      /* GameCube IPL/BIOS, NTSC. */
      {0x24B22038, LIGHT_PROTOCOL | FOUR_MIXING_DESTS | TINY_VPB | VOLUME_EXPLICIT_STEP |
                       NO_CMD_0D | WEIRD_CMD_0C},
      /* GameCube IPL/BIOS, PAL. */
      {0x6BA3B3EA, LIGHT_PROTOCOL | FOUR_MIXING_DESTS | NO_CMD_0D},
      /* Pikmin 1 GC NTSC Demo. */
      {0xDF059F68, LIGHT_PROTOCOL | NO_CMD_0D | SUPPORTS_GBA_CRYPTO},
      /* Pikmin 1 GC NTSC.
       * Animal Crossing. */
      {0x4BE6A5CB, LIGHT_PROTOCOL | NO_CMD_0D | SUPPORTS_GBA_CRYPTO},
      /* Luigi's Mansion. */
      {0x42F64AC4, LIGHT_PROTOCOL | NO_CMD_0D | WEIRD_CMD_0C},
      /* Pikmin 1 GC PAL. */
      {0x267FD05A, SYNC_PER_FRAME | NO_CMD_0D},
      /* Super Mario Sunshine. */
      {0x56D36052, SYNC_PER_FRAME | NO_CMD_0D | BACK_MIXED_INTO_FRONT | DOLBY_REVERB_TIMES_MASTER |
                       DOLBY_VOLUME_IN_32_STEPS},
      /* The Legend of Zelda: The Wind Waker. */
      {0x86840740, 0},
      /* The Legend of Zelda: Collector's Edition (except Wind Waker).
       * The Legend of Zelda: Four Swords Adventures.
       * Mario Kart: Double Dash.
       * Pikmin 2 GC NTSC. */
      {0x2FCDF1EC, MAKE_DOLBY_LOUDER},
      /* The Legend of Zelda: Twilight Princess / GC.
       * Donkey Kong Jungle Beat GC.
       *
       * TODO: These do additional filtering at frame rendering time. We don't
       * implement this yet. */
      {0x6CA33A6D, MAKE_DOLBY_LOUDER | COMBINED_CMD_0D},
      /* The Legend of Zelda: Twilight Princess / Wii.
       * Link's Crossbow Training. */
      {0x6C3F6F94, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D},
      /* Super Mario Galaxy.
       * Super Mario Galaxy 2.
       * Donkey Kong Jungle Beat Wii. */
      {0xD643001F, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D},
      /* Pikmin 1 New Play Control. */
      {0xB7EB9A9C, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D},
      /* Pikmin 2 New Play Control. */
      {0xEAEB38CC, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D},
};

/* Samples a frame, and in every mixing buffer */
#define FRAME_SAMPLES 0x50

/* The mixing buffers, in the order states have them */
enum
{
   BUF_FRONT_LEFT = 0,
   BUF_FRONT_RIGHT,
   BUF_BACK_LEFT,
   BUF_BACK_RIGHT,
   BUF_FRONT_LEFT_REVERB,
   BUF_FRONT_RIGHT_REVERB,
   BUF_BACK_LEFT_REVERB,
   BUF_BACK_RIGHT_REVERB,
   BUF_UNK0_REVERB,
   BUF_UNK1_REVERB,
   BUF_UNK0,
   BUF_UNK1,
   BUF_UNK2,
   NUM_BUFFERS
};

/* The four that have a reverb parameter block, in the blocks' order */
#define NUM_REVERB_PBS 4
static const u8 s_reverb_buffers[NUM_REVERB_PBS] = {
      BUF_UNK0_REVERB, BUF_UNK1_REVERB, BUF_FRONT_LEFT_REVERB, BUF_FRONT_RIGHT_REVERB};

enum
{
   MAIL_STATE_WAITING = 0,
   MAIL_STATE_RENDERING,
   MAIL_STATE_WRITING_CMD,
   MAIL_STATE_HALTED
};

#define CMD_BUFFER_SIZE 64
#define SYNC_FLAGS      256

typedef struct zelda_ucode
{
   dsp_ucode_t base;

   /* Flags that alter the behavior of the UCode, see above */
   u32 flags;

   /* UCode state machine. The control flow in the Zelda UCode family is quite
    * complex, using interrupt handlers heavily to handle incoming messages
    * which, depending on the type, get handled immediately or are queued in a
    * command buffer. In this implementation, the synchronous+interrupts flow
    * of the original DSP implementation is rewritten in an asynchronous/coro
    * + state machine style. It is less readable, but the best we can do given
    * our constraints. */
   u32 mail_state;
   u32 mail_expected_cmd_mails;

   /* Voice synchronization / audio rendering flow control. When rendering an
    * audio frame, only voices up to max_voice_id will be rendered until a
    * sync mail arrives, increasing the value of max_voice_id. Additionally,
    * these sync mails contain 16 bit values that are used as bitfields to
    * control voice skipping on a voice per voice level. */
   u32 sync_max_voice_id;
   u16 sync_voice_skip_flags[SYNC_FLAGS];
   bool sync_flags_second_half;

   /* Command buffer (circular queue with r/w indices). Filled by the mails
    * when the state machine is in WRITING_CMD state. Commands get executed
    * when entering WAITING state and we are not rendering audio. */
   u32 cmd_buffer[CMD_BUFFER_SIZE];
   u32 read_offset;
   u32 write_offset;
   u32 pending_commands_count;
   bool cmd_can_execute;

   /* Audio rendering flow control state. */
   u32 rendering_requested_frames;
   u16 rendering_voices_per_frame;
   u32 rendering_curr_frame;
   u32 rendering_curr_voice;

   /* Whether the frame needs to be prepared or not. */
   bool prepared;

   /* MRAM addresses where output samples should be copied. */
   u32 output_lbuf_addr;
   u32 output_rbuf_addr;
   /* Output volume applied to buffers before being uploaded to RAM. */
   u16 output_volume;

   s16 buffers[NUM_BUFFERS][FRAME_SAMPLES];

   /* The tables, which the setup command copies in from emulated memory: coefficients used for
    * resampling; const patterns used for some voice samples source, 4 x 0x40 samples; sin(x)
    * values for x in [0.0;pi/4] (sin(x) in [1.0;0.0]), in 1.15 fixed format; coefficients of
    * the AFC decoder. */
   s16 resampling_coeffs[0x100];
   s16 const_patterns[0x100];
   s16 sine_table[0x80];
   s16 afc_coeffs[0x20];

   /* On the Wii, base address of the MRAM or ExRAM region replacing ARAM. */
   u32 aram_base_addr;
   /* Base address where VPBs are stored linearly in RAM. */
   u32 vpb_base_addr;
   u32 reverb_pb_base_addr;

   u16 reverb_pb_frames_count[NUM_REVERB_PBS];
   s16 reverb_last8[NUM_REVERB_PBS][8];
} zelda_ucode_t;

/* ---- A voice's parameter block (VPB), in emulated memory of big endian words */

/* The full size, of 16-bit words. The first 0x80 are written back, the rest are read-only. */
#define VPB_WORDS         0xC0
#define VPB_WRITTEN_WORDS 0x80
/* What very early versions have, without words 0x40 to 0x80 */
#define TINY_VPB_WORDS         0x80
#define TINY_VPB_WRITTEN_WORDS 0x40

typedef struct zelda_vpb
{
   /* If zero, skip processing this voice. */
   u16 enabled;

   /* If non zero, skip processing this voice. */
   u16 done;

   /* In 4.12 format. 1.0 (0x1000) means 0x50 raw samples from RAM/accelerator
    * will be "resampled" to 0x50 input samples. 2.0 (0x2000) means 2 raw
    * samples for one input samples. 0.5 (0x800) means one raw sample for 2
    * input samples. */
   u16 resampling_ratio;

   u16 unk_03;

   /* If non zero, reset some value in the VPB when processing it. */
   u16 reset_vpb;

   /* If non zero, tells PCM8/PCM16 sample sources that the end of the voice
    * has been reached and looping should be considered if enabled. */
   u16 end_reached;

   /* If non zero, input samples to this VPB will be the fixed value from
    * VPB[33] (constant_sample_value). This is used when a voice is being
    * terminated in order to force silence. */
   u16 use_constant_sample;

   /* Number of samples that should be saved in the VPB for processing during
    * future frames. Should be at most TODO. */
   u16 samples_to_keep_count;

   /* Channel mixing information. Each voice can be mixed to 6 different
    * channels, with separate volume information.
    *
    * Used only if VPB[2C] (use_dolby_volume) is not set. Otherwise, the
    * values from VPB[0x20:0x2C] are used to mix to all available channels. */
   struct
   {
      /* Can be treated as an ID, but in the real world this is actually the
       * address in DRAM of a DSP buffer. The game passes that information to
       * the DSP, which means the game must know the memory layout of the DSP
       * UCode... that's terrible. */
      u16 id;

      s16 target_volume;
      s16 current_volume;

      u16 unk;
   } channels[6];

   u16 unk_20_28[0x8];

   /* When using Dolby voice mixing (see VPB[2C] use_dolby_volume), the X
    * (left/right) and Y (front/back) coordinates of the sound. 0x00 is all
    * right/back, 0x7F is all left/front. Format is 0XXXXXXX0YYYYYYY. */
   u16 dolby_voice_position;
   /* How much reverbation to apply to the Dolby mixed voice. 0 is none,
    * 0x7FFF is the maximum value. */
   s16 dolby_reverb_factor;

   /* The volume for the 0x50 samples being mixed will ramp between current
    * and target. After the ramping is done, the current value is updated (to
    * match target, usually). */
   s16 dolby_volume_current;
   s16 dolby_volume_target;

   /* If non zero, use positional audio mixing. Instead of using the channels
    * information, use the 4 Dolby related VPB fields defined above. */
   u16 use_dolby_volume;

   u16 unk_2D;
   u16 unk_2E;
   u16 unk_2F;

   /* Fractional part of the current sample position, in 0.12 format (all
    * decimal part, 0x0800 = 0.5). The 4 top bits are unused. */
   u16 current_pos_frac;

   u16 unk_31;

   /* Number of remaining decoded AFC samples in the VPB internal buffer (see
    * VPB[0x58]) that haven't been output yet. */
   u16 afc_remaining_decoded_samples;

   /* Value used as the constant sample value if VPB[6] (use_constant_sample)
    * is set. Reset to the last sample value after each round of resampling. */
   s16 constant_sample;

   /* Current position in the voice. Not needed for accelerator based voice
    * types since the accelerator exposes a streaming based interface, but DMA
    * based voice types (PCM16_FROM_MRAM for example) require it to know where
    * to seek in the MRAM buffer. */
   u16 current_position_h;
   u16 current_position_l;

   /* Number of samples that will be processed before the loop point of the
    * voice is reached. Maintained by the UCode and used by the game to
    * schedule some parameters updates. */
   u16 samples_before_loop;

   u16 unk_37;

   /* Current address used to stream samples for the ARAM sample source types. */
   u16 current_aram_addr_h;
   u16 current_aram_addr_l;

   /* Remaining number of samples to load before considering the voice
    * rendering complete and setting the done flag. Note that this is an
    * absolute value that does not take into account loops. If a loop of 100
    * samples is played 4 times, remaining_length will have decreased by 400. */
   u16 remaining_length_h;
   u16 remaining_length_l;

   /* Stores the last 4 resampled input samples after each frame, so that they
    * can be used for future linear interpolation. */
   s16 resample_buffer[4];

   s16 variable_fir_history[20];

   /* Biquad filter history. */
   s16 biquad_xn1;
   s16 biquad_xn2;
   s16 biquad_yn1;
   s16 biquad_yn2;

   /* Values from the last decoded AFC block. The last two values are
    * especially important since AFC decoding - as a variant of ADPCM -
    * requires the two latest sample values to be able to decode future
    * samples. */
   s16 afc_remaining_samples[0x10];

   /* Low-pass filter history. */
   s16 low_pass_yn1;
   s16 low_pass_xn1;

   u16 unk_6A_80[0x80 - 0x6A];

   u16 samples_source_type;

   /* If non zero, indicates that the sound should loop. */
   u16 is_looping;

   /* For AFC looping voices, the values of the last 2 samples before the
    * start of the loop, in order to be able to decode samples after looping. */
   s16 loop_yn1;
   s16 loop_yn2;

   /* Bits 0-4: the size of the variable FIR filter, which is not implemented; bit 5: whether the
    * biquad filter is on. */
   u16 filter_flags;

   /* If true, ramp down quickly to a volume of zero, and end the voice (by
    * setting VPB[1] done) when it reaches zero. */
   u16 end_requested;

   u16 unk_86;
   u16 unk_87;

   /* Base address used to download samples data after the loop point of the
    * voice has been reached. */
   u16 loop_address_h;
   u16 loop_address_l;

   /* Offset (in number of raw samples) of the start of the loop area in the
    * voice. Note: some sample sources only use the _h part of this.
    *
    * TODO: rename to length? confusion with remaining_length... */
   u16 loop_start_position_h;
   u16 loop_start_position_l;

   /* Base address used to download samples data before the loop point of the
    * voice has been reached. */
   u16 base_address_h;
   u16 base_address_l;

   u16 unk_8E;
   u16 unk_8F;

   u16 variable_fir_coeffs[20];

   /* Biquad filter coefficients. */
   s16 biquad_bn1;
   s16 biquad_bn2;
   s16 biquad_an1;
   s16 biquad_an2;

   /* Low-pass filter coefficient. */
   u16 low_pass_coeff;

   u16 padding[0xC0 - 0xA9];
} zelda_vpb_t;

typedef char zelda_vpb_size[sizeof(zelda_vpb_t) == VPB_WORDS * sizeof(u16) ? 1 : -1];
typedef char zelda_vpb_layout[offsetof(zelda_vpb_t, end_requested) == 0x85 * sizeof(u16) ? 1 : -1];

#define VPB_FILTER_BIQUAD 0x20

/* The 32-bit fields, which are of two words named _h and _l */
#define VPB_GET(vpb, field) (((u32)(vpb)->field##_h << 16) | (vpb)->field##_l)
#define VPB_SET(vpb, field, value) \
   do \
   { \
      const u32 vpb_value = (value); \
      (vpb)->field##_h    = (u16)(vpb_value >> 16); \
      (vpb)->field##_l    = (u16)vpb_value; \
   } while (0)

/* The last two samples decoded from AFC */
#define VPB_AFC_YN2(vpb) ((vpb)->afc_remaining_samples[0xE])
#define VPB_AFC_YN1(vpb) ((vpb)->afc_remaining_samples[0xF])

/* Where a voice's samples come from (samples_source_type) */
enum
{
   /* Simple square wave at 50% amplitude and frequency controlled via the
    * resampling ratio. */
   SRC_SQUARE_WAVE = 0,
   /* Simple saw wave at 100% amplitude and frequency controlled via the
    * resampling ratio. */
   SRC_SAW_WAVE = 1,
   /* Same "square" wave as SRC_SQUARE_WAVE but using a 0.25 duty cycle
    * instead of 0.5. */
   SRC_SQUARE_WAVE_25PCT = 3,
   /* Breaking the numerical ordering for these, but they are all related.
    * Simple pattern stored in the data downloaded by command 01. Playback
    * frequency is controlled by the resampling ratio. */
   SRC_CONST_PATTERN_0 = 7,
   SRC_CONST_PATTERN_0_VARIABLE_STEP = 10,
   SRC_CONST_PATTERN_1 = 4,
   SRC_CONST_PATTERN_2 = 11,
   SRC_CONST_PATTERN_3 = 12,
   /* Samples stored in ARAM at a rate of 16 samples/5 bytes, AFC encoded,
    * at an arbitrary sample rate (resampling is applied). */
   SRC_AFC_LQ_FROM_ARAM = 5,
   /* Samples stored in ARAM in PCM8 format, at an arbitrary sampling rate
    * (resampling is applied). */
   SRC_PCM8_FROM_ARAM = 8,
   /* Samples stored in ARAM at a rate of 16 samples/9 bytes, AFC encoded,
    * at an arbitrary sample rate (resampling is applied). */
   SRC_AFC_HQ_FROM_ARAM = 9,
   /* Samples stored in ARAM in PCM16 format, at an arbitrary sampling
    * rate (resampling is applied). */
   SRC_PCM16_FROM_ARAM = 16,
   /* Samples stored in MRAM at an arbitrary sample rate (resampling is
    * applied, unlike PCM16_FROM_MRAM_RAW). */
   SRC_PCM16_FROM_MRAM = 33
   /* TODO: 2, 6 */
};

static void vpb_move_words(u16 *words, u32 to, u32 from, u32 count)
{
   memcpy(words + to, words + from, count * sizeof(u16));
   memset(words + from, 0, count * sizeof(u16));
}

/* False when there is nothing to play; *vpb is not written then */
static bool zelda_fetch_vpb(zelda_ucode_t *zelda, u32 voice_id, zelda_vpb_t *vpb)
{
   const bool tiny      = (zelda->flags & TINY_VPB) != 0;
   const u32 count      = tiny ? TINY_VPB_WORDS : VPB_WORDS;
   u16 *const words     = (u16*)vpb;
   const u8 *const from = mem_get_pointer_for_range(zelda->base.memory,
         zelda->vpb_base_addr + voice_id * count * sizeof(u16), count * sizeof(u16));
   u32 i;

   /* A voice that is off, or done, is left where it is: the first two words say so. */
   if (!from || !common_read_be16(from) || common_read_be16(from + 2))
      return false;
   for (i = 0; i < count; i++)
      words[i] = common_read_be16(from + i * 2);

   if (tiny)
   {
      /* RO part of the VPB is from 0x40-0x80 instead of 0x80-0xC0. */
      vpb_move_words(words, 0x80, 0x40, 0x40);
      /* AFC decoded samples are offset by 0x28. */
      vpb_move_words(words, 0x58, 0x30, 0x10);
      /* Most things are offset by 0x18 because no Dolby mixing. */
      vpb_move_words(words, 0x30, 0x18, 0x18);
   }
   return true;
}

static void zelda_store_vpb(zelda_ucode_t *zelda, u32 voice_id, zelda_vpb_t *vpb)
{
   const bool tiny  = (zelda->flags & TINY_VPB) != 0;
   const u32 count  = tiny ? TINY_VPB_WORDS : VPB_WORDS;
   u16 *const words = (u16*)vpb;

   if (tiny)
   {
      vpb_move_words(words, 0x18, 0x30, 0x18);
      vpb_move_words(words, 0x30, 0x58, 0x10);
   }
   mem_copy_to_emu_swapped16(zelda->base.memory,
         zelda->vpb_base_addr + voice_id * count * sizeof(u16), words,
         (tiny ? TINY_VPB_WRITTEN_WORDS : VPB_WRITTEN_WORDS) * sizeof(u16));
}

/* ---- Mixing */

/* v >> shift rounded as the DSP rounds an accumulator to its middle word (mulmvz, movpz):
 * to nearest, ties to even */
static INLINE s64 round_as_dsp(s64 v, int shift)
{
   return (v + (((s64)1 << (shift - 1)) - 1) + ((v >> shift) & 1)) >> shift;
}

/* A sample by a signed 1.15 volume, rounded so and saturated */
static INLINE s32 mul_volume(s32 sample, s32 volume)
{
   const s32 product = sample * volume;
   const s32 rounded = (product + 0x3FFF + ((product >> 15) & 1)) >> 15;
   return rounded > 0x7FFF ? 0x7FFF : rounded; /* only -1 by -1 is over */
}

/* The buffer by a volume of @integer_bits integer bits */
static void apply_volume(s16 *buf, u16 volume, int integer_bits)
{
   u32 i;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      const s32 sample = ((s32)buf[i] * volume) >> (16 - integer_bits);
      buf[i] = (s16)(sample < -0x8000 ? -0x8000 : sample > 0x7FFF ? 0x7FFF : sample);
   }
}

/* Mixes two buffers together while applying a volume to one of them. The
 * volume, in 16.16, ramps up/down using the provided step value: what it is after is returned.
 *
 * Note: On a real GC, the stepping happens in 32 steps instead. But hey,
 * we can do better here with very low risk. Why not? :) */
static s32 add_buffers_with_ramp(s16 *dst, const s16 *src, s32 volume, s32 step)
{
   s16 volumes[FRAME_SAMPLES];
   u32 v = (u32)volume;
   u32 i;
   if (!volume && !step)
      return volume;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      volumes[i] = (s16)(v >> 16);
      v += (u32)step;
   }
   /* a loop of its own takes the 16-bit multiplies of vector units */
   for (i = 0; i < FRAME_SAMPLES; i++)
      dst[i] = (s16)(dst[i] + ((volumes[i] * src[i]) >> 16));
   return (s32)v;
}

/* Mixes a Dolby voice into a buffer as the UCode does: the volume, in 16.16, takes a 32nd
 * of the change asked for every two samples for the first 64 (the multiplies run one sample
 * ahead of the additions, so the first sample has a step of its own), then holds for the
 * last 16; each sample adds its product's top half to the buffer, saturated. */
static void add_buffers_with_dolby_volume(s16 *dst, const s16 *src, s16 volume, s16 delta)
{
   const s32 step = (s32)delta * (1 << 11);
   s64 v          = (s64)volume * 65536;
   u32 i;
   if (!volume && !delta)
      return;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      /* samples 1 and 2 at the first volume, 3 and 4 at the next, ... 63 and 64 at the 32nd;
       * the rest at the volume after the last step */
      if (i >= 3 && i <= 65 && (i & 1))
         v += step;
      dst[i] = (s16)dsp_saturate_s16(dst[i] + (((s32)(v >> 16) * src[i]) >> 16));
   }
}

/* Can process partial buffers. Volume is in signed 1.15 format: the DSP multiplies it as
 * signed, so 0xB820 is about -0.56 (the inverted surround leg), not 1.44. */
#define SURROUND_VOLUME ((s16)(0xB820 - 0x10000))
static void add_buffers_with_volume(s16 *dst, const s16 *src, u32 count, s16 volume)
{
   u32 i;
   for (i = 0; i < count; i++)
      dst[i] = (s16)(dst[i] + mul_volume(src[i], volume));
}

/* Maps a buffer "ID" (really, their address in the DSP DRAM...) to our
 * buffers. Returns NULL if no match is found. */
static s16 *buffer_for_id(zelda_ucode_t *zelda, u16 id)
{
   switch (id)
   {
   case 0x0D00:
      return zelda->buffers[BUF_FRONT_LEFT];
   case 0x0D60:
      return zelda->buffers[BUF_FRONT_RIGHT];
   case 0x0F40:
      return zelda->buffers[BUF_BACK_LEFT];
   case 0x0CA0:
      return zelda->buffers[BUF_BACK_RIGHT];
   case 0x0E80:
      return zelda->buffers[BUF_FRONT_LEFT_REVERB];
   case 0x0EE0:
      return zelda->buffers[BUF_FRONT_RIGHT_REVERB];
   case 0x0C00:
      return zelda->buffers[BUF_BACK_LEFT_REVERB];
   case 0x0C50:
      return zelda->buffers[BUF_BACK_RIGHT_REVERB];
   case 0x0DC0:
      return zelda->buffers[BUF_UNK0_REVERB];
   case 0x0E20:
      return zelda->buffers[BUF_UNK1_REVERB];
   case 0x09A0:
      return zelda->buffers[BUF_UNK0]; /* Used by the GC IPL as a reverb dest. */
   case 0x0FA0:
      return zelda->buffers[BUF_UNK1]; /* Used by the GC IPL as a mixing dest. */
   case 0x0B00:
      return zelda->buffers[BUF_UNK2]; /* Used by one game as a mixing dest. */
   default:
      return NULL;
   }
}

/* ---- Reverb: a parameter block, in emulated memory, of big endian words */

/* If zero, skip this reverb PB. */
#define RPB_ENABLED 0
/* Size of the circular buffer in MRAM, expressed in number of 0x50 samples
 * blocks (0xA0 bytes), and its base address */
#define RPB_CIRCULAR_BUFFER_SIZE 2
#define RPB_CIRCULAR_BUFFER_BASE 4
/* 2 destinations: a buffer's ID and a volume in 1.15 format each */
#define RPB_DEST 8
/* Coefficients for an 8-tap filter applied to each reverb buffer before
 * adding its data to the destination. */
#define RPB_FILTER_COEFFS 16
#define RPB_BYTES         32

/* Filters a frame at @buffer, with the 8 samples behind it, by the block's coefficients */
static void reverb_filter(s16 *buffer, const u8 *rpb)
{
   /* The sums take more than 32 bits, so the top and the low byte of the factors have one each */
   s16 high[8], low[8];
   u32 i, j;
   for (j = 0; j < 8; j++)
   {
      high[j] = (s8)rpb[RPB_FILTER_COEFFS + j * 2];
      low[j]  = rpb[RPB_FILTER_COEFFS + j * 2 + 1];
   }
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      s32 top = 0, rest = 0;
      s32 whole, sample;
      for (j = 0; j < 8; j++)
         top += buffer[i + j] * high[j];
      for (j = 0; j < 8; j++)
         rest += buffer[i + j] * low[j];
      /* the sum by 1.0, 0x8000, and what is left of it */
      top += rest >> 8;
      rest  = ((top & 0x7F) << 8) | (rest & 0xFF);
      whole = top >> 7;
      /* rounded as round_as_dsp does */
      sample    = whole + ((rest + 0x3FFF + (whole & 1)) >> 15);
      sample    = sample > 0x7FFF ? 0x7FFF : sample;
      buffer[i] = (s16)(sample < -0x8000 ? -0x8000 : sample);
   }
}

/* The reverb of a block from the circular buffer into its destinations, and its mixing buffer */
static void reverb_read(zelda_ucode_t *zelda, const u8 *rpb, u32 index, u32 ring_address)
{
   const u16 enabled = common_read_be16(rpb + RPB_ENABLED);
   s16 *const last8  = zelda->reverb_last8[index];
   /* 8 more samples because of the filter order. The first 8 samples
    * are the last 8 samples of the previous frame. */
   s16 buffer[8 + FRAME_SAMPLES];
   u32 i;

   memcpy(buffer, last8, 8 * sizeof(s16));
   /* what is not in emulated memory is silence */
   memset(buffer + 8, 0, FRAME_SAMPLES * sizeof(s16));
   mem_copy_from_emu_swapped16(
         zelda->base.memory, buffer + 8, ring_address, FRAME_SAMPLES * sizeof(s16));
   memcpy(last8, buffer + FRAME_SAMPLES, 8 * sizeof(s16));

   /* LSB set -> pre-filtering. */
   if (enabled & 1)
      reverb_filter(buffer, rpb);

   for (i = 0; i < 2; i++)
   {
      const u8 *const dest = rpb + RPB_DEST + i * 4;
      s16 *const target    = buffer_for_id(zelda, common_read_be16(dest));
      if (target)
         add_buffers_with_volume(
               target, buffer, FRAME_SAMPLES, (s16)common_read_be16(dest + 2));
   }

   /* bit 1 set -> post-filtering. */
   if (enabled & 2)
      reverb_filter(buffer, rpb);

   memcpy(zelda->buffers[s_reverb_buffers[index]], buffer, FRAME_SAMPLES * sizeof(s16));
}

/* Applies the reverb effect to Dolby mixed voices based on a set of
 * per-buffer parameters. Is called twice: once before frame rendering and
 * once after. */
static void zelda_apply_reverb(zelda_ucode_t *zelda, bool post_rendering)
{
   u32 i;
   if (!zelda->reverb_pb_base_addr)
      return;

   for (i = 0; i < NUM_REVERB_PBS; i++)
   {
      const u8 *const rpb = mem_get_pointer_for_range(
            zelda->base.memory, zelda->reverb_pb_base_addr + i * RPB_BYTES, RPB_BYTES);
      u32 ring_address;
      u16 ring_size;

      if (!rpb || !common_read_be16(rpb + RPB_ENABLED))
         continue;
      ring_size    = common_read_be16(rpb + RPB_CIRCULAR_BUFFER_SIZE);
      ring_address = common_read_be32(rpb + RPB_CIRCULAR_BUFFER_BASE) +
            zelda->reverb_pb_frames_count[i] * FRAME_SAMPLES * sizeof(s16);

      if (!post_rendering)
         reverb_read(zelda, rpb, i, ring_address);
      else
      {
         mem_copy_to_emu_swapped16(zelda->base.memory, ring_address,
               zelda->buffers[s_reverb_buffers[i]], FRAME_SAMPLES * sizeof(s16));
         /* a ring of no frames stays on its first frame instead of dividing by zero */
         zelda->reverb_pb_frames_count[i] =
               ring_size ? (zelda->reverb_pb_frames_count[i] + 1) % ring_size : 0;
      }
   }
}

/* ---- The samples of a voice */

/* Samples or blocks in ARAM, or in what replaces it on the Wii: lent, NULL where they are not all
 * there */
static const u8 *zelda_lend_aram(zelda_ucode_t *zelda, u32 offset, u32 size)
{
   const dsp_interface_t *const dsp = zelda->base.mail_handler->dsp;
   if (core_system_is_wii())
      return mem_get_pointer_for_range(zelda->base.memory, zelda->aram_base_addr + offset, size);
   if (offset >= dsp->aram.size || size > dsp->aram.size - offset)
      return NULL;
   return dsp->aram.ptr + offset;
}

/* Raw samples (pre-resampling) that need to be generated to result in 0x50
 * post-resampling input samples. */
static u32 needed_raw_samples(const zelda_vpb_t *vpb)
{
   /* Both of these are 4.12 fixed point, so shift by 12 to get the int part. */
   return (vpb->current_pos_frac + (u32)FRAME_SAMPLES * vpb->resampling_ratio) >> 12;
}

/* The most of them, with a position that has more than a fraction, of which AFC may decode up to
 * 15 more to fill its last block */
#define MAX_RAW_SAMPLES (((0xFFFF + FRAME_SAMPLES * 0xFFFF) >> 12) + 15)

/* PCM encoded samples from ARAM, of 8 or 16 bits. Handles looping and other
 * parameters appropriately. */
static void zelda_read_pcm(
      zelda_ucode_t *zelda, s16 *dst, zelda_vpb_t *vpb, u32 requested, u32 sample_size)
{
   if (vpb->done)
   {
      memset(dst, 0, requested * sizeof(s16));
      return;
   }

   if (vpb->reset_vpb)
   {
      VPB_SET(vpb, remaining_length,
            VPB_GET(vpb, loop_start_position) - VPB_GET(vpb, current_position));
      VPB_SET(vpb, current_aram_addr,
            VPB_GET(vpb, base_address) + VPB_GET(vpb, current_position) * sample_size);
   }

   vpb->end_reached = false;
   while (requested)
   {
      u32 remaining = VPB_GET(vpb, remaining_length);
      const u8 *src;
      u32 count;
      u32 i;

      if (vpb->end_reached)
      {
         vpb->end_reached = false;
         remaining = VPB_GET(vpb, loop_start_position) - VPB_GET(vpb, loop_address);
         /* a loop of no samples would go round forever */
         if (!vpb->is_looping || !remaining)
         {
            memset(dst, 0, requested * sizeof(s16));
            vpb->done = true;
            return;
         }
         VPB_SET(vpb, current_position, VPB_GET(vpb, loop_address));
         VPB_SET(vpb, current_aram_addr,
               VPB_GET(vpb, base_address) + VPB_GET(vpb, current_position) * sample_size);
      }

      count = MIN(remaining, requested);
      src   = zelda_lend_aram(zelda, VPB_GET(vpb, current_aram_addr), count * sample_size);
      /* samples that are not in ARAM or emulated memory play as silence, the voice going on */
      if (!src)
         memset(dst, 0, count * sizeof(s16));
      else if (sample_size == 1)
      {
         for (i = 0; i < count; i++)
            dst[i] = (s16)(u16)(src[i] << 8);
      }
      else
      {
         for (i = 0; i < count; i++)
            dst[i] = (s16)common_read_be16(src + i * 2);
      }

      dst += count;
      requested -= count;
      VPB_SET(vpb, remaining_length, remaining - count);
      VPB_SET(vpb, current_aram_addr, VPB_GET(vpb, current_aram_addr) + count * sample_size);
      if (remaining == count)
         vpb->end_reached = true;
   }
}

/* Blocks of 16 samples each: a byte of parameters, then 4 bits a sample (HQ) or 2 (LQ). The number
 * of the source is that of the bytes of a block. */
static void zelda_decode_afc(zelda_ucode_t *zelda, zelda_vpb_t *vpb, s16 *dst, u32 blocks)
{
   const u32 address = VPB_GET(vpb, current_aram_addr);
   const u32 size    = blocks * vpb->samples_source_type;
   const u32 bits    = vpb->samples_source_type == SRC_AFC_HQ_FROM_ARAM ? 4 : 2;
   const u32 mask    = bits == 4 ? 0xF0000000 : 0xC0000000;
   const u8 *src     = zelda_lend_aram(zelda, address, size);
   s32 yn1, yn2;

   VPB_SET(vpb, current_aram_addr, address + size);

   /* blocks that are not in ARAM or emulated memory play as silence, 16 samples each, the
    * decoder's history kept */
   if (!src)
   {
      memset(dst, 0, blocks * 16 * sizeof(s16));
      return;
   }

   yn1 = VPB_AFC_YN1(vpb);
   yn2 = VPB_AFC_YN2(vpb);
   for (; blocks; blocks--)
   {
      const s32 delta         = (s16)(u16)(1u << (*src >> 4));
      const s16 *const coeffs = &zelda->afc_coeffs[(*src & 0xF) * 2];
      const s16 *const end    = dst + 16;
      src++;
      while (dst != end)
      {
         /* 8 samples of 4 bits or 16 of 2, the first at the top */
         u32 word = common_read_be32(src);
         u32 left = 32 / bits;
         src += 4;
         for (; left; left--)
         {
            const s32 nibble = (s32)(word & mask) >> 17;
            const s64 sample =
                  (s64)delta * nibble + (s64)yn1 * coeffs[0] + (s64)yn2 * coeffs[1];
            word <<= bits;
            yn2    = yn1;
            yn1    = dsp_saturate_s16(sample >> 11);
            *dst++ = (s16)yn1;
         }
      }
   }
   VPB_AFC_YN2(vpb) = (s16)yn2;
   VPB_AFC_YN1(vpb) = (s16)yn1;
}

/* AFC encoded samples from ARAM, decoded. Handles looping and other parameters appropriately. May
 * write up to 15 samples past those requested. */
static void zelda_read_afc(zelda_ucode_t *zelda, s16 *dst, zelda_vpb_t *vpb, u32 requested)
{
   if (vpb->reset_vpb)
   {
      VPB_AFC_YN1(vpb)                   = 0;
      VPB_AFC_YN2(vpb)                   = 0;
      vpb->afc_remaining_decoded_samples = 0;
      VPB_SET(vpb, remaining_length, VPB_GET(vpb, loop_start_position));
      VPB_SET(vpb, current_aram_addr, VPB_GET(vpb, base_address));
   }

   if (vpb->done)
   {
      memset(dst, 0, requested * sizeof(s16));
      return;
   }

   if (vpb->afc_remaining_decoded_samples > 0x10)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "afc_remaining_decoded_samples > 0x10");
      vpb->afc_remaining_decoded_samples = 0x10;
   }

   /* Try several things until we have output enough samples. */
   for (;;)
   {
      s16 *const cache  = vpb->afc_remaining_samples;
      const u32 cached  = vpb->afc_remaining_decoded_samples;
      const u32 count   = MIN(cached, requested);
      u32 remaining     = VPB_GET(vpb, remaining_length);
      const u32 loop_at = VPB_GET(vpb, loop_address);
      const u32 loop_end = VPB_GET(vpb, loop_start_position);
      u32 i;

      /* Try to push currently cached/already decoded samples. */
      memcpy(dst, cache + 0x10 - cached, count * sizeof(s16));
      vpb->afc_remaining_decoded_samples = (u16)(cached - count);
      dst += count;
      requested -= count;
      if (requested == 0)
         return;

      if (requested <= remaining)
      {
         const u32 blocks  = (requested + 0xF) >> 4;
         const u32 decoded = blocks << 4;

         vpb->afc_remaining_decoded_samples = (u16)(MIN(decoded, remaining) - requested);
         remaining -= MIN(decoded, remaining);
         VPB_SET(vpb, remaining_length, remaining);
         zelda_decode_afc(zelda, vpb, dst, blocks);

         if (vpb->afc_remaining_decoded_samples)
         {
            memcpy(cache, dst + decoded - 0x10, 0x10 * sizeof(s16));
            if (!remaining && loop_end)
            {
               /* Adjust remaining samples to account for the future loop iteration: those before
                * the end go to the end of the cache. */
               const u32 last = (loop_end + 0xF) & 0xF;
               for (i = 0; i < vpb->afc_remaining_decoded_samples && i <= last; i++)
                  cache[0xF - i] = cache[last - i];
            }
         }
         return;
      }

      /* More samples asked than available. Either complete the sound, or
       * start looping. */
      if (remaining)
      {
         zelda_decode_afc(zelda, vpb, dst, (remaining + 0xF) >> 4);
         dst += remaining;
         requested -= remaining;
      }
      if (!vpb->is_looping)
      {
         vpb->done = true;
         memset(dst, 0, requested * sizeof(s16));
         return;
      }

      /* We need to loop. Compute the new position, decode a block,
       * and loop back to the beginning of the download logic. */
      VPB_SET(vpb, current_aram_addr,
            VPB_GET(vpb, base_address) + (loop_at >> 4) * vpb->samples_source_type);
      VPB_AFC_YN2(vpb) = vpb->loop_yn2;
      VPB_AFC_YN1(vpb) = vpb->loop_yn1;
      zelda_decode_afc(zelda, vpb, cache, 1);

      /* Realign and recompute the number of internally cached
       * samples and the current position. */
      vpb->afc_remaining_decoded_samples = (u16)(0x10 - (loop_at & 0xF));
      VPB_SET(vpb, remaining_length, loop_end - vpb->afc_remaining_decoded_samples - loop_at);
   }
}

/* Samples of 16 bits from MRAM; what is not there is silence */
static void zelda_read_mram_samples(zelda_ucode_t *zelda, s16 *dst, u32 address, u32 count)
{
   if (!count)
      return;
   memset(dst, 0, count * sizeof(s16));
   mem_copy_from_emu_swapped16(zelda->base.memory, dst, address, count * sizeof(s16));
}

/* Raw samples from MRAM while handling appropriate length / looping
 * behavior. */
static void zelda_read_raw(zelda_ucode_t *zelda, s16 *dst, zelda_vpb_t *vpb, u32 requested)
{
   const u32 address = VPB_GET(vpb, base_address) + vpb->current_position_h * sizeof(u16);
   const u32 remaining = VPB_GET(vpb, remaining_length);

   if (requested > remaining)
   {
      u32 i;
      zelda_read_mram_samples(zelda, dst, address, remaining);
      /* the rest of the request holds the last sample, after the ones read */
      for (i = remaining; i < requested; i++)
         dst[i] = remaining ? dst[remaining - 1] : 0;

      vpb->current_position_h = (u16)(vpb->current_position_h + remaining);
      VPB_SET(vpb, remaining_length, 0);
      vpb->done = true;
      return;
   }

   VPB_SET(vpb, remaining_length, remaining - requested);
   vpb->samples_before_loop = (u16)(vpb->loop_start_position_h - vpb->current_position_h);
   if (requested <= vpb->samples_before_loop)
   {
      zelda_read_mram_samples(zelda, dst, address, requested);
      vpb->current_position_h = (u16)(vpb->current_position_h + requested);
   }
   else
   {
      const u32 before = vpb->samples_before_loop;
      zelda_read_mram_samples(zelda, dst, address, before);
      VPB_SET(vpb, base_address, VPB_GET(vpb, loop_address));
      vpb->current_position_h = (u16)(requested - before);
      zelda_read_mram_samples(
            zelda, dst + before, VPB_GET(vpb, loop_address), requested - before);
   }
}

/* The sum of four products of 16-bit numbers, which takes 33 bits */
static INLINE s64 sum_of_products_4(const s16 *a, const s16 *b)
{
#if defined(_M_X86_64)
   /* Each pair's sum is from -2^31 + 2^16 to 2^31: one less, it fits in 32 bits. */
   const __m128i pairs =
         _mm_madd_epi16(_mm_loadl_epi64((const __m128i*)a), _mm_loadl_epi64((const __m128i*)b));
   const s64 both = _mm_cvtsi128_si64(_mm_add_epi32(pairs, _mm_set1_epi32(-1)));
   return (s64)(s32)both + (both >> 32) + 2;
#elif defined(_M_ARM_64)
   return vaddlvq_s32(vmull_s16(vld1_s16(a), vld1_s16(b)));
#else
   s64 sum = 0;
   int i;
   for (i = 0; i < 4; i++)
      sum += (s64)a[i] * b[i];
   return sum;
#endif
}

/* Resamples raw samples to 0x50 input samples, using the resampling ratio
 * and current position information from the VPB. */
static void zelda_resample(zelda_ucode_t *zelda, zelda_vpb_t *vpb, const s16 *src, s16 *dst)
{
   /* Both in 20.12 format. */
   const u32 ratio = vpb->resampling_ratio;
   u32 pos         = vpb->current_pos_frac;
   u32 i;

   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      /* If the resampling ratio is more than 4:1, interpolation is not worth it. */
      if ((ratio >> 12) >= 4)
      {
         pos += ratio;
         dst[i] = src[pos >> 12];
      }
      else
      {
         /* We have 0x40 * 4 coeffs that need to be selected based on the
          * most significant bits of the fractional part of the position. 12
          * bits >> 6 = 6 bits = 0x40. Multiply by 4 since there are 4
          * consecutive coeffs. */
         const s16 *const coeffs = &zelda->resampling_coeffs[((pos & 0xFFF) >> 6) * 4];
         dst[i] = (s16)dsp_saturate_s16(
               round_as_dsp(2 * sum_of_products_4(coeffs, &src[pos >> 12]), 16));
         pos += ratio;
      }
   }

   memcpy(vpb->resample_buffer, src + (pos >> 12), sizeof(vpb->resample_buffer));
   vpb->constant_sample  = dst[FRAME_SAMPLES - 1];
   vpb->current_pos_frac = pos & 0xFFF;
}

static void zelda_square_wave(s16 *dst, zelda_vpb_t *vpb)
{
   const u32 shift = vpb->samples_source_type == SRC_SQUARE_WAVE ? 1 : 2;
   const u32 mask  = (1 << shift) - 1;
   const u32 ratio = (u32)vpb->resampling_ratio << (shift - 1);
   u32 pos         = (u32)vpb->current_pos_frac << shift;
   u32 i;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      dst[i] = ((pos >> 16) & mask) ? -0x4000 : 0x4000;
      pos += ratio;
   }
   vpb->current_pos_frac = (u16)(pos >> shift);
}

static void zelda_saw_wave(s16 *dst, zelda_vpb_t *vpb)
{
   u32 pos = vpb->current_pos_frac;
   u32 i;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      dst[i] = (s16)(u16)pos;
      pos += vpb->resampling_ratio >> 1;
   }
   vpb->current_pos_frac = (u16)pos;
}

static void zelda_const_pattern(zelda_ucode_t *zelda, s16 *dst, zelda_vpb_t *vpb, u32 index)
{
   const s16 *const pattern = zelda->const_patterns + index * 0x40;
   const s16 *const back    = zelda->buffers[BUF_BACK_RIGHT];
   const bool variable_step = vpb->samples_source_type == SRC_CONST_PATTERN_0_VARIABLE_STEP;
   u32 pos                  = (u32)vpb->current_pos_frac << 6; /* log2(0x40) */
   /* FIXME: ucode 24B22038 shifts by 6 (?) */
   const u32 step = (u32)vpb->resampling_ratio << 5;
   u32 i;

   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      dst[i] = pattern[pos >> 16];
      pos    = (pos + step) & ((0x40 << 16) - 1);
      if (variable_step)
         pos = ((pos << 10) + (u32)(back[i] * vpb->resampling_ratio)) >> 10;
   }
   vpb->current_pos_frac = (u16)(pos >> 6);
}

/* Fills up a buffer with the input samples for a voice, represented by its
 * VPB. */
static void zelda_load_input_samples(zelda_ucode_t *zelda, s16 *buffer, zelda_vpb_t *vpb)
{
   /* Input data pre-resampling, after the last four samples from the previous frame. */
   s16 raw[4 + MAX_RAW_SAMPLES];
   u32 i;

   if (vpb->use_constant_sample)
   {
      for (i = 0; i < FRAME_SAMPLES; i++)
         buffer[i] = vpb->constant_sample;
      return;
   }

   memcpy(raw, vpb->resample_buffer, 4 * sizeof(s16));
   switch (vpb->samples_source_type)
   {
   case SRC_SQUARE_WAVE:
   case SRC_SQUARE_WAVE_25PCT:
      zelda_square_wave(buffer, vpb);
      return;
   case SRC_SAW_WAVE:
      zelda_saw_wave(buffer, vpb);
      return;
   case SRC_CONST_PATTERN_0:
   case SRC_CONST_PATTERN_0_VARIABLE_STEP:
      zelda_const_pattern(zelda, buffer, vpb, 0);
      return;
   case SRC_CONST_PATTERN_1:
      zelda_const_pattern(zelda, buffer, vpb, 1);
      return;
   case SRC_CONST_PATTERN_2:
      zelda_const_pattern(zelda, buffer, vpb, 2);
      return;
   case SRC_CONST_PATTERN_3:
      zelda_const_pattern(zelda, buffer, vpb, 3);
      return;

   case SRC_PCM8_FROM_ARAM:
      zelda_read_pcm(zelda, raw + 4, vpb, needed_raw_samples(vpb), 1);
      break;
   case SRC_PCM16_FROM_ARAM:
      zelda_read_pcm(zelda, raw + 4, vpb, needed_raw_samples(vpb), 2);
      break;
   case SRC_AFC_HQ_FROM_ARAM:
   case SRC_AFC_LQ_FROM_ARAM:
      zelda_read_afc(zelda, raw + 4, vpb, needed_raw_samples(vpb));
      break;
   case SRC_PCM16_FROM_MRAM:
      zelda_read_raw(zelda, raw + 4, vpb, needed_raw_samples(vpb));
      break;

   default:
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Using an unknown/unimplemented sample source: %04x",
            (unsigned)vpb->samples_source_type);
      memset(buffer, 0, FRAME_SAMPLES * sizeof(s16));
      return;
   }
   zelda_resample(zelda, vpb, raw, buffer);
}

/* ---- The voices */

static void zelda_low_pass_filter(s16 *buf, zelda_vpb_t *vpb)
{
   s32 yn1 = vpb->reset_vpb ? 0 : vpb->low_pass_yn1;
   s32 xn1 = vpb->reset_vpb ? 0 : vpb->low_pass_xn1;
   u32 i;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      const s32 xn0 = buf[i];
      /* 9.7 format I think. */
      yn1    = dsp_saturate_s16((((s64)(xn0 - xn1) * vpb->low_pass_coeff) >> 7) + yn1);
      buf[i] = (s16)yn1;
      xn1    = xn0;
   }
   vpb->low_pass_yn1 = (s16)yn1;
   vpb->low_pass_xn1 = (s16)xn1;
}

static void zelda_biquad_filter(s16 *buf, zelda_vpb_t *vpb)
{
   s32 xn1 = vpb->biquad_xn1;
   s32 xn2 = vpb->biquad_xn2;
   s32 yn1 = vpb->biquad_yn1;
   s32 yn2 = vpb->biquad_yn2;
   u32 i;
   for (i = 0; i < FRAME_SAMPLES; i++)
   {
      const s64 sum = (s64)vpb->biquad_bn1 * xn1 + (s64)vpb->biquad_bn2 * xn2 +
            (s64)vpb->biquad_an1 * yn1 + (s64)vpb->biquad_an2 * yn2;
      xn2    = xn1;
      xn1    = buf[i];
      yn2    = yn1;
      yn1    = dsp_saturate_s16(sum >> 15);
      buf[i] = (s16)yn1;
   }
   vpb->biquad_xn1 = (s16)xn1;
   vpb->biquad_xn2 = (s16)xn2;
   vpb->biquad_yn1 = (s16)yn1;
   vpb->biquad_yn2 = (s16)yn2;
}

/* Mixes a voice by where it is around the listener */
static void zelda_mix_dolby_voice(zelda_ucode_t *zelda, const s16 *samples, zelda_vpb_t *vpb)
{
   /* by quadrant: its buffer, and that for the reverb */
   static const u8 targets[4]        = {
         BUF_FRONT_LEFT, BUF_BACK_LEFT, BUF_FRONT_RIGHT, BUF_BACK_RIGHT};
   static const u8 reverb_targets[4] = {BUF_FRONT_LEFT_REVERB, BUF_BACK_LEFT_REVERB,
         BUF_FRONT_RIGHT_REVERB, BUF_BACK_RIGHT_REVERB};
   const u32 x     = (vpb->dolby_voice_position >> 8) & 0x7F;
   const u32 y     = vpb->dolby_voice_position & 0x7F;
   const int shift = (zelda->flags & MAKE_DOLBY_LOUDER) ? 15 : 16;
   /* left and right, front and back: each of these volumes is in 1.15 fixed format. */
   s32 side[2], depth[2];
   s32 reverb_master;
   s16 delta;
   u32 i;

   if (vpb->end_requested)
   {
      vpb->dolby_volume_target = vpb->dolby_volume_current / 2;
      if (vpb->dolby_volume_target == 0)
         vpb->done = true;
   }

   side[0]  = zelda->sine_table[x ^ 0x7F];
   side[1]  = zelda->sine_table[x];
   depth[0] = zelda->sine_table[y ^ 0x7F];
   depth[1] = zelda->sine_table[y];

   /* The volume delta to match the difference between current and target volume. */
   delta = (s16)(vpb->dolby_volume_target - vpb->dolby_volume_current);
   /* The deltas of the reverb take its factor alone. */
   reverb_master = vpb->dolby_reverb_factor;
   if (zelda->flags & DOLBY_REVERB_TIMES_MASTER)
      reverb_master = (s16)((vpb->dolby_volume_current * vpb->dolby_reverb_factor) >> 15);

   for (i = 0; i < 8; i++)
   {
      const u32 quadrant   = i & 3;
      const s16 position   = (s16)((side[quadrant >> 1] * depth[quadrant & 1]) >> shift);
      s16 volume_delta     = (s16)(((u16)position * delta) >> shift);
      s16 volume           = (s16)((position * vpb->dolby_volume_current) >> shift);
      s16 *target          = zelda->buffers[targets[quadrant]];
      if (i >= 4)
      {
         volume_delta = (s16)((volume_delta * vpb->dolby_reverb_factor) >> shift);
         volume       = (s16)((volume * reverb_master) >> shift);
         target       = zelda->buffers[reverb_targets[quadrant]];
      }
      if (zelda->flags & DOLBY_VOLUME_IN_32_STEPS)
         add_buffers_with_dolby_volume(target, samples, volume, volume_delta);
      else
         add_buffers_with_ramp(target, samples, volume * 0x10000,
               volume_delta * 0x10000 / FRAME_SAMPLES);
   }
   vpb->dolby_volume_current = vpb->dolby_volume_target;
}

/* Mixes a voice to the channels it names */
static void zelda_mix_channels(zelda_ucode_t *zelda, const s16 *samples, zelda_vpb_t *vpb)
{
   const u32 num_channels = (zelda->flags & FOUR_MIXING_DESTS) ? 4 : 6;
   u32 i;

   /* TODO: Store input samples if requested by the VPB. */

   if (vpb->end_requested)
   {
      bool all_mute = true;
      for (i = 0; i < num_channels; i++)
      {
         vpb->channels[i].target_volume = vpb->channels[i].current_volume / 2;
         all_mute                       = all_mute && vpb->channels[i].target_volume == 0;
      }
      if (all_mute)
         vpb->done = true;
   }

   for (i = 0; i < num_channels; i++)
   {
      const s16 current = vpb->channels[i].current_volume;
      s16 delta         = vpb->channels[i].target_volume;
      s16 *target;
      s32 step;

      /* Some UCode versions provide the delta directly instead of
       * providing a target volume. */
      if (!(zelda->flags & VOLUME_EXPLICIT_STEP))
         delta = (s16)(delta - current);
      step = delta * 0x10000 / FRAME_SAMPLES; /* In 1.31 format. */

      /* TODO: The last value of each channel structure is used to
       * determine whether a channel should be skipped or not. Not
       * implemented yet. */
      if (!current && !step)
         continue;
      target = buffer_for_id(zelda, vpb->channels[i].id);
      if (target)
         vpb->channels[i].current_volume =
               (s16)(add_buffers_with_ramp(target, samples, current * 0x10000, step) >> 16);
   }
}

static void zelda_add_voice(zelda_ucode_t *zelda, u32 voice_id)
{
   s16 samples[FRAME_SAMPLES];
   zelda_vpb_t vpb;
   if (!zelda_fetch_vpb(zelda, voice_id, &vpb))
      return;

   zelda_load_input_samples(zelda, samples, &vpb);
   if (vpb.low_pass_coeff != 0)
      zelda_low_pass_filter(samples, &vpb);
   if ((vpb.filter_flags & VPB_FILTER_BIQUAD) && (vpb.biquad_an2 != 0 || vpb.biquad_an1 != 0 ||
                                                       vpb.biquad_bn2 != 0 ||
                                                       vpb.biquad_bn1 != 0x7FFF))
      zelda_biquad_filter(samples, &vpb);

   if (vpb.use_dolby_volume)
      zelda_mix_dolby_voice(zelda, samples, &vpb);
   else
      zelda_mix_channels(zelda, samples, &vpb);

   /* By then the VPB has been reset, unless we're in the "constant sample" /
    * silence mode. */
   if (!vpb.use_constant_sample)
      vpb.reset_vpb = false;
   zelda_store_vpb(zelda, voice_id, &vpb);
}

/* ---- The frames */

static void zelda_prepare_patterns(zelda_ucode_t *zelda)
{
   /* Patterns 2/3 - they are not constant unlike 0/1. The arithmetic is of 32 bits, wrapping. */
   s16 *const pattern2 = zelda->const_patterns + 2 * 0x40;
   s16 *const pattern3 = zelda->const_patterns + 3 * 0x40;
   s32 yn2             = pattern2[0x40 - 2];
   s32 yn1             = pattern2[0x40 - 1];
   s16 acc, step;
   u32 v;
   s32 i;

   for (i = 0; i < 0x40; i += 2)
   {
      v           = (u32)(yn2 * yn1) - ((u32)pattern2[i] << 16);
      yn2         = yn1;
      yn1         = pattern2[i];
      pattern2[i] = (s16)(v >> 16);

      v               = 2 * ((u32)(yn2 * yn1) + ((u32)pattern2[i + 1] << 16));
      yn2             = yn1;
      yn1             = pattern2[i + 1];
      pattern2[i + 1] = (s16)(v >> 16);
   }

   yn2  = pattern3[0x40 - 2];
   yn1  = pattern3[0x40 - 1];
   acc  = (s16)yn1;
   v    = (u32)(yn1 * yn2) + ((u32)yn2 << 16) + (u32)yn1;
   step = (s16)(pattern3[0] + (s16)(v >> 16));
   step = (step & 0x1FF) | 0x2000;
   for (i = 0; i < 0x40; i++)
      pattern3[i] = (s16)(acc + (i + 1) * step);
}

static void zelda_prepare_frame(zelda_ucode_t *zelda)
{
   s16(*const buf)[FRAME_SAMPLES] = zelda->buffers;
   u32 i;

   if (zelda->prepared)
      return;

   if (zelda->flags & BACK_MIXED_INTO_FRONT)
   {
      /* the back left buffer, the surround side, is folded into the front with the right leg
       * inverted; the second half of back right into the first half of the front, the other
       * way round */
      for (i = 0; i < FRAME_SAMPLES; i++)
      {
         buf[BUF_FRONT_LEFT][i]  = (s16)mul_volume(buf[BUF_BACK_LEFT][i], 0x7FFF);
         buf[BUF_FRONT_RIGHT][i] = (s16)mul_volume(buf[BUF_BACK_LEFT][i], SURROUND_VOLUME);
      }
      add_buffers_with_volume(
            buf[BUF_FRONT_LEFT], buf[BUF_BACK_RIGHT] + 0x28, 0x28, SURROUND_VOLUME);
      add_buffers_with_volume(buf[BUF_FRONT_RIGHT], buf[BUF_BACK_RIGHT] + 0x28, 0x28, 0x7FFF);
      memset(buf[BUF_BACK_LEFT], 0, sizeof(buf[0]));
      memset(buf[BUF_BACK_RIGHT], 0, sizeof(buf[0]));
      memset(buf[BUF_UNK0], 0, sizeof(buf[0]));
      memset(buf[BUF_UNK1], 0, sizeof(buf[0]));
   }
   else
   {
      memset(buf[BUF_FRONT_LEFT], 0, sizeof(buf[0]));
      memset(buf[BUF_FRONT_RIGHT], 0, sizeof(buf[0]));

      apply_volume(buf[BUF_BACK_LEFT], 0x6784, 1);
      apply_volume(buf[BUF_BACK_RIGHT], 0x6784, 1);

      /* TODO: Back left and back right should have a filter applied to them,
       * then get mixed into front left and front right. In practice, TWW never
       * uses this AFAICT. */
   }

   /* Add reverb data from previous frame. */
   zelda_apply_reverb(zelda, false);
   add_buffers_with_volume(
         buf[BUF_FRONT_LEFT_REVERB], buf[BUF_BACK_LEFT_REVERB], FRAME_SAMPLES, 0x7FFF);
   add_buffers_with_volume(
         buf[BUF_FRONT_RIGHT_REVERB], buf[BUF_BACK_LEFT_REVERB], FRAME_SAMPLES, SURROUND_VOLUME);
   add_buffers_with_volume(
         buf[BUF_FRONT_LEFT_REVERB], buf[BUF_BACK_RIGHT_REVERB] + 0x28, 0x28, SURROUND_VOLUME);
   add_buffers_with_volume(
         buf[BUF_FRONT_RIGHT_REVERB], buf[BUF_BACK_RIGHT_REVERB] + 0x28, 0x28, 0x7FFF);
   memset(buf[BUF_BACK_LEFT_REVERB], 0, sizeof(buf[0]));
   memset(buf[BUF_BACK_RIGHT_REVERB], 0, sizeof(buf[0]));

   zelda_prepare_patterns(zelda);
   zelda->prepared = true;
}

static void zelda_finalize_frame(zelda_ucode_t *zelda)
{
   s16(*const buf)[FRAME_SAMPLES] = zelda->buffers;

   /* TODO: Dolby mixing. */
   apply_volume(buf[BUF_FRONT_LEFT], zelda->output_volume, 4);
   apply_volume(buf[BUF_FRONT_RIGHT], zelda->output_volume, 4);
   mem_copy_to_emu_swapped16(
         zelda->base.memory, zelda->output_lbuf_addr, buf[BUF_FRONT_LEFT], sizeof(buf[0]));
   mem_copy_to_emu_swapped16(
         zelda->base.memory, zelda->output_rbuf_addr, buf[BUF_FRONT_RIGHT], sizeof(buf[0]));
   zelda->output_lbuf_addr += sizeof(buf[0]);
   zelda->output_rbuf_addr += sizeof(buf[0]);

   /* TODO: Some more Dolby mixing. */
   zelda_apply_reverb(zelda, true);
   zelda->prepared = false;
}

/* ---- The rendering, between the mails that let voices through */

static void zelda_log(int level, const char *what, u32 value)
{
   common_log(level, COMMON_LOG_DSPHLE, __FILE__, __LINE__, "%s: %08x", what, (unsigned)value);
}

static void zelda_alert(const char *what, u32 value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s: %08x", what, (unsigned)value);
}

/* The command with @sync in its mail is done */
static void zelda_ack_command(zelda_ucode_t *zelda, u16 sync)
{
   dsp_mail_handler_t *const mail_handler = zelda->base.mail_handler;
   if (zelda->flags & LIGHT_PROTOCOL)
   {
      /* The light protocol uses the address of the command handler in the
       * DSP code instead of the command id... go figure.
       * FIXME: LLE returns a different value */
      dsp_mail_push(mail_handler, 0x80000000 | (2 * ((sync >> 8) & 0x7F) + 0x62), false, 0);
   }
   else
   {
      dsp_mail_push(mail_handler, DSP_SYNC, true, 0);
      dsp_mail_push(mail_handler, 0xF3550000 | sync, false, 0);
   }
}

static bool zelda_is_rendering(const zelda_ucode_t *zelda)
{
   return zelda->rendering_curr_frame != zelda->rendering_requested_frames;
}

static void zelda_render_audio(zelda_ucode_t *zelda)
{
   if (!zelda_is_rendering(zelda))
   {
      zelda_log(COMMON_LOG_LWARNING,
            "Trying to render audio while no rendering should be happening",
            zelda->rendering_curr_frame);
      return;
   }

   while (zelda->rendering_curr_frame < zelda->rendering_requested_frames)
   {
      /* TODO: Find out the actual hardware behavior for more voices than there are flags */
      const u32 voices = MIN(zelda->rendering_voices_per_frame, SYNC_FLAGS << 4);

      if (zelda->rendering_curr_voice == 0)
         zelda_prepare_frame(zelda);

      for (; zelda->rendering_curr_voice < voices; zelda->rendering_curr_voice++)
      {
         const u32 voice = zelda->rendering_curr_voice;
         /* If we are not meant to render this voice yet, go back to message
          * processing. */
         if (voice >= zelda->sync_max_voice_id)
            return;
         /* Test the sync flag for this voice, skip it if not set. */
         if (zelda->sync_voice_skip_flags[voice >> 4] & (0x8000 >> (voice & 0xF)))
            zelda_add_voice(zelda, voice);
      }

      if (!(zelda->flags & LIGHT_PROTOCOL))
         zelda_ack_command(zelda, (u16)(0xFF00 | zelda->rendering_curr_frame));

      zelda_finalize_frame(zelda);

      zelda->rendering_curr_voice = 0;
      zelda->sync_max_voice_id    = 0;
      zelda->rendering_curr_frame++;
   }

   if (zelda->flags & LIGHT_PROTOCOL)
      zelda->mail_state = MAIL_STATE_WAITING;
   else
   {
      dsp_mail_push(zelda->base.mail_handler, DSP_FRAME_END, true, 0);
      zelda->cmd_can_execute = false; /* Block command execution until ACK is received. */
   }
}

/* ---- The commands */

/* Reads a 32 bit value from the command buffer. */
static u32 zelda_read_word(zelda_ucode_t *zelda)
{
   u32 value;
   if (zelda->read_offset == zelda->write_offset)
   {
      zelda_log(COMMON_LOG_LERROR, "Reading too many command params", zelda->read_offset);
      return 0;
   }
   value              = zelda->cmd_buffer[zelda->read_offset % CMD_BUFFER_SIZE];
   zelda->read_offset = (zelda->read_offset + 1) % CMD_BUFFER_SIZE;
   return value;
}

static void zelda_write_word(zelda_ucode_t *zelda, u32 value)
{
   zelda->cmd_buffer[zelda->write_offset % CMD_BUFFER_SIZE] = value;
   zelda->write_offset = (zelda->write_offset + 1) % CMD_BUFFER_SIZE;
}

/* a table that is not in emulated memory reads as zeros */
static void zelda_read_table(zelda_ucode_t *zelda, s16 *table, u32 address, u32 size)
{
   memset(table, 0, size);
   mem_copy_from_emu_swapped16(zelda->base.memory, table, address, size);
}

/* Command 01: Setup/initialization command. Provides the address to
 * voice parameter blocks (VPBs) as well as some array of coefficients
 * used for mixing. */
static void zelda_setup(zelda_ucode_t *zelda, u16 voices_per_frame)
{
   u32 address;
   zelda->rendering_voices_per_frame = voices_per_frame;
   zelda->vpb_base_addr              = zelda_read_word(zelda);

   address = zelda_read_word(zelda);
   zelda_read_table(zelda, zelda->resampling_coeffs, address, sizeof(zelda->resampling_coeffs));
   zelda_read_table(zelda, zelda->const_patterns, address + 0x200, sizeof(zelda->const_patterns));
   /* The sine table is only used for Dolby mixing
    * which the light protocol doesn't support. */
   if (!(zelda->flags & LIGHT_PROTOCOL))
      zelda_read_table(zelda, zelda->sine_table, address + 0x400, sizeof(zelda->sine_table));

   zelda_read_table(
         zelda, zelda->afc_coeffs, zelda_read_word(zelda), sizeof(zelda->afc_coeffs));
   zelda->reverb_pb_base_addr = zelda_read_word(zelda);
}

/* Command 02: starts audio processing. */
static void zelda_start_rendering(zelda_ucode_t *zelda, u32 cmd_mail)
{
   zelda->rendering_requested_frames = (cmd_mail >> 16) & 0xFF;
   zelda->output_volume              = cmd_mail & 0xFFFF;
   zelda->output_lbuf_addr           = zelda_read_word(zelda);
   zelda->output_rbuf_addr           = zelda_read_word(zelda);

   if (zelda->flags & COMBINED_CMD_0D)
   {
      /* Ignore the two values which are equivalent to arguments passed to
       * command 0D. */
      zelda_read_word(zelda);
      zelda_read_word(zelda);
   }

   zelda->rendering_curr_frame = 0;
   zelda->rendering_curr_voice = 0;

   if (zelda->flags & LIGHT_PROTOCOL)
   {
      zelda_ack_command(zelda, (u16)zelda->rendering_requested_frames);
      zelda->mail_state = MAIL_STATE_RENDERING;
   }
   else
      zelda_render_audio(zelda);
}

/* Runs as many commands as possible until either the command
 * buffer is empty or we reached a long lived
 * command that needs to hijack the mail control flow.
 *
 * Might change the current state to indicate crashy commands. */
static void zelda_run_pending_commands(zelda_ucode_t *zelda)
{
   /* No commands can be ran while audio rendering is in progress or
    * waiting for an ACK. */
   if (zelda_is_rendering(zelda) || !zelda->cmd_can_execute)
      return;

   while (zelda->pending_commands_count)
   {
      u32 cmd_mail, command;
      u16 sync;

      /* more commands were counted than there are */
      if (zelda->read_offset == zelda->write_offset)
      {
         zelda->pending_commands_count = 0;
         return;
      }
      cmd_mail = zelda_read_word(zelda);
      if (!(cmd_mail & 0x80000000))
         continue;
      command = (cmd_mail >> 24) & 0x7f;
      sync    = (u16)(cmd_mail >> 16);
      zelda->pending_commands_count--;

      switch (command)
      {
      case 0x00:
      case 0x0A: /* not a NOP in the NTSC IPL ucode but seems unused */
      case 0x0B: /* not a NOP in both IPL ucodes but seems unused */
      case 0x0F:
         /* NOP commands. Log anyway in case we encounter a new version
          * where these are not NOPs anymore. */
         zelda_log(COMMON_LOG_LNOTICE, "Received a NOP command", command);
         break;

      case 0x01:
         zelda_setup(zelda, (u16)cmd_mail);
         break;

      case 0x02:
         /* This hijacks the mail control flow, and further commands
          * wait until audio processing is done. */
         zelda_start_rendering(zelda, cmd_mail);
         return;

      case 0x03:
         /* NOP on standard protocol but shouldn't ever happen on light protocol
          * since it's going directly back to the dispatcher with no ack. */
         if (zelda->flags & LIGHT_PROTOCOL)
         {
            zelda_alert("Received a 03 command on light protocol", cmd_mail);
            continue;
         }
         break;

      case 0x04:
      case 0x05:
      case 0x06:
      case 0x07:
      case 0x08:
      case 0x09:
         /* Commands that crash the DAC UCode on non-light protocols. Log and
          * enter HALTED mode.
          *
          * TODO: These are not crashes on light protocol, however I've never seen
          * them used so far. */
         zelda_log(COMMON_LOG_LNOTICE, "Received a crashy command", command);
         zelda->mail_state = MAIL_STATE_HALTED;
         return;

      case 0x0C:
         /* Used for multiple purpose depending on the UCode version:
          * * SUPPORTS_GBA_CRYPTO: GBA crypto.
          * * WEIRD_CMD_0C: TODO (unknown as of now).
          * * the others: NOP. */
         if (zelda->flags & SUPPORTS_GBA_CRYPTO)
            dsp_ucode_process_gba_crypto(zelda->base.memory, zelda_read_word(zelda));
         else if (zelda->flags & WEIRD_CMD_0C)
         {
            zelda_log(COMMON_LOG_LNOTICE, "Unhandled 0C command", zelda_read_word(zelda));
            zelda_log(COMMON_LOG_LNOTICE, "Unhandled 0C command", zelda_read_word(zelda));
         }
         else
            zelda_log(COMMON_LOG_LWARNING, "Received a NOP 0C command", cmd_mail);
         break;

      case 0x0D:
         /* TODO: find a name and implement. */
         if (zelda->flags & NO_CMD_0D)
            zelda_log(COMMON_LOG_LWARNING, "Received a NOP 0D command", cmd_mail);
         else
            zelda_log(COMMON_LOG_LWARNING, "Unhandled 0D command", zelda_read_word(zelda));
         break;

      case 0x0E:
         /* Sets the base address of the ARAM for Wii UCodes. Used
          * because the Wii does not have an ARAM, so it simulates it with MRAM
          * and DMAs. */
         if (!(zelda->flags & NO_ARAM))
            zelda_alert("Setting base ARAM addr on non Wii DAC", cmd_mail);
         zelda->aram_base_addr = zelda_read_word(zelda);
         break;

      default:
         zelda_log(COMMON_LOG_LNOTICE, "Received a non-existing command, halting", command);
         zelda->mail_state = MAIL_STATE_HALTED;
         return;
      }
      zelda_ack_command(zelda, sync);
   }
}

/* ---- The mails */

/* A word of a command, which runs with the last one */
static void zelda_handle_cmd_mail(zelda_ucode_t *zelda, u32 mail)
{
   zelda_write_word(zelda, mail);
   if (--zelda->mail_expected_cmd_mails == 0)
   {
      zelda->pending_commands_count++;
      zelda->mail_state = MAIL_STATE_WAITING;
      zelda_run_pending_commands(zelda);
   }
}

/* The CPU's answer to the end of rendering */
static void zelda_handle_task_mail(zelda_ucode_t *zelda, u32 mail)
{
   if ((mail & TASK_MAIL_MASK) != TASK_MAIL_TO_DSP)
   {
      zelda_log(COMMON_LOG_LWARNING, "Received rendering end mail without prefix CDD1", mail);
      mail = TASK_MAIL_TO_DSP | (mail & ~TASK_MAIL_MASK);
      /* The actual uCode does not check for the CDD1 prefix. */
   }

   switch (mail)
   {
   case MAIL_NEW_UCODE:
      zelda->cmd_can_execute = true;
      zelda_run_pending_commands(zelda);
      zelda->base.upload_in_progress = true;
      zelda->mail_state              = MAIL_STATE_WAITING;
      break;

   case MAIL_RESET:
      dsp_hle_set_ucode(zelda->base.hle, UCODE_ROM);
      break; /* the ucode is gone */

   case MAIL_CONTINUE:
      zelda->cmd_can_execute = true;
      zelda_run_pending_commands(zelda);
      break;

   default: /* MAIL_RESUME too */
      zelda_log(COMMON_LOG_LNOTICE, "UCode asked to halt. Stopping any processing", mail);
      zelda->mail_state = MAIL_STATE_HALTED;
      break;
   }
}

static void zelda_handle_mail_default(zelda_ucode_t *zelda, u32 mail)
{
   switch (zelda->mail_state)
   {
   case MAIL_STATE_WAITING:
      if (mail & 0x80000000)
         zelda_handle_task_mail(zelda, mail);
      else if (mail & 0xFFFF)
      {
         zelda->mail_state              = MAIL_STATE_WRITING_CMD;
         zelda->mail_expected_cmd_mails = mail & 0xFFFF;
      }
      else if (zelda_is_rendering(zelda))
         zelda->mail_state = MAIL_STATE_RENDERING;
      else
      {
         zelda_log(COMMON_LOG_LNOTICE,
               "Sync mail received when rendering was not active. Halting", mail);
         zelda->mail_state = MAIL_STATE_HALTED;
      }
      break;

   case MAIL_STATE_RENDERING:
      if (zelda->flags & SYNC_PER_FRAME)
      {
         const u32 base = zelda->sync_flags_second_half ? 2 : 0;
         zelda->sync_voice_skip_flags[base]     = (u16)(mail >> 16);
         zelda->sync_voice_skip_flags[base + 1] = (u16)mail;

         if (zelda->sync_flags_second_half)
            zelda->sync_max_voice_id = 0xFFFF;

         zelda_render_audio(zelda);
         if (zelda->sync_flags_second_half)
            zelda->mail_state = MAIL_STATE_WAITING;
         zelda->sync_flags_second_half = !zelda->sync_flags_second_half;
      }
      else
      {
         zelda->sync_max_voice_id = (((mail >> 16) & 0xF) + 1) << 4;
         zelda->sync_voice_skip_flags[(mail >> 16) & 0xFF] = (u16)mail;
         zelda_render_audio(zelda);
         zelda->mail_state = MAIL_STATE_WAITING;
      }
      break;

   case MAIL_STATE_WRITING_CMD:
      zelda_handle_cmd_mail(zelda, mail);
      break;

   case MAIL_STATE_HALTED:
      zelda_log(COMMON_LOG_LWARNING, "Received mail while we're halted", mail);
      break;
   }
}

static void zelda_handle_mail_light(zelda_ucode_t *zelda, u32 mail)
{
   switch (zelda->mail_state)
   {
   case MAIL_STATE_WAITING:
      if (!(mail & 0x80000000))
         zelda_alert("Mail received in waiting state has MSB=0", mail);

      /* Start of a command. We have to hardcode the number of mails required
       * for each command - the alternative is to rewrite command handling as
       * an asynchronous procedure, and we wouldn't want that, would we? */
      zelda_write_word(zelda, mail);
      zelda->mail_expected_cmd_mails = 0;
      switch ((mail >> 24) & 0x7F)
      {
      case 0x00:
         break;
      case 0x01:
         zelda->mail_expected_cmd_mails = 4;
         break;
      case 0x02:
         zelda->mail_expected_cmd_mails = 2;
         break;
      case 0x03:
         /* Doesn't even register as a command, just rejumps to the dispatcher.
          * TODO: That's true on 0x4BE6A5CB and 0x42F64AC4, what about others? */
         return;
      case 0x0C:
         if (zelda->flags & SUPPORTS_GBA_CRYPTO)
            zelda->mail_expected_cmd_mails = 1;
         else if (zelda->flags & WEIRD_CMD_0C)
            zelda->mail_expected_cmd_mails = 2;
         break;
      default:
         zelda_alert("Received unknown command in light protocol", mail);
         break;
      }
      if (zelda->mail_expected_cmd_mails)
         zelda->mail_state = MAIL_STATE_WRITING_CMD;
      else
      {
         zelda->pending_commands_count++;
         zelda_run_pending_commands(zelda);
      }
      break;

   case MAIL_STATE_WRITING_CMD:
      zelda_handle_cmd_mail(zelda, mail);
      break;

   case MAIL_STATE_RENDERING:
      if (mail != 0)
         zelda_alert("Sync mail is not zero", mail);

      /* No per-voice syncing in the light protocol. */
      zelda->sync_max_voice_id = 0xFFFFFFFF;
      memset(zelda->sync_voice_skip_flags, 0xFF, sizeof(zelda->sync_voice_skip_flags));
      zelda_render_audio(zelda);
      dspi_generate_interrupt_from_emu(zelda->base.mail_handler->dsp, DSP_INT_DSP, 0);
      break;

   case MAIL_STATE_HALTED:
      zelda_log(COMMON_LOG_LWARNING, "Received mail while we're halted", mail);
      break;
   }
}

static void zelda_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   zelda_ucode_t *const zelda = (zelda_ucode_t*)ucode;
   if (ucode->upload_in_progress) /* evaluated first! */
      dsp_ucode_prepare_boot(ucode, mail);
   else if (zelda->flags & LIGHT_PROTOCOL)
      zelda_handle_mail_light(zelda, mail);
   else
      zelda_handle_mail_default(zelda, mail);
}

/* ---- */

static void zelda_construct(dsp_ucode_t *ucode)
{
   zelda_ucode_t *const zelda = (zelda_ucode_t*)ucode;
   u32 i;
   for (i = 0; i < ARRAY_SIZE(s_versions); i++)
   {
      if (s_versions[i].crc == ucode->crc)
         zelda->flags = s_versions[i].flags;
   }
   zelda->cmd_can_execute = true;
}

static void zelda_initialize(dsp_ucode_t *ucode)
{
   if (((zelda_ucode_t*)ucode)->flags & LIGHT_PROTOCOL)
      dsp_mail_push(ucode->mail_handler, 0x88881111, false, 0);
   else
   {
      dsp_mail_push(ucode->mail_handler, DSP_INIT, true, 0);
      dsp_mail_push(ucode->mail_handler, 0xF3551111, false, 0); /* handshake */
   }
}

static void zelda_update(dsp_ucode_t *ucode)
{
   if (dsp_ucode_needs_resume_mail(ucode))
      dsp_mail_push(ucode->mail_handler, DSP_RESUME, true, 0);
}

static void zelda_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   zelda_ucode_t *const zelda = (zelda_ucode_t*)ucode;

   POINTER_WRAP_DO(p, zelda->flags);
   POINTER_WRAP_DO(p, zelda->mail_state);
   POINTER_WRAP_DO(p, zelda->mail_expected_cmd_mails);

   POINTER_WRAP_DO(p, zelda->sync_max_voice_id);
   POINTER_WRAP_DO(p, zelda->sync_voice_skip_flags);
   pointer_wrap_do_bool(p, &zelda->sync_flags_second_half);

   POINTER_WRAP_DO(p, zelda->cmd_buffer);
   POINTER_WRAP_DO(p, zelda->read_offset);
   POINTER_WRAP_DO(p, zelda->write_offset);
   POINTER_WRAP_DO(p, zelda->pending_commands_count);
   pointer_wrap_do_bool(p, &zelda->cmd_can_execute);

   POINTER_WRAP_DO(p, zelda->rendering_requested_frames);
   POINTER_WRAP_DO(p, zelda->rendering_voices_per_frame);
   POINTER_WRAP_DO(p, zelda->rendering_curr_frame);
   POINTER_WRAP_DO(p, zelda->rendering_curr_voice);

   POINTER_WRAP_DO(p, zelda->flags); /* there twice */
   pointer_wrap_do_bool(p, &zelda->prepared);

   POINTER_WRAP_DO(p, zelda->output_lbuf_addr);
   POINTER_WRAP_DO(p, zelda->output_rbuf_addr);
   POINTER_WRAP_DO(p, zelda->output_volume);
   POINTER_WRAP_DO(p, zelda->buffers);

   POINTER_WRAP_DO(p, zelda->resampling_coeffs);
   POINTER_WRAP_DO(p, zelda->const_patterns);
   POINTER_WRAP_DO(p, zelda->sine_table);
   POINTER_WRAP_DO(p, zelda->afc_coeffs);

   POINTER_WRAP_DO(p, zelda->aram_base_addr);
   POINTER_WRAP_DO(p, zelda->vpb_base_addr);
   POINTER_WRAP_DO(p, zelda->reverb_pb_base_addr);

   POINTER_WRAP_DO(p, zelda->reverb_pb_frames_count);
   POINTER_WRAP_DO(p, zelda->reverb_last8);

   dsp_ucode_do_state_shared(ucode, p);
}

const dsp_ucode_ops_t dsp_ucode_zelda = {sizeof(zelda_ucode_t), zelda_construct, zelda_initialize,
      zelda_handle_mail, zelda_update, zelda_do_state};
