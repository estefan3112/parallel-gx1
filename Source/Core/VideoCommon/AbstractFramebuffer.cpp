// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/AbstractFramebuffer.h"

#include <cstddef>

#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/GfxFormat.h"

AbstractFramebuffer::AbstractFramebuffer(AbstractTexture* color_attachment,
                                         AbstractTexture* depth_attachment,
                                         AbstractTextureFormat color_format,
                                         AbstractTextureFormat depth_format, u32 width, u32 height,
                                         u32 layers, u32 samples)
    : m_color_attachment(color_attachment), m_depth_attachment(depth_attachment),
      m_color_format(color_format), m_depth_format(depth_format), m_width(width), m_height(height),
      m_layers(layers), m_samples(samples)
{
  // (inside, where the protected members can be named)
  static_assert(offsetof(AbstractFramebuffer, m_mv_attachment) ==
                    offsetof(struct gfx_framebuffer, mv_attachment),
                "AbstractFramebuffer is laid out as gfx_framebuffer");
}

bool AbstractFramebuffer::ValidateConfig(const AbstractTexture* color_attachment,
                                         const AbstractTexture* depth_attachment)
{
  return gfx_framebuffer_validate(reinterpret_cast<const struct gfx_texture*>(color_attachment),
                                  reinterpret_cast<const struct gfx_texture*>(depth_attachment));
}

MathUtil::Rectangle<int> AbstractFramebuffer::GetRect() const
{
  return MathUtil::Rectangle<int>(0, 0, static_cast<int>(m_width), static_cast<int>(m_height));
}
