/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VR_CAMERA_H
#define VIDEOCOMMON_VR_CAMERA_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Matrix.h"

RETRO_BEGIN_DECLS

/* Head-tracked camera for the libretro core's immersive VR mode. */
typedef struct libretro_vr_camera
{
   bool enabled;
   /* Set when the values below change, so the projection is reloaded. */
   bool dirty;
   /* Whether the projection currently loaded uses the headset camera, or the 2D screen. */
   bool applied;
   bool screen_applied;
   /* Head rotation, applied after the game's view like the Free Look camera. */
   common_mat44_t view;
   /* The headset's eye frustums averaged into one centred projection, in Dolphin's layout. */
   float scale_x;
   float offset_x;
   float scale_y;
   float offset_y;
   /* How far the left eye's frustum sits from the centred one, in clip-space x per unit of w.
    * The right eye's is the negation. */
   float eye_offset_x;
   /* Tangents of the game camera's half field of view, from its last projection; 0 until seen. */
   float game_tan_x;
   float game_tan_y;
   /* The display's shape, for the 2D screen before the game camera is seen. */
   float display_aspect;
   /* What the draw being flushed samples. 2D drawn from a copy of the frame (bloom, blur, fades
    * of the scene) must cover the scene exactly, so it is left at full size. */
   bool draw_textured;
   bool draw_samples_copy;
} libretro_vr_camera_t;

/* Starts with the identity view, unit scales and a 4:3 display */
extern libretro_vr_camera_t g_libretro_vr_camera;

RETRO_END_DECLS

#endif
