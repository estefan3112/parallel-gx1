/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/HSP/HSP_Device.h"

#include <stdlib.h>
#include <string.h>

#ifdef HAS_LIBMGBA
#include <mgba-util/audio-buffer.h>
#include <mgba-util/image.h>
#include <mgba/internal/gba/gba.h>
#endif

#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GBACore.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"

#define GBP_LOG(level) level, COMMON_LOG_HSP, __FILE__, __LINE__

/* The registers, by the address's bits from 20 on */
#define GBP_TEST 0x10
#define GBP_VIDEO 0x11
#define GBP_CONTROL 0x14
#define GBP_SIO_CONTROL 0x15
#define GBP_AUDIO 0x18
#define GBP_SIO_DATA 0x19
#define GBP_KEYPAD 0x1c
#define GBP_IRQ 0x1d

#define CONTROL_CART_IS_GB 0x01
#define CONTROL_CART_INSERTED 0x02
#define CONTROL_POWER 0x0c /* 3V and 5V */
#define CONTROL_MASK_IRQ 0x10
/* Not emulated: 0x20 is sleep, 0x40 the link cable, and 0x80 enables the link */

/* The IRQs are the even bits up to 0x555. The GB Player's software appears to mask them with the
 * odd ones. The others are 0x001 for the link, 0x004 the game pak, 0x010 sleep and 0x040 serial. */
#define IRQ_VIDEO 0x0100
#define IRQ_AUDIO 0x0400
#define IRQ_ASSERTED 0x8000

/* Pictures and sound are read in chunks. */
#define AV_REGION_SIZE 0x400
#define AV_ADDRESS_MASK 0xfe0

#define SOUND_RING_SIZE (AV_REGION_SIZE * 4)
#define SOUND_CHANNELS 2
/* mGBA's sample rates are from 32768 Hz to 262144 Hz, and each doubling takes a bit. */
#define SOUND_BITS_MIN 6
#define SOUND_BITS_MAX 9
/* The updates in a second, each with a chunk of sound */
#define UPDATE_FREQUENCY (GBA_ARM7TDMI_FREQUENCY * SOUND_CHANNELS / 8 / AV_REGION_SIZE)
#define SCANLINES_PER_CHUNK 4

typedef struct gbplayer
{
   hsp_device_t base; /* first */
   u8 control;
   u16 irq;
   core_system_t *system;
   ct_event_type_t *event;

   u8 test[HSP_TRANSFER_SIZE];
   u16 scanlines[AV_REGION_SIZE]; /* RGB5 */
   u8 sound[AV_REGION_SIZE];      /* PWM, read whole at UPDATE_FREQUENCY */

#ifdef HAS_LIBMGBA
   struct gbplayer_stream
   {
      struct mAVStream base; /* first */
      struct gbplayer *player;
   } stream;
   s64 frame_start;     /* in ticks */
   u16 scanline;        /* the next one, or past the last; the GBA's thread sets 0 for a frame */
   u16 update_phase;    /* the update of the second, for them not to drift */
   u16 keys;
   u16 left_remainder;
   u16 right_remainder;
   u16 ring_read;
   u16 ring_write;
   u8 bits_per_sample;
   u8 ring[SOUND_RING_SIZE];
   gba_core_t gba;
#endif
} gbplayer_t;

static void update_interrupts(gbplayer_t *player)
{
   pi_set_interrupt(core_system_processor_interface(player->system), PI_INT_CAUSE_HSP,
         !(player->control & CONTROL_MASK_IRQ) && (player->irq & IRQ_ASSERTED));
}

#ifdef HAS_LIBMGBA

static void assert_irq(gbplayer_t *player, u16 irq)
{
   if (player->irq & irq)
      common_log(GBP_LOG(COMMON_LOG_LWARNING), "GBPlayer: IRQ 0x%03x is already set.",
            (unsigned)irq);
   player->irq |= irq | IRQ_ASSERTED;
   update_interrupts(player);
}

