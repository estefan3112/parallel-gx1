/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_GLOBALS_C_H
#define DOLPHIN_LIBRETRO_GLOBALS_C_H

#include <boolean.h>
#include <libretro.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Common/CallGate.h"

RETRO_BEGIN_DECLS

/* The frontend's callbacks, set before retro_init */
extern retro_environment_t libretro_environ_cb;
extern retro_video_refresh_t libretro_video_cb;
extern struct retro_hw_render_callback libretro_hw_render;

extern bool libretro_emuthread_launched;

/* Any thread: the console powered off, so the frontend is asked to close the game from its own
 * thread, in the next retro_run. */
void libretro_request_shutdown(void);
/* The frontend's thread: whether a shutdown was asked for since the last call. */
bool libretro_take_shutdown_request(void);

#define LIBRETRO_MAX_ACTIVE_MICROPHONES 4

extern struct retro_microphone_interface libretro_microphone_interface;
extern bool libretro_has_microphone_support;
extern bool libretro_gc_mic_button[4];
/* Open emulated USB microphones, polled by the frontend thread inside
 * libretro_microphone_poll_gate; the emulation thread adds and removes them. */
extern retro_atomic_ptr_t libretro_active_microphones[LIBRETRO_MAX_ACTIVE_MICROPHONES];
extern call_gate_t libretro_microphone_poll_gate;

RETRO_END_DECLS

#endif
