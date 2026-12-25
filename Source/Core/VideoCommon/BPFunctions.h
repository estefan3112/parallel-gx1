/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* What the BP's registers have done to the EFB: where the scissor and the viewport put the
 * draws, its clears and its format */
#ifndef VIDEOCOMMON_BP_FUNCTIONS_H
#define VIDEOCOMMON_BP_FUNCTIONS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxRect.h"

RETRO_BEGIN_DECLS

/* Although the GameCube/Wii have only one scissor configuration and only one viewport
 * configuration, some values can result in multiple parts of the screen being updated. This can
 * happen if the scissor offset combined with the bottom or right coordinate ends up exceeding
 * 1024; then, both sides of the screen will be drawn to, while the middle is not. A few games do
 * it during scrolling effects. This can also happen if the scissor rectangle is particularly
 * large, but this will usually involve drawing content outside of the viewport, which Dolphin
 * does not currently handle.
 *
 * The hardware backends can currently only use one viewport and scissor rectangle, so we need to
 * pick the "best" rectangle based on how much of the viewport would be rendered to the screen. If
 * we choose the wrong one, then content might not actually show up when the game is expecting it
 * to; that is seen for the final few frames of a scrolling animation, but it isn't that
 * important. Note that the assumption that a "best" rectangle exists is based on games only
 * wanting to draw one rectangle, and accidentally configuring the scissor offset and size of the
 * scissor rectangle such that multiple show up; there are no known games where this is not the
 * case. */
struct bp_scissor_rect
{
   struct gfx_rect rect; /* in the EFB */
   int             x_off;
   int             y_off;
};

/* A range for each multiple of 1024 from -4096 to 4096, across and down */
#define BP_MAX_SCISSORS (9 * 9)

/* The rectangles the registers draw to, the best one last, so that drawn in order it is over the
 * rest; how many */
u32 bp_scissor_rects(struct bp_scissor_rect rects[BP_MAX_SCISSORS]);

/* The backend draws where the registers say now */
void bp_set_scissor_and_viewport(void);

/* A copy's clear after it; whether it cleared anything */
bool bp_clear_screen(const struct gfx_rect *rect, bool color_enable, bool alpha_enable,
      bool z_enable, PixelFormat pixel_format, u32 clear_color_ar, u32 clear_color_gb,
      u32 clear_z_value);

/* The EFB's format was written: its pixels are made what their bits mean in it */
void bp_on_pixel_format_change(void);

RETRO_END_DECLS

#endif
