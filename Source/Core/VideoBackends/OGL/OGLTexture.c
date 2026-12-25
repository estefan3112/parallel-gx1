/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/OGL/OGLTexture.h"

#include "Common/GL/GLUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoBackends/OGL/OGLStreamBuffer.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/VideoConfigC.h"

/* What textures lend for loads they write in place: a pixel unpack stream, mapped for good in
 * client memory. One load at a time is lent. */
#define UPLOAD_BUFFER_SIZE (32u * 1024u * 1024u)

static ogl_stream_buffer_t *s_upload_buffer;
static bool s_upload_buffer_tried;
static struct
{
   uint32_t offset;
   uint32_t size;
   uint32_t level;
   uint32_t layer;
   uint32_t width;
   uint32_t height;
   uint32_t row_length;
} s_lent_load;

static void texture_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s", what);
}

/* ---- the formats */

GLenum ogl_texture_internal_format(uint32_t format, bool storage)
{
   switch (format)
   {
      case GFX_TEXFMT_DXT1:
         return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
      case GFX_TEXFMT_DXT3:
         return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
      case GFX_TEXFMT_DXT5:
         return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
      case GFX_TEXFMT_BPTC:
         return GL_COMPRESSED_RGBA_BPTC_UNORM_ARB;
      case GFX_TEXFMT_RGBA8:
         return storage ? GL_RGBA8 : GL_RGBA;
      case GFX_TEXFMT_BGRA8:
         return storage ? GL_RGBA8 : GL_BGRA;
      case GFX_TEXFMT_RGB10_A2:
         return GL_RGB10_A2;
      case GFX_TEXFMT_RGBA16F:
         return GL_RGBA16F;
      case GFX_TEXFMT_RG16F:
         return GL_RG16F;
      case GFX_TEXFMT_R16:
         return GL_R16;
      case GFX_TEXFMT_R32F:
         return GL_R32F;
      case GFX_TEXFMT_D16:
         return GL_DEPTH_COMPONENT16;
      case GFX_TEXFMT_D24_S8:
         return GL_DEPTH24_STENCIL8;
      case GFX_TEXFMT_D32F:
         return GL_DEPTH_COMPONENT32F;
      case GFX_TEXFMT_D32F_S8:
         return GL_DEPTH32F_STENCIL8;
      default:
         texture_alert("Unhandled texture format.");
         return storage ? GL_RGBA8 : GL_RGBA;
   }
}

/* The format of the data a texture is loaded from or read as; the compressed ones have none */
static GLenum data_format(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_RGBA8:
         return GL_RGBA;
      case GFX_TEXFMT_BGRA8:
         return GL_BGRA;
      case GFX_TEXFMT_RGB10_A2:
         return GL_RGB10_A2;
      case GFX_TEXFMT_RGBA16F:
         return GL_RGBA16F;
      case GFX_TEXFMT_RG16F:
         return GL_RG;
      case GFX_TEXFMT_R16:
      case GFX_TEXFMT_R32F:
         return GL_RED;
      case GFX_TEXFMT_D16:
      case GFX_TEXFMT_D32F:
         return GL_DEPTH_COMPONENT;
      case GFX_TEXFMT_D24_S8:
      case GFX_TEXFMT_D32F_S8:
         return GL_DEPTH_STENCIL;
      default:
         return GL_UNSIGNED_BYTE;
   }
}

/* and its type */
static GLenum data_type(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_RGBA8:
      case GFX_TEXFMT_BGRA8:
         return GL_UNSIGNED_BYTE;
      case GFX_TEXFMT_RGB10_A2:
         return GL_UNSIGNED_INT_2_10_10_10_REV;
      case GFX_TEXFMT_RGBA16F:
      case GFX_TEXFMT_RG16F:
         return GL_HALF_FLOAT;
      case GFX_TEXFMT_R16:
         return GL_UNSIGNED_SHORT;
      case GFX_TEXFMT_R32F:
         return GL_FLOAT;
      case GFX_TEXFMT_D16:
         return GL_UNSIGNED_SHORT;
      case GFX_TEXFMT_D24_S8:
         return GL_UNSIGNED_INT_24_8;
      case GFX_TEXFMT_D32F:
         return GL_FLOAT;
      case GFX_TEXFMT_D32F_S8:
         return GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
      default:
         return GL_UNSIGNED_BYTE;
   }
}

