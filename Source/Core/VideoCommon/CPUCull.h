/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_CPU_CULL_H
#define VIDEOCOMMON_CPU_CULL_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct gfx_vertex_decl;

/* Finds on the CPU the primitives of which nothing is seen, for the GPU to get fewer commands */

/* The functions for the CPU there is, and the memory the vertices are transformed to */
void cpu_cull_init(void);
void cpu_cull_free(void);

/* Whether nothing is seen of a primitive (IndexGenerator.h, those of triangles) of count vertices,
 * which the vertex loader wrote to src as decl says */
bool cpu_cull_all_culled(const struct gfx_vertex_decl* decl, u32 primitive, const u8* src,
                         u32 count);

RETRO_END_DECLS

#endif
