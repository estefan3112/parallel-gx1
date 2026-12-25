/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The console's textures as RGBA8, on the CPU, and its texture memory. */
#ifndef VIDEOCOMMON_TEXTURE_DECODER_H
#define VIDEOCOMMON_TEXTURE_DECODER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/TexBytes.h"
#include "VideoCommon/TextureFormats.h"

RETRO_BEGIN_DECLS

enum
{
   TMEM_SIZE = 1024 * 1024,
   TMEM_LINE_SIZE = 32
};
/* 16 bytes aligned; in savestates */
extern u8 s_tex_mem[TMEM_SIZE];

static INLINE struct tex_bytes texture_memory_at(size_t offset)
{
   struct tex_bytes tmem;
   tmem.data = s_tex_mem;
   tmem.size = TMEM_SIZE;
   return tex_bytes_skip(tmem, offset);
}

/* A texture of width by height texels, whole blocks of its format, into dst, its rows next to each
 * other; with the format's name over it where the overlay is on. A palette is read whole for
 * C4 and C8. */
void texture_decode(u8 *dst, const u8 *src, int width, int height, TextureFormat format,
      const u8 *tlut, TLUTFormat tlut_format);
/* An RGBA8 texture in texture memory: alpha and red in one bank, green and blue in the other */
void texture_decode_rgba8_tmem(
      u8 *dst, const u8 *src_ar, const u8 *src_gb, int width, int height);
/* An external framebuffer's picture, its rows stride bytes apart */
void texture_decode_xfb(u8 *dst, const u8 *src, u32 width, u32 height, u32 stride);

/* The texel at s, t of a texture last_column + 1 texels wide */
void texture_decode_texel(u8 *dst, struct tex_bytes src, int s, int t, int last_column,
      TextureFormat format, struct tex_bytes tlut, TLUTFormat tlut_format);
void texture_decode_texel_rgba8_tmem(u8 *dst, struct tex_bytes src_ar, struct tex_bytes src_gb,
      int s, int t, int last_column);

void texture_decoder_set_overlay(bool enable, bool center);

RETRO_END_DECLS

#endif