/* Takes 5 bits from a 16-bit PCM sample and converts them into 32 bits of PWM.
 *
 * The 11 bits that don't get converted are fed into the remainder, which should be used as an
 * input to the next invocation of this function to average out quantization errors over time.
 *
 * Unlike GBI, the Game Boy Player disc is picky about the PWM data.
 * Every 32 bit sequence must have any 1 bits be contiguous and leading. */
static u32 sample_to_pwm(u32 value, u16 *remainder)
{
   const u32 sum = value + *remainder;
   *remainder    = (u16)(sum & 0x7ff);
   return (u32)(((u64)0xffffffffu << 32) >> (sum >> 11));
}

/* mGBA's samples, read where they lie in its ring, into PWM in the player's */
static void convert_sound(gbplayer_t *player)
{
   struct mCircleBuffer *const samples = &player->gba.core->getAudioBuffer(player->gba.core)->data;
   const u32 words                     = 1u << (player->bits_per_sample - 5);
   u32 write                           = player->ring_write;
   size_t size;

   while ((size = samples->size) >= SOUND_CHANNELS * sizeof(s16))
   {
      const s16 *sample = (const s16*)samples->readPtr;
      const s16 *end;
      const size_t left = samples->capacity
         - (size_t)((const u8*)samples->readPtr - (const u8*)samples->data);
      if (size > left)
         size = left;
      end = sample + size / sizeof(s16);
      for (; sample < end; sample += SOUND_CHANNELS)
      {
         const u32 left_value  = (u32)(sample[0] + 0x8000);
         const u32 right_value = (u32)(sample[1] + 0x8000);
         u32 i;
         for (i = 0; i < words; i++)
         {
            const u32 l   = sample_to_pwm(left_value, &player->left_remainder);
            const u32 r   = sample_to_pwm(right_value, &player->right_remainder);
            u8 *const out = player->ring + write;
            out[0]        = (u8)(l >> 24);
            out[1]        = (u8)(r >> 24);
            out[2]        = (u8)(l >> 16);
            out[3]        = (u8)(r >> 16);
            out[4]        = (u8)(l >> 8);
            out[5]        = (u8)(r >> 8);
            out[6]        = (u8)l;
            out[7]        = (u8)r;
            write         = (write + 8) & (SOUND_RING_SIZE - 1);
         }
      }
      mCircleBufferRead(samples, NULL, size);
   }
   player->ring_write = (u16)write;
}

static void audio_rate_changed(struct mAVStream *stream, unsigned rate)
{
   gbplayer_t *const player = ((struct gbplayer_stream*)stream)->player;
   int bits                 = 24 - common_int_log2(rate);
   convert_sound(player);
   common_log(GBP_LOG(COMMON_LOG_LINFO), "GBPlayer: Audio rate changed: %u", rate);
   if (bits < SOUND_BITS_MIN)
      bits = SOUND_BITS_MIN;
   else if (bits > SOUND_BITS_MAX)
      bits = SOUND_BITS_MAX;
   player->bits_per_sample = (u8)bits;
}

static void post_audio_buffer(struct mAVStream *stream, struct mAudioBuffer *buffer)
{
   (void)buffer;
   convert_sound(((struct gbplayer_stream*)stream)->player);
}

static void video_frame_ended(void *context)
{
   ((gbplayer_t*)context)->scanline = 0;
}

static void prepare_scanlines(gbplayer_t *player)
{
   const u32 *const colors = player->gba.video
      + player->scanline * GBA_VIDEO_HORIZONTAL_PIXELS;
   u32 i;
   for (i = 0; i < GBA_VIDEO_HORIZONTAL_PIXELS * SCANLINES_PER_CHUNK; i++)
      player->scanlines[i] = (u16)M_RGB8_TO_RGB5(colors[i]);
   if (player->scanline == 0)
      player->scanlines[0] |= 0x8000;
   player->scanline += SCANLINES_PER_CHUNK;
}

