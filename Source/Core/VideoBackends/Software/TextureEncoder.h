/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SW_TEXTURE_ENCODER_H
#define SW_TEXTURE_ENCODER_H

#include <boolean.h>

#include "Common/CommonTypes.h"

struct efb_copy_params;
struct gfx_rect;
struct gfx_staging_texture;

/* Encodes a copy of the software renderer's EFB as the console has it in RAM, into what it is read
 * back through: num_rows rows of blocks, of bytes_per_row each and memory_stride apart */
void sw_texture_encoder_encode(struct gfx_staging_texture *dst,
      const struct efb_copy_params *params, u32 bytes_per_row, u32 num_rows, u32 memory_stride,
      const struct gfx_rect *src_rect, bool scale_by_half, float y_scale, float gamma);

#endif