static GLenum texture_target(const struct gfx_texture_config *config)
{
   if (config->type == GFX_TEXTYPE_2D)
      return config->samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
   if (config->type == GFX_TEXTYPE_CUBE_MAP)
      return GL_TEXTURE_CUBE_MAP;
   return config->samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE_ARRAY : GL_TEXTURE_2D_ARRAY;
}

/* Staging buffers stay mapped with ARB_buffer_storage, with ARB_shader_image_load_store for
 * glMemoryBarrier and ARB_sync to know the GPU is done with a copy before the CPU reads it */
static bool staging_is_persistent(void)
{
   return g_ogl_config.bSupportsGLBufferStorage && g_ogl_config.bSupportsImageLoadStore
      && g_ogl_config.bSupportsGLSync;
}

/* ---- textures */

static struct gfx_texture *ogl_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   const bool multisampled      = config->samples > 1;
   const GLenum internal_format = ogl_texture_internal_format(config->format, true);
   ogl_texture_t *texture       = (ogl_texture_t*)malloc(sizeof(*texture));
   GLenum target;
   (void)self;
   if (!texture)
      return NULL;
   texture->base.config = *config;
   texture->target      = target = texture_target(config);

   glGenTextures(1, &texture->id);
   glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
   glBindTexture(target, texture->id);
   if (name_len && g_backend_info.bSupportsSettingObjectNames)
      glObjectLabel(GL_TEXTURE, texture->id, (GLsizei)name_len, name);
   glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, (GLint)config->levels - 1);

   if (g_ogl_config.bSupportsTextureStorage && config->type == GFX_TEXTYPE_CUBE_MAP)
      glTexStorage2D(target, config->levels, internal_format, config->width, config->height);
   else if (multisampled)
   {
      const bool storage = g_ogl_config.SupportedMultisampleTexStorage != OGL_MS_TEX_STORAGE_NONE;
      if (config->type == GFX_TEXTYPE_2D_ARRAY)
      {
         if (storage)
            glTexStorage3DMultisample(target, config->samples, internal_format, config->width,
                  config->height, config->layers, GL_FALSE);
         else
            glTexImage3DMultisample(target, config->samples, internal_format, config->width,
                  config->height, config->layers, GL_FALSE);
      }
      else if (config->type == GFX_TEXTYPE_2D)
      {
         if (storage)
            glTexStorage2DMultisample(target, config->samples, internal_format, config->width,
                  config->height, GL_FALSE);
         else
            glTexImage2DMultisample(target, config->samples, internal_format, config->width,
                  config->height, GL_FALSE);
      }
   }
   else if (g_ogl_config.bSupportsTextureStorage)
   {
      if (config->type == GFX_TEXTYPE_2D_ARRAY)
         glTexStorage3D(target, config->levels, internal_format, config->width, config->height,
               config->layers);
      else if (config->type == GFX_TEXTYPE_2D)
         glTexStorage2D(target, config->levels, internal_format, config->width, config->height);
   }

   if ((config->flags & GFX_TEXFLAG_RENDER_TARGET) && !g_ogl_config.bSupportsTextureStorage
         && !multisampled)
   {
      uint32_t level;
      for (level = 0; level < config->levels; level++)
         glTexImage3D(target, level, internal_format, MAX(config->width >> level, 1u),
               MAX(config->height >> level, 1u), config->layers, 0, data_format(config->format),
               data_type(config->format), NULL);
   }
   return &texture->base;
}

static void ogl_texture_delete(struct gfx_texture *base)
{
   ogl_texture_t *texture = (ogl_texture_t*)base;
   if (!texture)
      return;
   ogl_unbind_texture(base);
   glDeleteTextures(1, &texture->id);
   free(texture);
}

static void texture_blit(ogl_texture_t *dst, const ogl_texture_t *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   ogl_bind_shared_read_framebuffer();
   glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, src->id, src_level,
         src_layer);
   ogl_bind_shared_draw_framebuffer();
   glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, dst->id, dst_level,
         dst_layer);

   /* the scissor test, which is on otherwise, clips a blit too */
   glDisable(GL_SCISSOR_TEST);
   glBlitFramebuffer(src_rect->left, src_rect->top, src_rect->right, src_rect->bottom,
         dst_rect->left, dst_rect->top, dst_rect->right, dst_rect->bottom, GL_COLOR_BUFFER_BIT,
         GL_NEAREST);
   glEnable(GL_SCISSOR_TEST);

   ogl_restore_framebuffer_binding();
}

