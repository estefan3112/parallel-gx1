/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What a backend written in C reads out of the words the interface passes
 * it (VideoCommon/GfxBackend.h): the render states (RenderState.h, whose
 * bitfields these are) and a sampler's. */

#ifndef VIDEOCOMMON_GFX_STATE_H
#define VIDEOCOMMON_GFX_STATE_H

/* ShaderAttrib (VertexShaderGen.h): where a vertex's attributes are bound; the normal's two
 * and the texture coordinates' seven others follow theirs */
enum gfx_attrib
{
   GFX_ATTRIB_POSITION        = 0,
   GFX_ATTRIB_POSITION_MATRIX = 1,
   GFX_ATTRIB_NORMAL          = 2,
   GFX_ATTRIB_TANGENT         = 3,
   GFX_ATTRIB_BINORMAL        = 4,
   GFX_ATTRIB_COLOR0          = 5,
   GFX_ATTRIB_COLOR1          = 6,
   GFX_ATTRIB_TEXCOORD0       = 8
};

/* RasterizationState: CullMode, PrimitiveType */
#define RS_CULL(w)            ((w) & 3)
#define RS_PRIMITIVE(w)       (((w) >> 3) & 3)

/* FramebufferState: two enum gfx_texture_format, the samples */
#define FB_COLOR_FORMAT(w)    ((w) & 0xff)
#define FB_DEPTH_FORMAT(w)    (((w) >> 8) & 0xff)
#define FB_SAMPLES(w)         (((w) >> 16) & 0xff)
#define FB_PER_SAMPLE(w)      (((w) >> 24) & 1)
#define FB_MOTION(w)          (((w) >> 25) & 1)

/* DepthState, func a CompareMode */
#define DS_TEST(w)            ((w) & 1)
#define DS_UPDATE(w)          (((w) >> 1) & 1)
#define DS_FUNC(w)            (((w) >> 2) & 7)

/* BlendingState, the factors SrcBlendFactor and DstBlendFactor */
#define BS_BLEND(w)           ((w) & 1)
#define BS_LOGIC_OP(w)        (((w) >> 1) & 1)
#define BS_COLOR_UPDATE(w)    (((w) >> 3) & 1)
#define BS_ALPHA_UPDATE(w)    (((w) >> 4) & 1)
#define BS_SUBTRACT(w)        (((w) >> 5) & 1)
#define BS_SUBTRACT_A(w)      (((w) >> 6) & 1)
#define BS_DUAL_SRC(w)        (((w) >> 7) & 1)
#define BS_DST(w)             (((w) >> 8) & 7)
#define BS_SRC(w)             (((w) >> 11) & 7)
#define BS_DST_A(w)           (((w) >> 14) & 7)
#define BS_SRC_A(w)           (((w) >> 17) & 7)
#define BS_LOGIC_MODE(w)      (((w) >> 20) & 0xf)

/* SamplerState, the wraps WrapMode, the bias and the limits in levels */
#define TM0_MIN_LINEAR(w)     ((w) & 1)
#define TM0_MAG_LINEAR(w)     (((w) >> 1) & 1)
#define TM0_MIP_LINEAR(w)     (((w) >> 2) & 1)
#define TM0_WRAP_U(w)         (((w) >> 3) & 3)
#define TM0_WRAP_V(w)         (((w) >> 5) & 3)
#define TM0_LOD_BIAS(w)       ((float)(int16_t)(uint16_t)((w) >> 8) / 256.0f)
#define TM0_ANISOTROPY(w)     (((w) >> 25) & 0xf)
#define TM1_MIN_LOD(w)        ((float)((w) & 0xff) / 16.0f)
#define TM1_MAX_LOD(w)        ((float)(((w) >> 8) & 0xff) / 16.0f)

/* The same fields for shaders, as the start and the bits sb_bitfield_extract takes */
#define SamplerTM0_min_filter_BITS 0, 1
#define SamplerTM0_mag_filter_BITS 1, 1
#define SamplerTM0_mipmap_filter_BITS 2, 1
#define SamplerTM0_wrap_u_BITS 3, 2
#define SamplerTM0_wrap_v_BITS 5, 2
#define SamplerTM0_diag_lod_BITS 7, 1
#define SamplerTM0_lod_bias_BITS 8, 16
#define SamplerTM0_lod_clamp_BITS 24, 1
#define SamplerTM1_min_lod_BITS 0, 8
#define SamplerTM1_max_lod_BITS 8, 8

#endif
