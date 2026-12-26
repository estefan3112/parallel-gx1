/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The software backend: textures in memory, which the rasterizer's EFB is copied into, and the
 * picture handed to the frontend */
#ifndef VIDEOBACKENDS_SOFTWARE_SWGFX_H
#define VIDEOBACKENDS_SOFTWARE_SWGFX_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Makes the backend interface the software backend's (g_gfx_ops) */
void sw_gfx_install(void);

/* A layer's level, in RGBA8; lent */
uint8_t *sw_texture_data(const struct gfx_texture *texture, uint32_t layer, uint32_t level);

/* The renderer, which is C++ still (SWmain.cpp, SWVertexLoader.cpp) */
void sw_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex);
struct gfx_data_reader sw_prepare_for_additional_data(struct gfx_vertex_manager *self,
      uint32_t primitive, uint32_t count, uint32_t stride, bool cullall);
void sw_renderer_init(void);
void sw_scissor_changed(void);
void sw_clear_efb(void);
/* The EFB as the CPU peeks it: color as ARGB, and depth */
uint32_t sw_peek_color(uint16_t x, uint16_t y);
uint32_t sw_peek_depth(uint16_t x, uint16_t y);
void sw_reset_queries(void);
uint32_t sw_query_result(uint32_t type);
void sw_video_refresh(const void *data, unsigned width, unsigned height, size_t pitch);

RETRO_END_DECLS

#endif