static void ogl_texture_copy_rectangle(struct gfx_texture *base, const struct gfx_texture *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   ogl_texture_t *texture       = (ogl_texture_t*)base;
   const ogl_texture_t *source  = (const ogl_texture_t*)src;
   if (g_ogl_config.bSupportsCopySubImage)
      glCopyImageSubData(source->id, source->target, src_level, src_rect->left, src_rect->top,
            src_layer, texture->id, texture->target, dst_level, dst_rect->left, dst_rect->top,
            dst_layer, gfx_rect_width(dst_rect), gfx_rect_height(dst_rect), 1);
   else
      texture_blit(texture, source, src_rect, src_layer, src_level, dst_rect, dst_layer,
            dst_level);
}

static void ogl_texture_resolve(struct gfx_texture *base, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   texture_blit((ogl_texture_t*)base, (const ogl_texture_t*)src, rect, layer, level, rect,
         layer, level);
}

static void ogl_texture_load(struct gfx_texture *base, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   ogl_texture_t *texture                  = (ogl_texture_t*)base;
   const struct gfx_texture_config *config = &base->config;
   const GLenum target                     = texture->target;
   const GLenum internal_format = ogl_texture_internal_format(config->format, false);
   const uint32_t expected_width           = MAX(1u, config->width >> level);
   const uint32_t expected_height          = MAX(1u, config->height >> level);
   const bool storage                      = g_ogl_config.bSupportsTextureStorage;

   if (level >= config->levels)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Texture only has %u levels, can't update level %u", config->levels, level);
   if (layer >= config->layers)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Texture only has %u layer, can't update layer %u", config->layers, layer);
   if (width != expected_width || height != expected_height)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Size of level %u must be %ux%u, but %ux%u requested", level, expected_width,
            expected_height, width, height);

   glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
   glBindTexture(target, texture->id);

   if (row_length != width)
      glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);

   if (gfx_format_is_compressed(config->format))
   {
      const GLsizei size = (GLsizei)buffer_size;
      if (config->type == GFX_TEXTYPE_CUBE_MAP)
      {
         if (storage)
            glCompressedTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, level, 0, 0, width,
                  height, internal_format, size, buffer);
         else
            glCompressedTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, level,
                  internal_format, width, height, 0, size, buffer);
      }
      else if (config->type == GFX_TEXTYPE_2D)
      {
         if (storage)
            glCompressedTexSubImage2D(target, level, 0, 0, width, height, internal_format, size,
                  buffer);
         else
            glCompressedTexImage2D(target, level, internal_format, width, height, 0, size,
                  buffer);
      }
      else if (config->type == GFX_TEXTYPE_2D_ARRAY)
      {
         if (storage)
            glCompressedTexSubImage3D(target, level, 0, 0, layer, width, height, 1,
                  internal_format, size, buffer);
         else
            glCompressedTexImage3D(target, level, internal_format, width, height, 1, 0, size,
                  buffer);
      }
      else
         texture_alert("Failed to handle compressed texture load - unhandled type");
   }
   else
   {
      const GLenum format = data_format(config->format);
      const GLenum type   = data_type(config->format);
      if (config->type == GFX_TEXTYPE_CUBE_MAP)
      {
         if (storage)
            glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, level, 0, 0, width, height,
                  format, type, buffer);
         else
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, level, internal_format, width,
                  height, 0, format, type, buffer);
      }
      else if (config->type == GFX_TEXTYPE_2D)
      {
         if (storage)
            glTexSubImage2D(target, level, 0, 0, width, height, format, type, buffer);
         else
            glTexImage2D(target, level, internal_format, width, height, 0, format, type,
                  buffer);
      }
      else if (config->type == GFX_TEXTYPE_2D_ARRAY)
      {
         if (storage)
            glTexSubImage3D(target, level, 0, 0, layer, width, height, 1, format, type, buffer);
         else
            glTexImage3D(target, level, internal_format, width, height, 1, 0, format, type,
                  buffer);
      }
      else
         texture_alert("Failed to handle texture load - unhandled type");
   }

   if (row_length != width)
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

void ogl_texture_destroy_upload_buffer(void)
{
   ogl_stream_buffer_destroy(s_upload_buffer);
   s_upload_buffer       = NULL;
   s_upload_buffer_tried = false;
}

