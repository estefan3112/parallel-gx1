// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/AbstractStagingTexture.h"

#include <algorithm>
#include <cstring>

#include "Common/Assert.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfig.h"

AbstractStagingTexture::AbstractStagingTexture(StagingTextureType type, const TextureConfig& c)
    : m_type(type), m_config(c), m_texel_size(AbstractTexture::GetTexelSizeForFormat(c.format))
{
}

void AbstractStagingTexture::CopyFromTexture(const AbstractTexture* src, u32 src_layer,
                                             u32 src_level)
{
  struct gfx_rect src_rect = src->GetConfig().GetMipRect(src_level);
  struct gfx_rect dst_rect = m_config.GetRect();
  CopyFromTexture(src, src_rect, src_layer, src_level, dst_rect);
}

void AbstractStagingTexture::CopyToTexture(AbstractTexture* dst, u32 dst_layer, u32 dst_level)
{
  struct gfx_rect src_rect = m_config.GetRect();
  struct gfx_rect dst_rect = dst->GetConfig().GetMipRect(dst_level);
  CopyToTexture(src_rect, dst, dst_rect, dst_layer, dst_level);
}

void AbstractStagingTexture::ReadTexels(const struct gfx_rect& rect, void* out_ptr, u32 out_stride)
{
  ASSERT(m_type != StagingTextureType::Upload);
  if (!PrepareForAccess())
    return;

  ASSERT(rect.left >= 0 && static_cast<u32>(rect.right) <= m_config.width && rect.top >= 0 &&
         static_cast<u32>(rect.bottom) <= m_config.height);

  // Offset pointer to point to start of region being copied out.
  const char* current_ptr = m_map_pointer;
  current_ptr += rect.top * m_map_stride;
  current_ptr += rect.left * m_texel_size;

  // Optimal path: same dimensions, same stride.
  if (rect.left == 0 && static_cast<u32>(rect.right) == m_config.width &&
      m_map_stride == out_stride)
  {
    std::memcpy(out_ptr, current_ptr, m_map_stride * gfx_rect_height(&rect));
    return;
  }

  size_t copy_size =
      std::min(static_cast<size_t>(gfx_rect_width(&rect) * m_texel_size), m_map_stride);
  int copy_height = gfx_rect_height(&rect);
  char* dst_ptr = static_cast<char*>(out_ptr);
  for (int row = 0; row < copy_height; row++)
  {
    std::memcpy(dst_ptr, current_ptr, copy_size);
    current_ptr += m_map_stride;
    dst_ptr += out_stride;
  }
}

void AbstractStagingTexture::ReadTexel(u32 x, u32 y, void* out_ptr)
{
  ASSERT(m_type != StagingTextureType::Upload);
  if (!PrepareForAccess())
    return;

  ASSERT(x < m_config.width && y < m_config.height);
  const char* src_ptr = m_map_pointer + y * m_map_stride + x * m_texel_size;
  std::memcpy(out_ptr, src_ptr, m_texel_size);
}

void AbstractStagingTexture::WriteTexel(u32 x, u32 y, const void* in_ptr)
{
  ASSERT(m_type != StagingTextureType::Readback);
  if (!PrepareForAccess())
    return;

  ASSERT(x < m_config.width && y < m_config.height);
  char* dest_ptr = m_map_pointer + y * m_map_stride + x * m_texel_size;
  std::memcpy(dest_ptr, in_ptr, m_texel_size);
}

bool AbstractStagingTexture::PrepareForAccess()
{
  if (m_needs_flush)
  {
    if (IsMapped())
      Unmap();
    Flush();
  }
  return IsMapped() || Map();
}

#ifdef HAVE_DEKO3D
extern "C" bool deko_transfer_done(uint64_t fence);
#endif
#ifdef HAS_VULKAN
extern "C" bool vulkan_is_fence_done(uint64_t fence);
#endif
#ifdef _WIN32
extern "C" bool dx12_fence_value_done(uint64_t value);
#endif
#ifdef HAS_OPENGL
namespace OGL
{
bool SyncDone(void* sync);
}
#endif

bool StagingTransferDone(const AbstractStagingTexture* staging)
{
#ifdef HAVE_DEKO3D
  if (g_video_backend_kind == VIDEO_BACKEND_DEKO3D)
    return deko_transfer_done(staging->m_transfer_fence);
#endif
  switch (g_backend_info.api_type)
  {
#ifdef HAS_VULKAN
  case API_TYPE_VULKAN:
    return vulkan_is_fence_done(staging->m_transfer_fence);
#endif
#ifdef _WIN32
  case API_TYPE_D3D:
    /* only Direct3D 12's upload memory stays mapped */
    return dx12_fence_value_done(staging->m_transfer_fence);
#endif
#ifdef HAS_OPENGL
  case API_TYPE_OPENGL:
    return OGL::SyncDone(staging->m_transfer_sync);
#endif
  default:
    return true;
  }
}
