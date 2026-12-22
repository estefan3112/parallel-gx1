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

class AbstractTexture;
class AbstractStagingTexture;

// Whether the GPU is done with the last copy from or to staging, upload memory that stays
// mapped (m_persistent_map); never waits.
bool StagingTransferDone(const AbstractStagingTexture* staging);

class AbstractStagingTexture
{
public:
  explicit AbstractStagingTexture(StagingTextureType type, const TextureConfig& c);

  const TextureConfig& GetConfig() const { return m_config; }
  u32 GetWidth() const { return m_config.width; }
  u32 GetHeight() const { return m_config.height; }
  u32 GetLevels() const { return m_config.levels; }
  u32 GetLayers() const { return m_config.layers; }
  u32 GetSamples() const { return m_config.samples; }
  AbstractTextureFormat GetFormat() const { return m_config.format; }
  MathUtil::Rectangle<int> GetRect() const { return m_config.GetRect(); }
  StagingTextureType GetType() const { return m_type; }
  size_t GetTexelSize() const { return m_texel_size; }

  bool IsMapped() const { return m_map_pointer != nullptr; }
  char* GetMappedPointer() const { return m_map_pointer; }
  size_t GetMappedStride() const { return m_map_stride; }
  // Copies from the GPU texture object to the staging texture, which can be mapped/read by the CPU.
  // Both src_rect and dst_rect must be with within the bounds of the the specified textures.
  void CopyFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& src_rect,
                       u32 src_layer, u32 src_level, const MathUtil::Rectangle<int>& dst_rect);

  // Wrapper for copying a whole layer of a texture to a readback texture.
  // Assumes that the level of src texture and this texture have the same dimensions.
  void CopyFromTexture(const AbstractTexture* src, u32 src_layer = 0, u32 src_level = 0);

  // Copies from this staging texture to a GPU texture.
  // Both src_rect and dst_rect must be with within the bounds of the the specified textures.
  void CopyToTexture(const MathUtil::Rectangle<int>& src_rect, AbstractTexture* dst,
                     const MathUtil::Rectangle<int>& dst_rect, u32 dst_layer, u32 dst_level);

  // Wrapper for copying a whole layer of a texture to a readback texture.
  // Assumes that the level of src texture and this texture have the same dimensions.
  void CopyToTexture(AbstractTexture* dst, u32 dst_layer = 0, u32 dst_level = 0);

  // Maps the texture into the CPU address space, enabling it to read the contents.
  // The Map call may not perform synchronization. If the contents of the staging texture
  // has been updated by a CopyFromTexture call, you must call Flush() first.
  // If persistent mapping is supported in the backend, this may be a no-op.
  bool Map();

  // Unmaps the CPU-readable copy of the texture. May be a no-op on backends which
  // support persistent-mapped buffers.
  void Unmap();

  // Flushes pending writes from the CPU to the GPU, and reads from the GPU to the CPU.
  // This may cause a command buffer flush depending on if one has occurred between the last
  // call to CopyFromTexture()/CopyToTexture() and the Flush() call.
  void Flush();

  // Reads the specified rectangle from the staging texture to out_ptr, with the specified stride
  // (length in bytes of each row). CopyFromTexture must be called first. The contents of any
  // texels outside of the rectangle used for CopyFromTexture is undefined.
  void ReadTexels(const MathUtil::Rectangle<int>& rect, void* out_ptr, u32 out_stride);
  void ReadTexel(u32 x, u32 y, void* out_ptr);

  // Copies the texels from in_ptr to the staging texture, which can be read by the GPU, with the
  // specified stride (length in bytes of each row). After updating the staging texture with all
  // changes, call CopyToTexture() to update the GPU copy.
  void WriteTexel(u32 x, u32 y, const void* in_ptr);

  // Set by the backend. What the GPU signals once the last copy is done: a Vulkan fence counter
  // or a Direct3D 12 fence value, and for OpenGL the copy's sync object.
  u64 m_transfer_fence = 0;
  void* m_transfer_sync = nullptr;
  // Upload memory that Map() leaves mapped for good, so another thread may write it while the
  // GPU copies from another one; m_transfer_fence or m_transfer_sync tells when it is done.
  bool m_persistent_map = false;

protected:
  bool PrepareForAccess();

public:
  /* its data in one access, so it is laid out as gfx_staging_texture is */
  const StagingTextureType m_type;
  const TextureConfig m_config;
  const size_t m_texel_size;

  char* m_map_pointer = nullptr;
  size_t m_map_stride = 0;

  bool m_needs_flush = false;
};

/* Deletes a staging texture as the backend's own class; NULL is let be. */
void AbstractStagingTextureDelete(AbstractStagingTexture* staging_texture);

/* What it asks of the backend in use (VideoCommon/GfxBackend.h) */

inline void AbstractStagingTextureDelete(AbstractStagingTexture* object)
{
  if (!object)
    return;
  g_gfx_ops->staging_delete(reinterpret_cast<struct gfx_staging_texture*>(object));
}

inline void AbstractStagingTexture::CopyFromTexture(const AbstractTexture* src,
                                                    const MathUtil::Rectangle<int>& src_rect,
                                                    u32 src_layer, u32 src_level,
                                                    const MathUtil::Rectangle<int>& dst_rect)
{
  g_gfx_ops->staging_copy_from_texture(reinterpret_cast<struct gfx_staging_texture*>(this),
                                       reinterpret_cast<const struct gfx_texture*>(src),
                                       reinterpret_cast<const struct gfx_rect*>(&src_rect),
                                       src_layer, src_level,
                                       reinterpret_cast<const struct gfx_rect*>(&dst_rect));
}

inline void AbstractStagingTexture::CopyToTexture(const MathUtil::Rectangle<int>& src_rect,
                                                  AbstractTexture* dst,
                                                  const MathUtil::Rectangle<int>& dst_rect,
                                                  u32 dst_layer, u32 dst_level)
{
  g_gfx_ops->staging_copy_to_texture(reinterpret_cast<struct gfx_staging_texture*>(this),
                                     reinterpret_cast<const struct gfx_rect*>(&src_rect),
                                     reinterpret_cast<struct gfx_texture*>(dst),
                                     reinterpret_cast<const struct gfx_rect*>(&dst_rect), dst_layer,
                                     dst_level);
}

inline bool AbstractStagingTexture::Map()
{
  return g_gfx_ops->staging_map(reinterpret_cast<struct gfx_staging_texture*>(this));
}

inline void AbstractStagingTexture::Unmap()
{
  g_gfx_ops->staging_unmap(reinterpret_cast<struct gfx_staging_texture*>(this));
}

inline void AbstractStagingTexture::Flush()
{
  g_gfx_ops->staging_flush(reinterpret_cast<struct gfx_staging_texture*>(this));
}