static uint8_t *ogl_texture_lend_load(struct gfx_texture *base, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   const struct gfx_texture_config *config = &base->config;
   uint8_t *mapped;
   uint32_t offset;

   if (gfx_format_is_compressed(config->format) || !g_ogl_config.bSupportsTextureStorage
         || config->type == GFX_TEXTYPE_CUBE_MAP || level >= config->levels
         || layer >= config->layers || width != MAX(1u, config->width >> level)
         || height != MAX(1u, config->height >> level) || size > UPLOAD_BUFFER_SIZE / 4)
      return NULL;

   if (!s_upload_buffer_tried)
   {
      s_upload_buffer_tried = true;
      s_upload_buffer       = ogl_stream_buffer_create_persistent_client(GL_PIXEL_UNPACK_BUFFER,
            UPLOAD_BUFFER_SIZE);
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   }
   if (!s_upload_buffer)
      return NULL;

   mapped = ogl_stream_buffer_map_aligned(s_upload_buffer, (uint32_t)size, 4, &offset);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   s_lent_load.offset     = offset;
   s_lent_load.size       = (uint32_t)size;
   s_lent_load.level      = level;
   s_lent_load.layer      = layer;
   s_lent_load.width      = width;
   s_lent_load.height     = height;
   s_lent_load.row_length = row_length;
   return mapped;
}

static void ogl_texture_commit_load(struct gfx_texture *base)
{
   ogl_texture_t *texture = (ogl_texture_t*)base;
   const GLenum target    = texture->target;
   const GLenum format    = data_format(base->config.format);
   const GLenum type      = data_type(base->config.format);
   const void *offset     = (const void*)(uintptr_t)s_lent_load.offset;

   ogl_stream_buffer_unmap(s_upload_buffer, s_lent_load.size);

   glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
   glBindTexture(target, texture->id);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, s_upload_buffer->buffer);
   if (s_lent_load.row_length != s_lent_load.width)
      glPixelStorei(GL_UNPACK_ROW_LENGTH, s_lent_load.row_length);

   if (base->config.type == GFX_TEXTYPE_2D)
      glTexSubImage2D(target, s_lent_load.level, 0, 0, s_lent_load.width, s_lent_load.height,
            format, type, offset);
   else
      glTexSubImage3D(target, s_lent_load.level, 0, 0, s_lent_load.layer, s_lent_load.width,
            s_lent_load.height, 1, format, type, offset);

   if (s_lent_load.row_length != s_lent_load.width)
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

/* ---- staging textures */

static struct gfx_staging_texture *ogl_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   const size_t stride       = gfx_format_stride(config->format, config->width);
   const size_t buffer_size  = stride * config->height;
   const GLenum target       = type == GFX_STAGING_READBACK ? GL_PIXEL_PACK_BUFFER :
      GL_PIXEL_UNPACK_BUFFER;
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)calloc(1, sizeof(*staging));
   char *pointer             = NULL;
   (void)self;
   if (!staging)
      return NULL;

   glGenBuffers(1, &staging->buffer);
   glBindBuffer(target, staging->buffer);

   /* buffer storage where there is, which needs no map and unmap */
   if (staging_is_persistent())
   {
      GLenum buffer_flags;
      GLenum map_flags;
      if (type == GFX_STAGING_READBACK)
      {
         /* read by the CPU only: kept where its reads are cached */
         buffer_flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_CLIENT_STORAGE_BIT;
         map_flags    = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT;
      }
      else if (type == GFX_STAGING_UPLOAD)
      {
         buffer_flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
         map_flags    = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_FLUSH_EXPLICIT_BIT;
      }
      else
      {
         buffer_flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
         map_flags    = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
      }
      glBufferStorage(target, buffer_size, NULL, buffer_flags);
      pointer = (char*)glMapBufferRange(target, 0, buffer_size, map_flags);
   }
   else
      /* mapped each time */
      glBufferData(target, buffer_size, NULL,
            type == GFX_STAGING_READBACK ? GL_STREAM_READ : GL_STREAM_DRAW);
   glBindBuffer(target, 0);

   staging->base.type           = type;
   staging->base.config         = *config;
   staging->base.texel_size     = gfx_format_texel_size(config->format);
   staging->base.map_pointer    = pointer;
   staging->base.map_stride     = stride;
   staging->base.persistent_map = pointer && type == GFX_STAGING_UPLOAD;
   staging->target              = target;
   staging->buffer_size         = buffer_size;
   return &staging->base;
}

