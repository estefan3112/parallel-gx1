/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_VIDEO_H
#define DOLPHIN_LIBRETRO_VIDEO_H

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The video backend on the frontend's context, and what the frontend is shown. The frontend's
 * thread's, but for the lock and libretro_video_refresh_now. */

/* The picture's size, before the EFB scale */
int libretro_video_base_width(void);
int libretro_video_base_height(void);
/* The EFB scale the pictures are drawn and handed over at: the temporal upscaler's while it asks
 * for frames (libretro_video_set_upscaler_scale), else the option's */
int libretro_video_efb_scale(void);
/* The scale chosen for the temporal upscaler's request, 0 when none; kept across contexts */
void libretro_video_set_upscaler_scale(int scale);
/* Lets the video code know the frontend's temporal upscaler for the context just made, if it has
 * one: the frames are made at its size from the start */
void libretro_video_attach_upscaler(void);

/* A game loads: asks the frontend for a context, as the renderer option says */
void libretro_video_init(void);
/* What was shown of the game before is forgotten */
void libretro_video_reset_run(void);
/* The backend comes up; called for the renderers that draw without a context, too */
void libretro_video_context_reset(void);

/* Direct3D 11 version 2 shares the immediate context with the frontend by taking turns: the core
 * holds the lock around everything it does with the context, and never across video_refresh or a
 * return to the frontend. Recursive; nothing on other APIs and on version 1. */
void libretro_video_lock(void);
void libretro_video_unlock(void);

/* At the end of each retro_run: what the GPU thread finished is handed over; when nothing new was
 * shown, the frontend is told the last picture repeats, so every run reports one frame. */
void libretro_video_end_frame(void);
/* A picture the frontend reads inside video_refresh (D3D11 version 1), reported at once: the first
 * of the run. */
void libretro_video_refresh_now(unsigned width, unsigned height);

RETRO_END_DECLS

#endif
