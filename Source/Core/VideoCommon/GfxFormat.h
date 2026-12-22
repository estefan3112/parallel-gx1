/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What a texture's format is (enum gfx_texture_format), and whether two
 * textures make a framebuffer: one answer for every backend and for
 * VideoCommon's own classes (AbstractTexture, AbstractFramebuffer). */

#ifndef VIDEOCOMMON_GFX_FORMAT_H
#define VIDEOCOMMON_GFX_FORMAT_H

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

bool gfx_format_is_compressed(uint32_t format);
bool gfx_format_is_depth(uint32_t format);
bool gfx_format_is_stencil(uint32_t format);
/* A depth format and the colour format a copy of it is read back as */
bool gfx_format_depth_matches_color(uint32_t depth_format, uint32_t color_format);
/* Bytes a texel (a block of a compressed format) takes; 0 with an alert
 * for a format it does not know */
uint32_t gfx_format_texel_size(uint32_t format);
/* Bytes a row of row_length texels takes */
uint32_t gfx_format_stride(uint32_t format, uint32_t row_length);
/* Texels a block is wide: 4 compressed, else 1 */
uint32_t gfx_format_block_size(uint32_t format);

/* Whether color and depth (either NULL, not both) make a framebuffer:
 * render targets of one level, of one size, layers and samples */
bool gfx_framebuffer_validate(const struct gfx_texture *color, const struct gfx_texture *depth);

RETRO_END_DECLS

#endif