static void ogl_staging_delete(struct gfx_staging_texture *base)
{
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)base;
   if (!staging)
      return;
   if (base->transfer_sync)
      glDeleteSync((GLsync)base->transfer_sync);
   if (base->map_pointer)
   {
      glBindBuffer(GL_PIXEL_PACK_BUFFER, staging->buffer);
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   }
   if (staging->buffer != 0)
      glDeleteBuffers(1, &staging->buffer);
   free(staging);
}

static void ogl_staging_unmap(struct gfx_staging_texture *base)
{
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)base;
   /* nothing to do for a buffer mapped for good */
   if (!base->map_pointer || staging_is_persistent())
      return;
   glBindBuffer(staging->target, staging->buffer);
   glUnmapBuffer(staging->target);
   glBindBuffer(staging->target, 0);
   base->map_pointer = NULL;
}

/* A fence the GPU passes when it is done with the copy just sent */
static void staging_fence(struct gfx_staging_texture *base)
{
   if (base->transfer_sync)
      glDeleteSync((GLsync)base->transfer_sync);
   base->transfer_sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   glFlush();
}

static void ogl_staging_copy_from_texture(struct gfx_staging_texture *base,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)base;
   const ogl_texture_t *texture   = (const ogl_texture_t*)src;
   const uint32_t format          = src->config.format;
   const bool persistent          = staging_is_persistent();
   const size_t dst_offset        = dst_rect->top * base->map_stride
      + dst_rect->left * base->texel_size;

   /* not written while mapped, unless mapped for good */
   if (!persistent)
      ogl_staging_unmap(base);

   glBindBuffer(GL_PIXEL_PACK_BUFFER, staging->buffer);
   glPixelStorei(GL_PACK_ROW_LENGTH, base->config.width);

   if (g_ogl_config.bSupportsTextureSubImage)
      glGetTextureSubImage(texture->id, src_level, src_rect->left, src_rect->top, src_layer,
            gfx_rect_width(src_rect), gfx_rect_height(src_rect), 1, data_format(format),
            data_type(format), (GLsizei)(staging->buffer_size - dst_offset), (void*)dst_offset);
   else
   {
      /* through the shared framebuffer */
      ogl_bind_shared_read_framebuffer();
      if (gfx_format_is_depth(format))
      {
         glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0);
         glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, texture->id,
               src_level, src_layer);
      }
      else
      {
         glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture->id,
               src_level, src_layer);
         glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, 0, 0, 0);
      }
      glReadPixels(src_rect->left, src_rect->top, gfx_rect_width(src_rect),
            gfx_rect_height(src_rect), data_format(format), data_type(format),
            (void*)dst_offset);
      ogl_restore_framebuffer_binding();
   }

   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

   if (persistent)
   {
      if (base->transfer_sync)
      {
         glDeleteSync((GLsync)base->transfer_sync);
         base->transfer_sync = NULL;
      }
      glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
      staging_fence(base);
   }
   base->needs_flush = true;
}

static void ogl_staging_copy_to_texture(struct gfx_staging_texture *base,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)base;
   const ogl_texture_t *texture   = (const ogl_texture_t*)dst;
   const uint32_t format          = dst->config.format;
   const bool persistent          = staging_is_persistent();
   const size_t src_offset        = src_rect->top * base->map_stride
      + src_rect->left * base->texel_size;
   const size_t copy_size         = gfx_rect_height(src_rect) * base->map_stride;
   (void)dst_level;

   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, staging->buffer);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, base->config.width);

   if (!persistent)
   {
      /* not read while mapped */
      if (base->map_pointer)
      {
         glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
         base->map_pointer = NULL;
      }
   }
   else
   {
      /* its mapping is not coherent: what was written is flushed */
      if (base->type == GFX_STAGING_UPLOAD)
         glFlushMappedBufferRange(GL_PIXEL_UNPACK_BUFFER, src_offset, copy_size);
      glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
   }

   glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
   glBindTexture(texture->target, texture->id);
   glTexSubImage3D(texture->target, 0, dst_rect->left, dst_rect->top, dst_layer,
         gfx_rect_width(dst_rect), gfx_rect_height(dst_rect), 1, data_format(format),
         data_type(format), (void*)src_offset);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);

   if (persistent)
      staging_fence(base);
   base->needs_flush = true;
}

