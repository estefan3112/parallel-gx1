/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_AUDIO_H
#define DOLPHIN_LIBRETRO_AUDIO_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The output rate the frontend is told, in Hz. */
double libretro_audio_sample_rate(void);
/* From retro_run, once the frame has run: every field that ended goes to the frontend whole,
 * straight from the buffer the emulated hardware wrote it into. */
void libretro_audio_push_fields(void);
/* From retro_run, before the frame is over: the fields that have ended go now, unless the rate
 * has changed, which libretro_audio_push_fields tells the frontend; false then. */
bool libretro_audio_push_fields_early(void);

RETRO_END_DECLS

#endif
