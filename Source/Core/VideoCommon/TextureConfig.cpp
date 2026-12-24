// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/TextureConfig.h"

#include <retro_miscellaneous.h>

#include <tuple>

#include "VideoCommon/AbstractTexture.h"

bool TextureConfig::operator==(const TextureConfig& o) const
{
  return width == o.width && height == o.height && levels == o.levels && layers == o.layers &&
         samples == o.samples && format == o.format && flags == o.flags && type == o.type;
}

struct gfx_rect TextureConfig::GetRect() const
{
  return {0, 0, static_cast<int>(width), static_cast<int>(height)};
}

struct gfx_rect TextureConfig::GetMipRect(u32 level) const
{
  return {0, 0, static_cast<int>(MAX(width >> level, 1u)),
          static_cast<int>(MAX(height >> level, 1u))};
}

size_t TextureConfig::GetStride() const
{
  return AbstractTexture::CalculateStrideForFormat(format, width);
}

size_t TextureConfig::GetMipStride(u32 level) const
{
  return AbstractTexture::CalculateStrideForFormat(format, MAX(width >> level, 1u));
}