static void ogl_staging_flush(struct gfx_staging_texture *base)
{
   /* without buffer storage the transfer happens when it is mapped, and there is no sync */
   if (base->transfer_sync)
   {
      glClientWaitSync((GLsync)base->transfer_sync, 0, GL_TIMEOUT_IGNORED);
      glDeleteSync((GLsync)base->transfer_sync);
      base->transfer_sync = NULL;
   }
   base->needs_flush = false;
}

static bool ogl_staging_map(struct gfx_staging_texture *base)
{
   ogl_staging_texture_t *staging = (ogl_staging_texture_t*)base;
   GLenum flags;
   if (base->map_pointer)
      return true;

   /* the slow way: mapped now, unmapped later */
   if (base->type == GFX_STAGING_READBACK)
      flags = GL_MAP_READ_BIT;
   else if (base->type == GFX_STAGING_UPLOAD)
      flags = GL_MAP_WRITE_BIT;
   else
      flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT;
   glBindBuffer(staging->target, staging->buffer);
   base->map_pointer = (char*)glMapBufferRange(staging->target, 0, staging->buffer_size, flags);
   glBindBuffer(staging->target, 0);
   return base->map_pointer != NULL;
}

bool ogl_sync_done(void *sync)
{
   GLenum result;
   if (!sync)
      return true;
   result = glClientWaitSync((GLsync)sync, 0, 0);
   return result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED;
}

/* ---- framebuffers */

static void framebuffer_attach(GLenum attachment, const ogl_texture_t *texture)
{
   if (texture->base.config.layers > 1)
      glFramebufferTexture(GL_FRAMEBUFFER, attachment, texture->id, 0);
   else
      glFramebufferTextureLayer(GL_FRAMEBUFFER, attachment, texture->id, 0, 0);
}

static struct gfx_framebuffer *ogl_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   const struct gfx_texture *either = color ? color : depth;
   /* draws go to the colour attachment, if there is one */
   const GLenum draw_buffer         = color ? GL_COLOR_ATTACHMENT0 : GL_NONE;
   ogl_framebuffer_t *framebuffer;
   (void)self;
   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   framebuffer = (ogl_framebuffer_t*)calloc(1, sizeof(*framebuffer));
   if (!framebuffer)
      return NULL;
   framebuffer->base.color_attachment = color;
   framebuffer->base.depth_attachment = depth;
   framebuffer->base.color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.width            = either->config.width;
   framebuffer->base.height           = either->config.height;
   framebuffer->base.layers           = either->config.layers;
   framebuffer->base.samples          = either->config.samples;

   glGenFramebuffers(1, &framebuffer->fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, framebuffer->fbo);
   if (color)
      framebuffer_attach(GL_COLOR_ATTACHMENT0, (const ogl_texture_t*)color);
   if (depth)
      framebuffer_attach(gfx_format_is_stencil(depth->config.format) ?
            GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, (const ogl_texture_t*)depth);
   glDrawBuffers(color ? 1 : 0, &draw_buffer);

   ogl_restore_framebuffer_binding();
   return &framebuffer->base;
}

static void ogl_framebuffer_delete(struct gfx_framebuffer *base)
{
   ogl_framebuffer_t *framebuffer = (ogl_framebuffer_t*)base;
   if (!framebuffer)
      return;
   ogl_forget_framebuffer(framebuffer->fbo);
   glDeleteFramebuffers(1, &framebuffer->fbo);
   free(framebuffer);
}

void ogl_texture_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture            = ogl_create_texture;
   ops->create_staging_texture    = ogl_create_staging_texture;
   ops->create_framebuffer        = ogl_create_framebuffer;
   ops->texture_delete            = ogl_texture_delete;
   ops->texture_copy_rectangle    = ogl_texture_copy_rectangle;
   ops->texture_resolve           = ogl_texture_resolve;
   ops->texture_load              = ogl_texture_load;
   ops->texture_lend_load         = ogl_texture_lend_load;
   ops->texture_commit_load       = ogl_texture_commit_load;
   ops->staging_delete            = ogl_staging_delete;
   ops->staging_copy_from_texture = ogl_staging_copy_from_texture;
   ops->staging_copy_to_texture   = ogl_staging_copy_to_texture;
   ops->staging_map               = ogl_staging_map;
   ops->staging_unmap             = ogl_staging_unmap;
   ops->staging_flush             = ogl_staging_flush;
   ops->framebuffer_delete        = ogl_framebuffer_delete;
}
