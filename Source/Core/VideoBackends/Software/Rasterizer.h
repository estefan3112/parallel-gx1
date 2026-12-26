/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_RASTERIZER_H
#define VIDEOBACKENDS_SOFTWARE_RASTERIZER_H

#include "Common/CommonTypes.h"

struct sw_vertex;

void sw_rasterizer_init(void);
/* The registers' scissor is taken */
void sw_rasterizer_set_scissor(void);

/* The depth's slope of a triangle that is not drawn, for zfreeze */
void sw_update_z_slope(const struct sw_vertex *v0, const struct sw_vertex *v1,
      const struct sw_vertex *v2, s32 x_off, s32 y_off);
/* A triangle whose front is seen, by its screen positions */
void sw_draw_triangle(
      const struct sw_vertex *v0, const struct sw_vertex *v1, const struct sw_vertex *v2);

#endif
