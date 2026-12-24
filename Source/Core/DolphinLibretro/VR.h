/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_VR_H
#define DOLPHIN_LIBRETRO_VR_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum libretro_vr_mode
{
   LIBRETRO_VR_OFF = 0,
   /* Both eyes side by side, shown by the frontend on a virtual screen. */
   LIBRETRO_VR_STEREO,
   /* As stereo, with the game camera turned by the headset and drawn at its field of view. */
   LIBRETRO_VR_IMMERSIVE
};

/* The mode the core's option asks for, a LIBRETRO_VR_* */
int libretro_vr_mode(void);
bool libretro_vr_enabled(void);

/* Sets Dolphin's stereoscopy (and, when immersive, aspect ratio) settings for the current mode. */
void libretro_vr_apply_config(void);

/* Called every retro_run() before the frame is emulated: tells the frontend where each eye is in
 * the frame and, in immersive mode, points the game camera along the headset's pose. */
void libretro_vr_update(float eye_aspect_ratio);

void libretro_vr_shutdown(void);

RETRO_END_DECLS

#endif