/* The next chunk stays as it is while it is read, and the ring is written on. */
static void prepare_sound(gbplayer_t *player)
{
   const size_t left  = SOUND_RING_SIZE - player->ring_read;
   const size_t count = left < AV_REGION_SIZE ? left : AV_REGION_SIZE;
   memcpy(player->sound, player->ring + player->ring_read, count);
   memcpy(player->sound + count, player->ring, AV_REGION_SIZE - count);
   player->ring_read = (u16)((player->ring_read + AV_REGION_SIZE) & (SOUND_RING_SIZE - 1));
}

static void update_sound(gbplayer_t *player)
{
   u32 buffered;
   convert_sound(player);
   buffered = (u32)(player->ring_write - player->ring_read) & (SOUND_RING_SIZE - 1);
   if (buffered < AV_REGION_SIZE)
   {
      /* Don't IRQ if the audio runs behind somehow.
       * This shouldn't happen as long as mGBA runs for an appropriate number of cycles. */
      common_log(GBP_LOG(COMMON_LOG_LWARNING), "GBPlayer: Audio buffer underrun: %u < %u",
            (unsigned)buffered, (unsigned)AV_REGION_SIZE);
      return;
   }
   prepare_sound(player);
   assert_irq(player, IRQ_AUDIO);
}

static void update_video_and_schedule(gbplayer_t *player, s64 cycles_late)
{
   core_timing_t *const timing = core_system_timing(player->system);
   const s64 ticks_per_second  = st_ticks_per_second(core_system_timers(player->system));
   const s64 ticks             = (s64)ct_ticks(timing);
   s64 update_ticks, next_ticks;

   /* mGBA has a new frame. */
   if (player->scanline == 0)
      player->frame_start = ticks;

   /* The data and its IRQ, every four scanlines */
   if (player->scanline < GBA_VIDEO_VERTICAL_PIXELS
         && (ticks - player->frame_start) * GBA_ARM7TDMI_FREQUENCY
            >= VIDEO_HORIZONTAL_LENGTH * player->scanline * ticks_per_second)
   {
      prepare_scanlines(player);
      assert_irq(player, IRQ_VIDEO);
   }

   /* The time of the next update does not drift.
    * Note: Our video IRQs use audio IRQ timing with some jitter.
    * Sending separately timed video IRQs breaks the game.
    * I think the IRQs can't being cleared fast enough. */
   update_ticks = ticks_per_second * player->update_phase / UPDATE_FREQUENCY;
   player->update_phase++;
   next_ticks            = ticks_per_second * player->update_phase / UPDATE_FREQUENCY;
   player->update_phase %= UPDATE_FREQUENCY;

   gba_core_sync(&player->gba, (u64)(ticks + next_ticks - update_ticks), player->keys);
   ct_schedule_event(timing, next_ticks - update_ticks - cycles_late, player->event, 0,
         CT_FROM_CPU);
}

static void update_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   gbplayer_t *const player = (gbplayer_t*)core_system_hsp(system)->device;
   (void)userdata;
   if (player->base.type != HSP_DEVICE_GBPLAYER || !player->gba.started)
      return;
   work_queue_wait(&player->gba.queue);
   update_sound(player);
   update_video_and_schedule(player, cycles_late);
}

/* mGBA's sound and frames come to the player. */
static void attach(gbplayer_t *player)
{
   struct mCore *const mgba = player->gba.core;
   struct mCoreCallbacks callbacks;

   player->stream.player                = player;
   player->stream.base.audioRateChanged = audio_rate_changed;
   player->stream.base.postAudioBuffer  = post_audio_buffer;
   mgba->setAVStream(mgba, &player->stream.base);

   memset(&callbacks, 0, sizeof(callbacks));
   callbacks.context         = player;
   callbacks.videoFrameEnded = video_frame_ended;
   mgba->addCoreCallbacks(mgba, &callbacks);
}

