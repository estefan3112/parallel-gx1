/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* EFB copies encoded to RAM and textures decoded from it by the GPU, and palettes looked up there.
 */
#ifndef VIDEOCOMMON_TEXTURE_CONVERSION_SHADER_H
#define VIDEOCOMMON_TEXTURE_CONVERSION_SHADER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

/* An EFB copy to RAM */
struct efb_copy_params
{
   PixelFormat efb_format;
   EFBCopyFormat copy_format;
   bool depth;
   bool yuv;
   bool all_copy_filter_coefs_needed;
   bool copy_filter_can_overflow;
   bool apply_gamma;
};

u16 efb_encoding_sample_count(EFBCopyFormat format);
/* What the encoder reads from its copy_flags uniform */
u32 efb_encoding_flags(const struct efb_copy_params *params);

/* What efb_encoding_shader_build builds the encoder of a copy for: the rest of the copy is read
 * from copy_flags. */
struct efb_encoding_args
{
   EFBCopyFormat format;
   api_type_t api_type;
};
/* The stage built by calls: for create_shader_from_build */
bool efb_encoding_shader_build(struct shader_build *sb, const void *arg);

/* How a shader sees the input it decodes */
typedef u32 TexelBufferFormat;
enum
{
   TEXEL_BUFFER_FORMAT_R8_UINT,
   TEXEL_BUFFER_FORMAT_R16_UINT,
   TEXEL_BUFFER_FORMAT_RGBA8_UINT,
   TEXEL_BUFFER_FORMAT_R32G32_UINT,
   NUM_TEXEL_BUFFER_FORMATS
};

/* What it takes to compile and dispatch the compute shader that decodes a texture format. */
struct decoding_shader_info
{
   TexelBufferFormat buffer_format;
   u32 palette_size;
   u32 group_size_x;
   u32 group_size_y;
   bool group_flatten;
   const char *const *text; /* in pieces, up to a NULL */
};
/* format's; NULL where there is no shader for it */
const struct decoding_shader_info *decoding_shader_find(TextureFormat format);
/* The compute groups decoding a width by height texture takes: always one deep */
void decoding_shader_groups(
      const struct decoding_shader_info *info, u32 width, u32 height, u32 *groups_x, u32 *groups_y);
/* The GLSL that decodes format, with its palette where palette_format is not NULL, appended to
 * t; false where there is none. */
bool decoding_shader_text(
      struct shader_text *t, TextureFormat format, const TLUTFormat *palette_format);

/* The GLSL that looks a texture up in a palette of palette_format, appended to t */
void palette_shader_text(struct shader_text *t, TLUTFormat palette_format, api_type_t api_type);

RETRO_END_DECLS

#endif
