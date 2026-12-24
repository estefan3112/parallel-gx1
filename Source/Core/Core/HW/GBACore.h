/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GBA_CORE_H
#define CORE_HW_GBA_CORE_H

/* A GBA emulated by mGBA on a thread of its own: on the link cable, or under the console as the
 * GB Player. */

#ifdef HAS_LIBMGBA

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <rthreads/retro_eventcount.h>

#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#include <mgba/core/timing.h>
#include <mgba/gba/interface.h>

#include "Common/CommonTypes.h"
#include "Common/WorkQueue.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The largest screen mGBA draws: a Super Game Boy frame */
#define GBA_CORE_MAX_PIXELS (256 * 224)
/* The bytes that a joybus command takes or gives */
#define GBA_CORE_JOYBUS_SIZE 5

struct gba_core;

/* mGBA's own, with the way back from it */
typedef struct gba_sio_driver
{
   struct GBASIODriver base; /* first */
   struct gba_core *core;
} gba_sio_driver_t;

typedef struct gba_av_stream
{
   struct mAVStream base; /* first */
   struct gba_core *core;
} gba_av_stream_t;

typedef struct gba_core
{
   core_system_t *system;
   struct mCore *core; /* NULL while it is stopped */
   work_queue_t queue; /* the thread's, of what it is to do, from the CPU thread */
   void *detach;       /* what the GPU's thread asks for its screen's buffer back with */

   gba_sio_driver_t sio_driver;
   gba_av_stream_t stream;
   struct mTimingEvent event; /* ends a run */

   u64 last_ticks;      /* it has run up to there, */
   u64 ticks_remainder; /* and this many of a tick's parts */
   u8 *state;           /* mGBA's savestate, kept between them */
   size_t state_size;

   retro_eventcount_t command_done; /* command_pending is 0 again */
   retro_atomic_int_t command_pending;

   int number; /* GBPLAYER_GBA_INDEX for the GB Player's */
   u32 video_pixels; /* of video, that the screen's size takes */
   u16 keys;
   u8 rom_hash[20];
   char title[17];                  /* as mGBA gives it */
   u8 joybus[GBA_CORE_JOYBUS_SIZE]; /* the command's bytes, then the response's */
   u8 response_size;
   bool started;
   bool has_rom;
   bool on_screen; /* it renders into the buffer that its screen lent, not into video */
   bool waiting;   /* for event */
   bool link_enabled;

   u32 video[GBA_CORE_MAX_PIXELS];
} gba_core_t;

/* In zeroed memory, which stays where it is */
void gba_core_init(gba_core_t *core, core_system_t *system, int number);
void gba_core_deinit(gba_core_t *core);

/* With the configured ROM. Times are the console's ticks: it runs from there on. Whether it is
 * started by this. */
bool gba_core_start(gba_core_t *core, u64 ticks);
void gba_core_stop(gba_core_t *core);
void gba_core_reset(gba_core_t *core);
void gba_core_do_state(gba_core_t *core, struct pointer_wrap *p);

/* It runs up to that time with these keys held, on its thread; work_queue_wait(&core->queue)
 * waits for that */
void gba_core_sync(gba_core_t *core, u64 ticks, u16 keys);
/* The same, and is sent the command in buffer, and the bytes with it, at that time */
void gba_core_send_command(gba_core_t *core, u64 ticks, int transfer_time, const u8 *buffer,
      u16 keys);
/* The response, waited for, of at most GBA_CORE_JOYBUS_SIZE bytes; how many they are */
int gba_core_get_response(gba_core_t *core, u8 *buffer);

RETRO_END_DECLS

#endif /* HAS_LIBMGBA */

#endif