static void clear_progress(gbplayer_t *player)
{
   player->frame_start     = 0;
   player->scanline        = GBA_VIDEO_VERTICAL_PIXELS;
   player->update_phase    = 0;
   player->keys            = 0;
   player->left_remainder  = 0;
   player->right_remainder = 0;
   player->ring_read       = 0;
   player->ring_write      = 0;
   player->bits_per_sample = SOUND_BITS_MAX;
}

static void power_off(gbplayer_t *player)
{
   if (!player->gba.started)
      return;
   gba_core_stop(&player->gba);
   ct_remove_event(core_system_timing(player->system), player->event);
   clear_progress(player);
}

static void power_on(gbplayer_t *player)
{
   power_off(player);
   /* There may be no ROM, or no save, to be opened. */
   if (!gba_core_start(&player->gba, ct_ticks(core_system_timing(player->system))))
      return;
   attach(player);
   update_video_and_schedule(player, 0);
}

static void do_gba_state(gbplayer_t *player, pointer_wrap_t *p)
{
   const bool was_started = player->gba.started;
   gba_core_do_state(&player->gba, p);
   if (player->gba.started && !was_started)
      attach(player);

   POINTER_WRAP_DO(p, player->update_phase);
   POINTER_WRAP_DO(p, player->scanline);
   POINTER_WRAP_DO(p, player->frame_start);
   POINTER_WRAP_DO(p, player->keys);
   POINTER_WRAP_DO(p, player->left_remainder);
   POINTER_WRAP_DO(p, player->right_remainder);
   POINTER_WRAP_DO(p, player->ring);
   POINTER_WRAP_DO(p, player->ring_read);
   POINTER_WRAP_DO(p, player->ring_write);
   POINTER_WRAP_DO(p, player->bits_per_sample);

   if (!pointer_wrap_is_read(p))
      return;
   /* Whatever the state held, they stay in the ring. */
   player->ring_read  &= SOUND_RING_SIZE - 1;
   player->ring_write &= SOUND_RING_SIZE - 8;
   if (player->bits_per_sample < SOUND_BITS_MIN || player->bits_per_sample > SOUND_BITS_MAX)
      player->bits_per_sample = SOUND_BITS_MAX;
}

#endif /* HAS_LIBMGBA */

struct ct_event_type *hsp_gbplayer_register_event(core_system_t *system)
{
#ifdef HAS_LIBMGBA
   return ct_register_event(core_system_timing(system), "GBPmGBAUpdate", update_callback);
#else
   (void)system;
   return NULL;
#endif
}

hsp_device_t *hsp_gbplayer_new(core_system_t *system, struct ct_event_type *event)
{
   gbplayer_t *const player = (gbplayer_t*)calloc(1, sizeof(*player));
   if (!player)
      return NULL;
   player->base.type = HSP_DEVICE_GBPLAYER;
   player->system    = system;
   player->event     = event;
#ifdef HAS_LIBMGBA
   gba_core_init(&player->gba, system, GBPLAYER_GBA_INDEX);
   clear_progress(player);
#endif
   return &player->base;
}

void hsp_gbplayer_delete(hsp_device_t *device)
{
#ifdef HAS_LIBMGBA
   gba_core_deinit(&((gbplayer_t*)device)->gba);
#endif
   free(device);
}

/* What is in the slot: an empty one, without mGBA */
static u8 read_control(gbplayer_t *player)
{
   player->control &= (u8)~(CONTROL_CART_IS_GB | CONTROL_CART_INSERTED);
#ifdef HAS_LIBMGBA
   player->control |= CONTROL_CART_INSERTED;
   if (!player->gba.started
         || player->gba.core->platform(player->gba.core) != mPLATFORM_GBA)
      player->control |= CONTROL_CART_IS_GB;
#endif
   return player->control;
}

