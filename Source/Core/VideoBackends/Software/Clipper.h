/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_CLIPPER_H
#define VIDEOBACKENDS_SOFTWARE_CLIPPER_H

struct sw_vertex;

/* Primitives clipped, culled and drawn; the screen positions of their vertices are set */
void sw_clip_triangle(struct sw_vertex *v0, struct sw_vertex *v1, struct sw_vertex *v2);
void sw_clip_line(struct sw_vertex *v0, struct sw_vertex *v1);
void sw_clip_point(struct sw_vertex *center);

#endif
