/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The shaders an EFB copy to a texture is drawn with. */
#ifndef VIDEOCOMMON_TEXTURE_CONVERTER_SHADER_GEN_H
#define VIDEOCOMMON_TEXTURE_CONVERTER_SHADER_GEN_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/ShaderBuild.h"

RETRO_BEGIN_DECLS

/* An EFB copy to VRAM pixel shader reads what it copies and how from its uniforms (copy_flags),
 * each branch on them taking the path a shader built for that copy alone would. One is built for
 * each format; the one for none takes the format from them as well, and draws every copy the
 * same while the one for its format is not built yet. */
enum
{
   COPY_FLAG_ALL_FILTER_COEFS = 1u << 0,
   COPY_FLAG_EFB_HAS_ALPHA = 1u << 1,
   COPY_FLAG_FILTER_CAN_OVERFLOW = 1u << 2,
   COPY_FLAG_APPLY_GAMMA = 1u << 3,
   COPY_FLAG_DEPTH = 1u << 4,
   COPY_FLAG_INTENSITY = 1u << 5
   /* from bit 8, how the format takes each channel (efb_copy_flags) */
};

/* Stages built by calls: for create_shader_from_build. The pixel shader's arg is a
 * const struct efb_copy_args*. */
struct efb_copy_args
{
   /* it is built for, or NULL for the one that reads it from copy_flags */
   const EFBCopyFormat *format;
   /* stereo's depth copies are the first eye's (bStereoEFBMonoDepth) */
   bool mono_depth;
};
bool efb_copy_vertex_shader_build(struct shader_build *sb, const void *arg);
bool efb_copy_pixel_shader_build(struct shader_build *sb, const void *arg);

/* The copy filter as three rows' weights, in 64ths: the row above, this one, the one below */
struct copy_filter_sums
{
   u32 w[3];
};
/* Without weight in the rows above and below, there is no point in sampling them. */
static INLINE bool copy_filter_needs_all(const struct copy_filter_sums *filter)
{
   return filter->w[0] != 0 || filter->w[2] != 0;
}
/* Normally the weights add up to at most 64. Past that, colours are clamped to 255; from 128 on
 * the clamping breaks, as they end up at 512 or more, which wraps back to 0. */
static INLINE bool copy_filter_can_overflow(const struct copy_filter_sums *filter)
{
   return filter->w[0] + filter->w[1] + filter->w[2] >= 128;
}

/* The format a copy into dst_format is drawn in: with true colour forced, a wider one. */
EFBCopyFormat efb_copy_drawn_format(EFBCopyFormat dst_format);
/* copy_flags for a copy, filter its filter */
u32 efb_copy_flags(EFBCopyFormat dst_format, bool is_depth_copy, bool is_intensity, float gamma_rcp,
      const struct copy_filter_sums *filter);

RETRO_END_DECLS

#endif
