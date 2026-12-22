// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/TextureConfig.h"

class AbstractTexture
{
public:
  explicit AbstractTexture(const TextureConfig& c);

  void CopyRectangleFromTexture(const AbstractTexture* src,
                                const MathUtil::Rectangle<int>& src_rect, u32 src_layer,
                                u32 src_level, const MathUtil::Rectangle<int>& dst_rect,
                                u32 dst_layer, u32 dst_level);
  void ResolveFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& rect,
                          u32 layer, u32 level);
  void Load(u32 level, u32 width, u32 height, u32 row_length, const u8* buffer,
            size_t buffer_size, u32 layer = 0);
  // The backend's upload memory for a Load its caller writes in place: size bytes, rows
  // row_length texels apart, lent until CommitLoad, which uploads them. nullptr when the backend
  // lends none for it: the caller writes its own memory and Loads that.
  u8* LendLoad(u32 level, u32 width, u32 height, u32 row_length, size_t size, u32 layer = 0);
  void CommitLoad();

  // Hints to the backend that we have finished rendering to this texture, and it will be used
  // as a shader resource and sampled. For Vulkan, this transitions the image layout.
  void FinishedRendering();

  u32 GetWidth() const { return m_config.width; }
  u32 GetHeight() const { return m_config.height; }
  u32 GetLevels() const { return m_config.levels; }
  u32 GetLayers() const { return m_config.layers; }
  u32 GetSamples() const { return m_config.samples; }
  AbstractTextureFormat GetFormat() const { return m_config.format; }
  MathUtil::Rectangle<int> GetRect() const { return m_config.GetRect(); }
  MathUtil::Rectangle<int> GetMipRect(u32 level) const { return m_config.GetMipRect(level); }
  bool IsMultisampled() const { return m_config.IsMultisampled(); }
  bool Save(const std::string& filename, unsigned int level) const;

  static bool IsCompressedFormat(AbstractTextureFormat format);
  static bool IsDepthFormat(AbstractTextureFormat format);
  static bool IsStencilFormat(AbstractTextureFormat format);
  static bool IsCompatibleDepthAndColorFormats(AbstractTextureFormat depth_format,
                                               AbstractTextureFormat color_format);
  static u32 CalculateStrideForFormat(AbstractTextureFormat format, u32 row_length);
  static u32 GetTexelSizeForFormat(AbstractTextureFormat format);
  static u32 GetBlockSizeForFormat(AbstractTextureFormat format);

  const TextureConfig& GetConfig() const;

protected:
  const TextureConfig m_config;
};

/* Deletes a texture as the backend's own class; NULL is let be. */
void AbstractTextureDelete(AbstractTexture* texture);

/* What it asks of the backend in use (VideoCommon/GfxBackend.h) */

inline void AbstractTextureDelete(AbstractTexture* object)
{
  if (!object)
    return;
  g_gfx_ops->texture_delete(reinterpret_cast<struct gfx_texture*>(object));
}

inline void AbstractTexture::CopyRectangleFromTexture(const AbstractTexture* src,
                                                      const MathUtil::Rectangle<int>& src_rect,
                                                      u32 src_layer, u32 src_level,
                                                      const MathUtil::Rectangle<int>& dst_rect,
                                                      u32 dst_layer, u32 dst_level)
{
  g_gfx_ops->texture_copy_rectangle(
      reinterpret_cast<struct gfx_texture*>(this), reinterpret_cast<const struct gfx_texture*>(src),
      reinterpret_cast<const struct gfx_rect*>(&src_rect), src_layer, src_level,
      reinterpret_cast<const struct gfx_rect*>(&dst_rect), dst_layer, dst_level);
}

inline void AbstractTexture::ResolveFromTexture(const AbstractTexture* src,
                                                const MathUtil::Rectangle<int>& rect, u32 layer,
                                                u32 level)
{
  g_gfx_ops->texture_resolve(reinterpret_cast<struct gfx_texture*>(this),
                             reinterpret_cast<const struct gfx_texture*>(src),
                             reinterpret_cast<const struct gfx_rect*>(&rect), layer, level);
}

inline void AbstractTexture::Load(u32 level, u32 width, u32 height, u32 row_length,
                                  const u8* buffer, size_t buffer_size, u32 layer)
{
  g_gfx_ops->texture_load(reinterpret_cast<struct gfx_texture*>(this), level, width, height,
                          row_length, buffer, buffer_size, layer);
}

inline u8* AbstractTexture::LendLoad(u32 level, u32 width, u32 height, u32 row_length, size_t size,
                                     u32 layer)
{
  return g_gfx_ops->texture_lend_load(reinterpret_cast<struct gfx_texture*>(this), level, width,
                                      height, row_length, size, layer);
}

inline void AbstractTexture::CommitLoad()
{
  g_gfx_ops->texture_commit_load(reinterpret_cast<struct gfx_texture*>(this));
}

inline void AbstractTexture::FinishedRendering()
{
  g_gfx_ops->texture_finished_rendering(reinterpret_cast<struct gfx_texture*>(this));
}
