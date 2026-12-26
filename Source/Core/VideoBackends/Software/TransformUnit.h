/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_TRANSFORM_UNIT_H
#define VIDEOBACKENDS_SOFTWARE_TRANSFORM_UNIT_H

struct sw_input_vertex;
struct sw_vertex;

/* What XF makes of a vertex, all but the screen position; out is zeroed before */
void sw_transform_vertex(const struct sw_input_vertex *in, struct sw_vertex *out);

#endif
