// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/AbstractTexture.h"

#include <algorithm>
#include <cstring>

#include "Common/Assert.h"
#include "Common/Image.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/GfxFormat.h"

AbstractTexture::AbstractTexture(const TextureConfig& c) : m_config(c)
{
}

bool AbstractTexture::Save(const std::string& filename, unsigned int level) const
{
  // We can't dump compressed textures currently (it would mean drawing them to a RGBA8
  // framebuffer, and saving that). TextureCache does not call Save for custom textures
  // anyway, so this is fine for now.
  ASSERT(!IsCompressedFormat(m_config.format));
  ASSERT(level < m_config.levels);
  // We can't copy from float (HDR) textures to RGBA8
  // (most other formats would probably fail as well)
  ASSERT(m_config.format != AbstractTextureFormat::RGBA16F);

  // Determine dimensions of image we want to save.
  u32 level_width = std::max(1u, m_config.width >> level);
  u32 level_height = std::max(1u, m_config.height >> level);

  // Use a temporary staging texture for the download. Certainly not optimal,
  // but this is not a frequently-executed code path..
  TextureConfig readback_texture_config(level_width, level_height, 1, 1, 1,
                                        AbstractTextureFormat::RGBA8, 0,
                                        AbstractTextureType::Texture_2DArray);
  auto readback_texture =
      g_gfx->CreateStagingTexture(StagingTextureType::Readback, readback_texture_config);
  if (!readback_texture)
    return false;

  // Copy to the readback texture's buffer.
  readback_texture->CopyFromTexture(this, 0, level);
  readback_texture->Flush();

  // Map it so we can encode it to the file.
  if (!readback_texture->Map())
    return false;

  return common_save_png(
      filename.c_str(), reinterpret_cast<const u8*>(readback_texture->GetMappedPointer()),
      level_width, level_height, static_cast<u32>(readback_texture->GetMappedStride()));
}

/* the format's facts are the backend interface's (VideoCommon/GfxFormat.h) */
bool AbstractTexture::IsCompressedFormat(AbstractTextureFormat format)
{
  return gfx_format_is_compressed(static_cast<uint32_t>(format));
}

bool AbstractTexture::IsDepthFormat(AbstractTextureFormat format)
{
  return gfx_format_is_depth(static_cast<uint32_t>(format));
}

bool AbstractTexture::IsStencilFormat(AbstractTextureFormat format)
{
  return gfx_format_is_stencil(static_cast<uint32_t>(format));
}

bool AbstractTexture::IsCompatibleDepthAndColorFormats(AbstractTextureFormat depth_format,
                                                       AbstractTextureFormat color_format)
{
  return gfx_format_depth_matches_color(static_cast<uint32_t>(depth_format),
                                        static_cast<uint32_t>(color_format));
}

u32 AbstractTexture::CalculateStrideForFormat(AbstractTextureFormat format, u32 row_length)
{
  return gfx_format_stride(static_cast<uint32_t>(format), row_length);
}

u32 AbstractTexture::GetTexelSizeForFormat(AbstractTextureFormat format)
{
  return gfx_format_texel_size(static_cast<uint32_t>(format));
}

u32 AbstractTexture::GetBlockSizeForFormat(AbstractTextureFormat format)
{
  return gfx_format_block_size(static_cast<uint32_t>(format));
}

const TextureConfig& AbstractTexture::GetConfig() const
{
  return m_config;
}
