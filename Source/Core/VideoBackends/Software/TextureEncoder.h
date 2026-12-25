// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/TextureCacheBase.h"

namespace TextureEncoder
{
void Encode(struct gfx_staging_texture* dst, const efb_copy_params& params, u32 native_width,
            u32 bytes_per_row, u32 num_blocks_y, u32 memory_stride, const struct gfx_rect& src_rect,
            bool scale_by_half, float y_scale, float gamma);
}
