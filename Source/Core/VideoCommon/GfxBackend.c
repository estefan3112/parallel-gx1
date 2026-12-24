/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the backend interface knows of textures' formats and of a
 * framebuffer's attachments, for backends in either language
 * (VideoCommon/GfxFormat.h), and which backend is in use
 * (VideoCommon/VideoBackendKind.h). */

#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/VideoBackendKind.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

enum VideoBackendKind g_video_backend_kind = VIDEO_BACKEND_NULL;

static void gfx_format_unhandled(uint32_t format)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Unhandled texture format %u.", (unsigned)format);
}

bool gfx_format_is_compressed(uint32_t format)
{
   return format == GFX_TEXFMT_DXT1 || format == GFX_TEXFMT_DXT3 || format == GFX_TEXFMT_DXT5
      || format == GFX_TEXFMT_BPTC;
}

bool gfx_format_is_depth(uint32_t format)
{
   return format == GFX_TEXFMT_D16 || format == GFX_TEXFMT_D24_S8 || format == GFX_TEXFMT_D32F
      || format == GFX_TEXFMT_D32F_S8;
}

bool gfx_format_is_stencil(uint32_t format)
{
   return format == GFX_TEXFMT_D24_S8 || format == GFX_TEXFMT_D32F_S8;
}

bool gfx_format_depth_matches_color(uint32_t depth_format, uint32_t color_format)
{
   switch (depth_format)
   {
      case GFX_TEXFMT_D16:
         return color_format == GFX_TEXFMT_R16;
      case GFX_TEXFMT_D32F:
         return color_format == GFX_TEXFMT_R32F;
      default:
         return false;
   }
}

uint32_t gfx_format_texel_size(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_DXT1:
         return 8;
      case GFX_TEXFMT_DXT3:
      case GFX_TEXFMT_DXT5:
      case GFX_TEXFMT_BPTC:
         return 16;
      case GFX_TEXFMT_R16:
      case GFX_TEXFMT_D16:
         return 2;
      case GFX_TEXFMT_RGBA8:
      case GFX_TEXFMT_BGRA8:
      case GFX_TEXFMT_RGB10_A2:
      case GFX_TEXFMT_D24_S8:
      case GFX_TEXFMT_R32F:
      case GFX_TEXFMT_D32F:
      case GFX_TEXFMT_RG16F:
         return 4;
      case GFX_TEXFMT_D32F_S8:
      case GFX_TEXFMT_RGBA16F:
         return 8;
      default:
         gfx_format_unhandled(format);
         return 0;
   }
}

uint32_t gfx_format_stride(uint32_t format, uint32_t row_length)
{
   /* a compressed format's row is of blocks four texels wide */
   if (gfx_format_is_compressed(format))
      return (row_length / 4 ? row_length / 4 : 1) * gfx_format_texel_size(format);
   return row_length * gfx_format_texel_size(format);
}

uint32_t gfx_format_block_size(uint32_t format)
{
   return gfx_format_is_compressed(format) ? 4 : 1;
}

/* A render target of one level */
static bool gfx_attachment_ok(const struct gfx_texture *texture)
{
   return (texture->config.flags & GFX_TEXFLAG_RENDER_TARGET) && texture->config.levels == 1;
}

bool gfx_framebuffer_validate(const struct gfx_texture *color, const struct gfx_texture *depth)
{
   if (!color && !depth)
      return false;
   if ((color && !gfx_attachment_ok(color)) || (depth && !gfx_attachment_ok(depth)))
      return false;
   /* both, of one size, layers and samples */
   if (color && depth
         && (color->config.width != depth->config.width
            || color->config.height != depth->config.height
            || color->config.layers != depth->config.layers
            || color->config.samples != depth->config.samples))
      return false;
   return true;
}
