/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* How the textures and EFB copies of the console are laid out in memory: in blocks of texels, 32
 * bytes each (two of them for RGBA8). */
#ifndef VIDEOCOMMON_TEXTURE_FORMATS_H
#define VIDEOCOMMON_TEXTURE_FORMATS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

int texture_format_texel_nibbles(TextureFormat format);
int texture_format_size(int width, int height, TextureFormat format);
int texture_format_block_width(TextureFormat format);
int texture_format_block_height(TextureFormat format);
/* in bytes; 0 for a format without a palette */
int texture_format_palette_size(TextureFormat format);
/* The format's name, as the texture format overlay draws it */
const char *texture_format_name(TextureFormat format);

int efb_copy_block_width(EFBCopyFormat format);
int efb_copy_block_height(EFBCopyFormat format);
/* The format an EFB copy has in memory: the one the game should be using when it draws it back.
 * Paletted formats are the exception, and handled elsewhere. */
TextureFormat efb_copy_texture_format(EFBCopyFormat format);

static INLINE bool texture_format_is_indexed(TextureFormat format)
{
   return format == TEXTURE_FORMAT_C4 || format == TEXTURE_FORMAT_C8
         || format == TEXTURE_FORMAT_C14X2;
}

static INLINE bool texture_format_is_valid(TextureFormat format)
{
   return format <= TEXTURE_FORMAT_RGBA8 || texture_format_is_indexed(format)
         || format == TEXTURE_FORMAT_CMPR;
}

static INLINE bool tlut_format_is_valid(TLUTFormat format)
{
   return format == TLUT_FORMAT_IA8 || format == TLUT_FORMAT_RGB565
         || format == TLUT_FORMAT_RGB5A3;
}

/* Whether a texture of from can be used as one of to as it is */
bool texture_formats_are_compatible(TextureFormat from, TextureFormat to);
/* Whether the GPU can turn one into the other (fb_texture_reinterpret_build): so far, only
 * between texels of the same width */
bool texture_format_can_reinterpret(TextureFormat from, TextureFormat to);

RETRO_END_DECLS

#endif