void hsp_gbplayer_read(hsp_device_t *device, uint32_t address, uint8_t *data)
{
   gbplayer_t *const player = (gbplayer_t*)device;
   const u32 position       = (address & AV_ADDRESS_MASK) / 4;
   u32 i;

   switch (address >> 20)
   {
      case GBP_TEST:
         memcpy(data, player->test, HSP_TRANSFER_SIZE);
         break;
      case GBP_CONTROL:
         memset(data, read_control(player), HSP_TRANSFER_SIZE);
         break;
      case GBP_IRQ:
         for (i = 0; i < HSP_TRANSFER_SIZE; i += 4)
         {
            data[i]     = (u8)(player->irq >> 8);
            data[i + 1] = (u8)(player->irq >> 8);
            data[i + 2] = (u8)(player->irq >> 8 & 0x7f);
            data[i + 3] = (u8)player->irq;
         }
         break;
      case GBP_VIDEO:
         for (i = 0; i < HSP_TRANSFER_SIZE; i += 4)
         {
            const u16 color = player->scanlines[position + i / 4];
            data[i]         = (u8)(color >> 8);
            data[i + 1]     = (u8)(color >> 8);
            data[i + 2]     = (u8)color;
            data[i + 3]     = (u8)color;
         }
         break;
      case GBP_AUDIO:
         for (i = 0; i < HSP_TRANSFER_SIZE; i += 4)
            memset(data + i, player->sound[position + i / 4], 4);
         break;
      case GBP_SIO_CONTROL:
      case GBP_SIO_DATA:
         memset(data, 0, HSP_TRANSFER_SIZE); /* not emulated */
         break;
      default:
         common_log(GBP_LOG(COMMON_LOG_LWARNING), "GBPlayer: Unknown read from 0x%08x",
               (unsigned)address);
         break;
   }
}

void hsp_gbplayer_write(hsp_device_t *device, uint32_t address, const uint8_t *data)
{
   gbplayer_t *const player = (gbplayer_t*)device;
   u32 i;

   switch (address >> 20)
   {
      case GBP_TEST:
         for (i = 0; i < HSP_TRANSFER_SIZE; i++)
            player->test[i] = data[i] ^ 0xff;
         break;
      case GBP_CONTROL:
      {
         const u8 value = data[0x1f];
#ifdef HAS_LIBMGBA
         if (!(player->control & CONTROL_POWER) && (value & CONTROL_POWER))
            power_on(player);
         else if ((player->control & CONTROL_POWER) && !(value & CONTROL_POWER))
            power_off(player);
#endif
         player->control = value & (u8)~(CONTROL_CART_IS_GB | CONTROL_CART_INSERTED);
         update_interrupts(player);
         break;
      }
      case GBP_IRQ:
         player->irq &= (u16)~common_read_be16(data + 0x1e);
         update_interrupts(player);
         break;
      case GBP_KEYPAD:
#ifdef HAS_LIBMGBA
         /* L and R are the other way around. */
         player->keys = (u16)((data[0x1e] & 1) << 9 | (data[0x1e] & 2) << 7 | data[0x1f]);
#endif
         break;
      case GBP_SIO_CONTROL:
      case GBP_SIO_DATA:
         break; /* not emulated */
      default:
         common_log(GBP_LOG(COMMON_LOG_LWARNING), "GBPlayer: Unknown write to 0x%08x",
               (unsigned)address);
         break;
   }
}

void hsp_gbplayer_do_state(hsp_device_t *device, pointer_wrap_t *p)
{
   gbplayer_t *const player = (gbplayer_t*)device;

   /* A state of a build that has mGBA does not load in one that has not. */
#ifdef HAS_LIBMGBA
   pointer_wrap_do_cookie(p, "Have mGBA", 1);
#else
   pointer_wrap_do_cookie(p, "Have mGBA", 0);
#endif
   POINTER_WRAP_DO(p, player->test);
   POINTER_WRAP_DO(p, player->control);
   POINTER_WRAP_DO(p, player->irq);
   POINTER_WRAP_DO(p, player->scanlines);
   POINTER_WRAP_DO(p, player->sound);
#ifdef HAS_LIBMGBA
   do_gba_state(player, p);
#endif
}
