/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureFormats.h"

#include <stddef.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

struct texture_format_layout
{
   u8 nibbles; /* of a texel; 0 where there is no such format */
   u8 width;   /* of a block, in texels */
   u8 height;
   const char *name;
};

static const struct texture_format_layout texture_layouts[16] = {
      {1, 8, 8, "I4"},
      {2, 8, 4, "I8"},
      {2, 8, 4, "IA4"},
      {4, 4, 4, "IA8"},
      {4, 4, 4, "RGB565"},
      {4, 4, 4, "RGB5A3"},
      {8, 4, 4, "RGBA8"},
      {0, 0, 0, NULL},
      {1, 8, 8, "C4"},
      {2, 8, 4, "C8"},
      {4, 4, 4, "C14X2"},
      {0, 0, 0, NULL},
      {0, 0, 0, NULL},
      {0, 0, 0, NULL},
      {1, 8, 8, "CMPR"},
      {4, 16, 1, NULL} /* XFB */
};

#define NO_FORMAT 0xff

/* EFB copies' formats: XFB (15) apart, they go up to GB8 */
static const u8 efb_copy_formats[16] = {
      TEXTURE_FORMAT_I4,     /* R4 */
      TEXTURE_FORMAT_I8,     /* R8, 0x1 */
      TEXTURE_FORMAT_IA4,    /* RA4 */
      TEXTURE_FORMAT_IA8,    /* RA8 */
      TEXTURE_FORMAT_RGB565, /* RGB565 */
      TEXTURE_FORMAT_RGB5A3, /* RGB5A3 */
      TEXTURE_FORMAT_RGBA8,  /* RGBA8 */
      TEXTURE_FORMAT_I8,     /* A8 */
      TEXTURE_FORMAT_I8,     /* R8 */
      TEXTURE_FORMAT_I8,     /* G8 */
      TEXTURE_FORMAT_I8,     /* B8 */
      TEXTURE_FORMAT_IA8,    /* RG8 */
      TEXTURE_FORMAT_IA8,    /* GB8 */
      NO_FORMAT, NO_FORMAT,
      TEXTURE_FORMAT_XFB     /* XFB */
};

static bool texture_format_check(TextureFormat format, const char *what)
{
   if (format < ARRAY_SIZE(texture_layouts) && texture_layouts[format].nibbles)
      return true;
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Invalid Texture Format %u! (%s)", (unsigned)format, what);
   return false;
}

static bool efb_copy_check(EFBCopyFormat format, const char *what)
{
   if (format < ARRAY_SIZE(efb_copy_formats) && efb_copy_formats[format] != NO_FORMAT)
      return true;
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Invalid EFB Copy Format %u! (%s)", (unsigned)format, what);
   return false;
}

int texture_format_texel_nibbles(TextureFormat format)
{
   if (!texture_format_check(format, "texel size"))
      return 1;
   return texture_layouts[format].nibbles;
}

int texture_format_size(int width, int height, TextureFormat format)
{
   return (width * height * texture_format_texel_nibbles(format)) / 2;
}

int texture_format_block_width(TextureFormat format)
{
   if (!texture_format_check(format, "block width"))
      return 8;
   return texture_layouts[format].width;
}

int texture_format_block_height(TextureFormat format)
{
   if (!texture_format_check(format, "block height"))
      return 4;
   return texture_layouts[format].height;
}

int texture_format_palette_size(TextureFormat format)
{
   switch (format)
   {
      case TEXTURE_FORMAT_C4:
         return 16 * 2;
      case TEXTURE_FORMAT_C8:
         return 256 * 2;
      case TEXTURE_FORMAT_C14X2:
         return 16384 * 2;
      default:
         break;
   }
   return 0;
}

const char *texture_format_name(TextureFormat format)
{
   const char *name = NULL;
   if (format < ARRAY_SIZE(texture_layouts))
      name = texture_layouts[format].name;
   return name ? name : "Invalid";
}

int efb_copy_block_width(EFBCopyFormat format)
{
   if (!efb_copy_check(format, "block width"))
      return 8;
   return texture_layouts[efb_copy_formats[format]].width;
}

int efb_copy_block_height(EFBCopyFormat format)
{
   if (!efb_copy_check(format, "block height"))
      return 4;
   return texture_layouts[efb_copy_formats[format]].height;
}

TextureFormat efb_copy_texture_format(EFBCopyFormat format)
{
   if (!efb_copy_check(format, "texture format"))
      return (TextureFormat)format;
   return efb_copy_formats[format];
}

bool texture_formats_are_compatible(TextureFormat from, TextureFormat to)
{
   if (from == to)
      return true;

   /* Indexed formats and the ones as wide without a palette do not require conversion. */
   switch (from)
   {
      case TEXTURE_FORMAT_I4:
      case TEXTURE_FORMAT_C4:
         return to == TEXTURE_FORMAT_I4 || to == TEXTURE_FORMAT_C4;
      case TEXTURE_FORMAT_I8:
      case TEXTURE_FORMAT_C8:
         return to == TEXTURE_FORMAT_I8 || to == TEXTURE_FORMAT_C8;
      default:
         break;
   }
   return false;
}

bool texture_format_can_reinterpret(TextureFormat from, TextureFormat to)
{
   switch (from)
   {
      case TEXTURE_FORMAT_I8:
      case TEXTURE_FORMAT_IA4:
         return to == TEXTURE_FORMAT_I8 || to == TEXTURE_FORMAT_IA4;
      case TEXTURE_FORMAT_IA8:
      case TEXTURE_FORMAT_RGB565:
      case TEXTURE_FORMAT_RGB5A3:
         return to == TEXTURE_FORMAT_IA8 || to == TEXTURE_FORMAT_RGB565
               || to == TEXTURE_FORMAT_RGB5A3;
      default:
         break;
   }
   return false;
}
