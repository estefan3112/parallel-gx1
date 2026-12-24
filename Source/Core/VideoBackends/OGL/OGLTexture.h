// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Common/GL/GLExtensions/GLExtensions.h"

#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/GfxRect.h"

namespace OGL
{
class OGLTexture final : public AbstractTexture
{
public:
  explicit OGLTexture(const TextureConfig& tex_config, std::string_view name);
  ~OGLTexture();

  void CopyRectangleFromTexture(const AbstractTexture* src, const struct gfx_rect& src_rect,
                                u32 src_layer, u32 src_level, const struct gfx_rect& dst_rect,
                                u32 dst_layer, u32 dst_level);
  void ResolveFromTexture(const AbstractTexture* src, const struct gfx_rect& rect, u32 layer,
                          u32 level);
  void Load(u32 level, u32 width, u32 height, u32 row_length, const u8* buffer, size_t buffer_size,
            u32 layer);
  u8* LendLoad(u32 level, u32 width, u32 height, u32 row_length, size_t size, u32 layer);
  void CommitLoad();
  // The upload stream textures lend: gone before the context
  static void DestroyUploadBuffer();

  GLuint GetGLTextureId() const { return m_texId; }
  GLenum GetGLTarget() const
  {
    if (m_config.type == AbstractTextureType::Texture_2DArray)
    {
      if (m_config.IsMultisampled())
        return GL_TEXTURE_2D_MULTISAMPLE_ARRAY;
      else
        return GL_TEXTURE_2D_ARRAY;
    }
    else if (m_config.type == AbstractTextureType::Texture_2D)
    {
      if (m_config.IsMultisampled())
        return GL_TEXTURE_2D_MULTISAMPLE;
      else
        return GL_TEXTURE_2D;
    }
    else if (m_config.type == AbstractTextureType::Texture_CubeMap)
    {
      return GL_TEXTURE_CUBE_MAP;
    }

    return GL_TEXTURE_2D_ARRAY;
  }
  static GLenum GetGLInternalFormatForTextureFormat(AbstractTextureFormat format, bool storage);
  GLenum GetGLFormatForImageTexture() const;

private:
  void BlitFramebuffer(OGLTexture* srcentry, const struct gfx_rect& src_rect, u32 src_layer,
                       u32 src_level, const struct gfx_rect& dst_rect, u32 dst_layer,
                       u32 dst_level);

  GLuint m_texId;
  std::string m_name;
};

class OGLStagingTexture final : public AbstractStagingTexture
{
public:
  OGLStagingTexture() = delete;
  ~OGLStagingTexture();

  void CopyFromTexture(const AbstractTexture* src, const struct gfx_rect& src_rect, u32 src_layer,
                       u32 src_level, const struct gfx_rect& dst_rect);
  void CopyToTexture(const struct gfx_rect& src_rect, AbstractTexture* dst,
                     const struct gfx_rect& dst_rect, u32 dst_layer, u32 dst_level);

  bool Map();
  void Unmap();
  void Flush();

  static OGLStagingTexture* Create(StagingTextureType type,
                                                   const TextureConfig& config);

private:
  OGLStagingTexture(StagingTextureType type, const TextureConfig& config, GLenum target,
                    GLuint buffer_name, size_t buffer_size, char* map_ptr, size_t map_stride);

private:
  GLenum m_target;
  GLuint m_buffer_name;
  size_t m_buffer_size;
};

class OGLFramebuffer final : public AbstractFramebuffer
{
public:
  OGLFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment,
                 AbstractTextureFormat color_format, AbstractTextureFormat depth_format, u32 width,
                 u32 height, u32 layers, u32 samples, GLuint fbo);
  ~OGLFramebuffer();

  static OGLFramebuffer*
  Create(OGLTexture* color_attachment, OGLTexture* depth_attachment);

  GLuint GetFBO() const { return m_fbo; }
  void SetFBO(GLuint fbo) { m_fbo = fbo; }
  // Used for updating the dimensions of the system/window framebuffer.

protected:
  GLuint m_fbo;
};

// Whether the GPU passed a staging copy's sync object; never waits.
bool SyncDone(void* sync);

}  // namespace OGL
