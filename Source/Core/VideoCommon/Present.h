/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_PRESENT_H
#define VIDEOCOMMON_PRESENT_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* Puts the XFB on the screen, through the final pass (PostProcessing.h): the video thread's, but
 * for what is marked otherwise */

/* Set while retro_run runs the emulation, the only time the frontend takes pictures: a field
 * swapped at any other time, while a state is saved or loaded say, is not presented, and the next
 * field is. */
extern bool g_frontend_takes_frames;

/* With the backend's objects there; false where its shaders fail. Freed whether or not it did. */
bool presenter_init(void);
void presenter_free(void);
/* Between the two; any thread that they do not run beside */
bool presenter_active(void);
void presenter_do_state(struct pointer_wrap *p);

/* A field the video interface shows, at the emulated time of ticks */
void presenter_vi_swap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);
/* An XFB shown as soon as it is copied, at the time the next field is thought to be shown */
void presenter_immediate_swap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height);
void presenter_set_next_swap_ticks(u64 ticks);

/* The frames the game showed */
int presenter_frame_count(void);
/* How many times the native EFB's size fits the picture's */
u32 presenter_auto_integral_scale(void);
/* The places of the EFB's ring whose depth and motion vectors were lent with a picture still
 * shown, or that may yet be (a bit each) */
u32 presenter_lent_busy(void);
/* The output's size; 0 by 0 when there is none */
void presenter_backbuffer_size(unsigned *width, unsigned *height);
/* The aspect ratio the XFB is drawn with in a mode; without allow_stretch, ASPECT_MODE_STRETCH is
 * ASPECT_MODE_AUTO */
float presenter_draw_aspect_ratio(aspect_mode_t aspect_mode, bool allow_stretch);

RETRO_END_DECLS

#endif
