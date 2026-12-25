// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <tuple>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/TexBytes.h"

enum
{
  TMEM_SIZE = 1024 * 1024,
  TMEM_LINE_SIZE = 32,
};
alignas(16) extern u8 s_tex_mem[TMEM_SIZE];


// The format's name, as the texture format overlay draws it.
static inline const char* TextureFormatName(TextureFormat format)
{
  static const char* const names[] = {"I4",     "I8",    "IA4",   "IA8",   "RGB565",
                                      "RGB5A3", "RGBA8", nullptr, "C4",    "C8",
                                      "C14X2",  nullptr, nullptr, nullptr, "CMPR"};
  const unsigned index = static_cast<unsigned>(format);
  return index < sizeof(names) / sizeof(names[0]) && names[index] ? names[index] : "Invalid";
}

static inline bool IsColorIndexed(TextureFormat format)
{
  return format == TEXTURE_FORMAT_C4 || format == TEXTURE_FORMAT_C8 ||
         format == TEXTURE_FORMAT_C14X2;
}

static inline bool IsValidTextureFormat(TextureFormat format)
{
  return format <= TEXTURE_FORMAT_RGBA8 || IsColorIndexed(format) || format == TEXTURE_FORMAT_CMPR;
}



static inline bool IsValidTLUTFormat(TLUTFormat tlutfmt)
{
  return tlutfmt == TLUT_FORMAT_IA8 || tlutfmt == TLUT_FORMAT_RGB565 ||
         tlutfmt == TLUT_FORMAT_RGB5A3;
}

static inline bool IsCompatibleTextureFormat(TextureFormat from_format, TextureFormat to_format)
{
  if (from_format == to_format)
    return true;

  // Indexed and paletted formats are "compatible", that is do not require conversion.
  switch (from_format)
  {
  case TEXTURE_FORMAT_I4:
  case TEXTURE_FORMAT_C4:
    return to_format == TEXTURE_FORMAT_I4 || to_format == TEXTURE_FORMAT_C4;

  case TEXTURE_FORMAT_I8:
  case TEXTURE_FORMAT_C8:
    return to_format == TEXTURE_FORMAT_I8 || to_format == TEXTURE_FORMAT_C8;

  default:
    return false;
  }
}

static inline bool CanReinterpretTextureOnGPU(TextureFormat from_format, TextureFormat to_format)
{
  // Currently, we can only reinterpret textures of the same width.
  switch (from_format)
  {
  case TEXTURE_FORMAT_I8:
  case TEXTURE_FORMAT_IA4:
    return to_format == TEXTURE_FORMAT_I8 || to_format == TEXTURE_FORMAT_IA4;

  case TEXTURE_FORMAT_IA8:
  case TEXTURE_FORMAT_RGB565:
  case TEXTURE_FORMAT_RGB5A3:
    return to_format == TEXTURE_FORMAT_IA8 || to_format == TEXTURE_FORMAT_RGB565 ||
           to_format == TEXTURE_FORMAT_RGB5A3;

  default:
    return false;
  }
}

inline TexBytes TexDecoder_GetTmem(size_t offset)
{
  TexBytes tmem = {s_tex_mem, TMEM_SIZE};
  return TexBytesSkip(tmem, offset);
}

int TexDecoder_GetTexelSizeInNibbles(TextureFormat format);
int TexDecoder_GetTextureSizeInBytes(int width, int height, TextureFormat format);
int TexDecoder_GetBlockWidthInTexels(TextureFormat format);
int TexDecoder_GetBlockHeightInTexels(TextureFormat format);
int TexDecoder_GetEFBCopyBlockWidthInTexels(EFBCopyFormat format);
int TexDecoder_GetEFBCopyBlockHeightInTexels(EFBCopyFormat format);
int TexDecoder_GetPaletteSize(TextureFormat fmt);
TextureFormat TexDecoder_GetEFBCopyBaseFormat(EFBCopyFormat format);

void TexDecoder_Decode(u8* dst, const u8* src, int width, int height, TextureFormat texformat,
                       const u8* tlut, TLUTFormat tlutfmt);
void TexDecoder_DecodeRGBA8FromTmem(u8* dst, const u8* src_ar, const u8* src_gb, int width,
                                    int height);
void TexDecoder_DecodeTexel(u8* dst, TexBytes src, int s, int t, int imageWidth,
                            TextureFormat texformat, TexBytes tlut, TLUTFormat tlutfmt);
void TexDecoder_DecodeTexelRGBA8FromTmem(u8* dst, TexBytes src_ar, TexBytes src_gb, int s, int t,
                                         int imageWidth);
void TexDecoder_DecodeTexelRGBA8FromTmem(u8* dst, const u8* src_ar, const u8* src_gb, int s, int t,
                                         int imageWidth);
void TexDecoder_DecodeXFB(u8* dst, const u8* src, u32 width, u32 height, u32 stride);

void TexDecoder_SetTexFmtOverlayOptions(bool enable, bool center);

/* Internal method, implemented by TextureDecoder_Generic and TextureDecoder_x64. */
void _TexDecoder_DecodeImpl(u32* dst, const u8* src, int width, int height, TextureFormat texformat,
                            const u8* tlut, TLUTFormat tlutfmt);
