// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <vector>

#include "Common/CommonTypes.h"

#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/GfxRect.h"

namespace SW
{
class SWTexture final : public AbstractTexture
{
public:
  explicit SWTexture(const TextureConfig& tex_config);
  ~SWTexture();

  void CopyRectangleFromTexture(const AbstractTexture* src, const struct gfx_rect& src_rect,
                                u32 src_layer, u32 src_level, const struct gfx_rect& dst_rect,
                                u32 dst_layer, u32 dst_level);
  void ResolveFromTexture(const AbstractTexture* src, const struct gfx_rect& rect, u32 layer,
                          u32 level);
  void Load(u32 level, u32 width, u32 height, u32 row_length, const u8* buffer, size_t buffer_size,
            u32 layer);

  const u8* GetData(u32 layer, u32 level) const;
  u8* GetData(u32 layer, u32 level);

private:
  // Every layer's levels, one after the other
  u8* m_data = nullptr;
  size_t m_layer_size = 0;
  size_t m_level_offsets[16]{};
};

class SWStagingTexture final : public AbstractStagingTexture
{
public:
  explicit SWStagingTexture(StagingTextureType type, const TextureConfig& config);
  ~SWStagingTexture();

  void CopyFromTexture(const AbstractTexture* src, const struct gfx_rect& src_rect, u32 src_layer,
                       u32 src_level, const struct gfx_rect& dst_rect);
  void CopyToTexture(const struct gfx_rect& src_rect, AbstractTexture* dst,
                     const struct gfx_rect& dst_rect, u32 dst_layer, u32 dst_level);

  bool Map();
  void Unmap();
  void Flush();

  void SetMapStride(size_t stride) { m_map_stride = stride; }

private:
  u8* m_data = nullptr;
};

class SWFramebuffer final : public AbstractFramebuffer
{
public:
  explicit SWFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment,
                         AbstractTextureFormat color_format, AbstractTextureFormat depth_format,
                         u32 width, u32 height, u32 layers, u32 samples);
  ~SWFramebuffer() = default;

  static SWFramebuffer*
  Create(SWTexture* color_attachment, SWTexture* depth_attachment);
};

}  // namespace SW
