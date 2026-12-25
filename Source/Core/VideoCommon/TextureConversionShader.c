/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureConversionShader.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureFormats.h"
#include "VideoCommon/VideoConfigC.h"

u16 efb_encoding_sample_count(EFBCopyFormat format)
{
   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         return 8;
      case EFB_COPY_FORMAT_RA4:
         return 4;
      case EFB_COPY_FORMAT_RA8:
         return 2;
      case EFB_COPY_FORMAT_RGB565:
         return 2;
      case EFB_COPY_FORMAT_RGB5A3:
         return 2;
      case EFB_COPY_FORMAT_RGBA8:
         return 1;
      case EFB_COPY_FORMAT_A8:
      case EFB_COPY_FORMAT_R8_0X1:
      case EFB_COPY_FORMAT_R8:
      case EFB_COPY_FORMAT_G8:
      case EFB_COPY_FORMAT_B8:
         return 4;
      case EFB_COPY_FORMAT_RG8:
      case EFB_COPY_FORMAT_GB8:
         return 2;
      case EFB_COPY_FORMAT_XFB:
         return 2;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Invalid EFB Copy Format %u! (efb_encoding_sample_count)", (unsigned)format);
         return 1;
   }
}

/* The rest of the copy, packed into copy_flags: the EFB's format in bits 0-2, then depth, YUV,
 * the filter's three rows, its overflow and gamma, each a bit. */
u32 efb_encoding_flags(const struct efb_copy_params *params)
{
   return ((u32)params->efb_format & 7u) | (params->depth ? 8u : 0u) | (params->yuv ? 16u : 0u)
         | (params->all_copy_filter_coefs_needed ? 32u : 0u)
         | (params->copy_filter_can_overflow ? 64u : 0u) | (params->apply_gamma ? 128u : 0u);
}

/* ---- the encoder, built by calls ---- */

/* PSBlock's members */
enum
{
   EC_POSITION,
   EC_Y_SCALE,
   EC_GAMMA_RCP,
   EC_CLAMP_TB,
   EC_FILTER_COEFFICIENTS,
   EC_COPY_FLAGS,
   EC_COUNT
};

struct ec_build
{
   const struct shader_build *sb;
   api_type_t api_type;
   struct rslc_var *ps[EC_COUNT];
   struct rslc_var *samp0;
   struct rslc_var *ocol0;
   struct rslc_var *uv0;
   struct rslc_var *pixel_size;
   struct rslc_func *to_rgb8;
   struct rslc_func *to_rgba6;
   struct rslc_func *to_rgb565;
   struct rslc_func *sample_efb0;
   struct rslc_func *sample_efb;
};

static uint32_t ec_r(const struct shader_build *sb, const struct rslc_var *v)
{
   return sb_ref(sb, v);
}

static uint32_t ec_swz(const struct shader_build *sb, const struct rslc_var *v, const char *c)
{
   return sb_swz(sb, sb_ref(sb, v), c);
}

/* a literal as the text writes it: negative ones as a negated literal */
static uint32_t ec_int(const struct shader_build *sb, int v)
{
   return v < 0 ? sb_un(sb, RSLC_B_NEG, sb_i(sb, -v)) : sb_i(sb, v);
}

static uint32_t ec_float(const struct shader_build *sb, double v)
{
   return v < 0 ? sb_un(sb, RSLC_B_NEG, sb_f(sb, -v)) : sb_f(sb, v);
}

/* (copy_flags & bit) != 0u */
static uint32_t ec_flag(const struct ec_build *e, u32 bit)
{
   const struct shader_build *sb = e->sb;
   return sb_bin(sb, RSLC_B_NE,
         sb_bin(sb, RSLC_B_BAND, ec_r(sb, e->ps[EC_COPY_FLAGS]), sb_u(sb, bit)), sb_u(sb, 0));
}

static uint32_t ec_set_stmt(const struct shader_build *sb, uint32_t l, uint32_t r)
{
   return rslc_b_expr(sb->b, rslc_b_assign(sb->b, RSLC_B_SET, l, r));
}

static uint32_t ec_call1(const struct shader_build *sb, const struct rslc_func *f, uint32_t x)
{
   return rslc_b_call(sb->b, f, &x, 1);
}

static uint32_t ec_call4(const struct shader_build *sb, const struct rslc_func *f, uint32_t a0,
      uint32_t a1, uint32_t a2, uint32_t a3)
{
   uint32_t a[4];
   a[0] = a0;
   a[1] = a1;
   a[2] = a2;
   a[3] = a3;
   return rslc_b_call(sb->b, f, a, 4);
}

static struct rslc_func *ec_func(const struct shader_build *sb, const char *name,
      const struct rslc_type *ret, unsigned n, const struct rslc_type *const *types,
      const char *const *names)
{
   static const unsigned dirs[4] = {RSLC_B_IN, RSLC_B_IN, RSLC_B_IN, RSLC_B_IN};
   struct rslc_func *f = rslc_b_func(sb->b, name, ret, n, types, dirs, names);
   if (f)
      rslc_b_func_begin(sb->b, f);
   return f;
}

/* float4(a, b, c, d) of int literals */
static uint32_t ec_f4i(const struct shader_build *sb, int a, int b, int c, int d)
{
   return sb_con(sb, sb->f[4], 4, ec_int(sb, a), ec_int(sb, b), ec_int(sb, c), ec_int(sb, d));
}

/* Alpha channel in the copy is set to 1 the EFB format does not have an alpha channel. */
static void ec_format_functions(struct ec_build *e)
{
   static const char *const names[1] = {"src"};
   const struct shader_build *sb = e->sb;
   const struct rslc_type *types[1];
   struct rslc_var *src, *val;
   int k;

   types[0] = sb->f[4];
   e->to_rgb8 = ec_func(sb, "RGBA8ToRGB8", sb->f[4], 1, types, names);
   src = rslc_b_param(e->to_rgb8, 0);
   rslc_b_stmt(sb->b,
         rslc_b_return(sb->b, sb_con(sb, sb->f[4], 2, ec_swz(sb, src, "xyz"), sb_f(sb, 1.0))));
   rslc_b_func_end(sb->b);

   for (k = 0; k < 2; k++)
   {
      struct rslc_func *f = ec_func(
            sb, k ? "RGBA8ToRGB565" : "RGBA8ToRGBA6", sb->f[4], 1, types, names);
      src = rslc_b_param(f, 0);
      val = rslc_b_local(sb->b, "val", sb->i[4],
            sb_con(sb, sb->i[4], 1,
                  sb_call(sb, "roundEven", 1,
                        sb_bin(sb, RSLC_B_MUL, ec_r(sb, src), sb_f(sb, 255.0)))),
            false);
      if (!k)
      {
         sb_set(sb, ec_r(sb, val),
               sb_bin(sb, RSLC_B_BOR, sb_bin(sb, RSLC_B_BAND, ec_r(sb, val), sb_i(sb, 0xfc)),
                     sb_bin(sb, RSLC_B_SHR, ec_r(sb, val), sb_i(sb, 6))));
      }
      else
      {
         static const char *const comps[3] = {"r", "g", "b"};
         static const int masks[3] = {0xf8, 0xfc, 0xf8};
         static const int shifts[3] = {5, 6, 5};
         int c;
         for (c = 0; c < 3; c++)
            sb_set(sb, ec_swz(sb, val, comps[c]),
                  sb_bin(sb, RSLC_B_BOR,
                        sb_bin(sb, RSLC_B_BAND, ec_swz(sb, val, comps[c]), sb_i(sb, masks[c])),
                        sb_bin(sb, RSLC_B_SHR, ec_swz(sb, val, comps[c]), sb_i(sb, shifts[c]))));
         sb_set(sb, ec_swz(sb, val, "a"), sb_i(sb, 255));
      }
      rslc_b_stmt(sb->b,
            rslc_b_return(sb->b,
                  sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[4], 1, ec_r(sb, val)), sb_f(sb, 255.0))));
      rslc_b_func_end(sb->b);
      if (k)
         e->to_rgb565 = f;
      else
         e->to_rgba6 = f;
   }
}

/* SampleEFB0 and SampleEFB: the rest of the copy, read from copy_flags (efb_encoding_flags): the
 * EFB's format in bits 0-2, then depth, YUV, the filter's three rows, its overflow and gamma,
 * each a bit. */
static void ec_sample_functions(struct ec_build *e)
{
   static const char *const names0[4] = {"uv", "pixel_size", "x_offset", "y_offset"};
   static const char *const names[3] = {"uv", "pixel_size", "x_offset"};
   const struct shader_build *sb = e->sb;
   const struct rslc_type *types[4];
   struct rslc_func *f;
   struct rslc_var *uv, *ps, *xo, *yo, *tex_sample, *efb_format, *depth;
   uint32_t y, then_s, a[4];

   types[0] = types[1] = sb->f[2];
   types[2] = types[3] = sb->f[1];
   f = ec_func(sb, "SampleEFB0", sb->u[4], 4, types, names0);
   uv = rslc_b_param(f, 0);
   ps = rslc_b_param(f, 1);
   xo = rslc_b_param(f, 2);
   yo = rslc_b_param(f, 3);
   /* Reverse the direction for OpenGL, since positive numbers are distance from the bottom row. */
   y = sb_bin(sb, e->api_type == API_TYPE_OPENGL ? RSLC_B_SUB : RSLC_B_ADD, ec_swz(sb, uv, "y"),
         sb_bin(sb, RSLC_B_MUL, ec_r(sb, yo), ec_swz(sb, ps, "y")));
   a[0] = ec_r(sb, e->samp0);
   a[1] = sb_con(sb, sb->f[3], 3,
         sb_bin(sb, RSLC_B_ADD, ec_swz(sb, uv, "x"),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, xo), ec_swz(sb, ps, "x"))),
         sb_call(sb, "clamp", 3, y, ec_swz(sb, e->ps[EC_CLAMP_TB], "x"),
               ec_swz(sb, e->ps[EC_CLAMP_TB], "y")),
         sb_f(sb, 0.0));
   tex_sample = rslc_b_local(
         sb->b, "tex_sample", sb->f[4], rslc_b_builtin(sb->b, "texture", a, 2), false);
   efb_format = rslc_b_local(sb->b, "efb_format", sb->u[1],
         sb_bin(sb, RSLC_B_BAND, ec_r(sb, e->ps[EC_COPY_FLAGS]), sb_u(sb, 7)), false);
#define EC_FMT(fmt, fn)                                                                            \
   sb_bin(sb, RSLC_B_EQ, ec_r(sb, efb_format), sb_u(sb, PIXEL_FORMAT_##fmt)),                      \
         ec_set_stmt(sb, ec_r(sb, tex_sample), ec_call1(sb, e->fn, ec_r(sb, tex_sample)))
   {
      uint32_t c565 = rslc_b_if(sb->b, EC_FMT(RGB565_Z16, to_rgb565), 0);
      uint32_t c6 = rslc_b_if(sb->b, EC_FMT(RGBA6_Z24, to_rgba6), c565);
      rslc_b_stmt(sb->b, rslc_b_if(sb->b, EC_FMT(RGB8_Z24, to_rgb8), c6));
   }
#undef EC_FMT
   rslc_b_begin_block(sb->b);
   if (!g_backend_info.bSupportsReversedDepthRange)
      sb_set(sb, ec_swz(sb, tex_sample, "x"),
            sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), ec_swz(sb, tex_sample, "x")));
   depth = rslc_b_local(sb->b, "depth", sb->u[1],
         sb_con(sb, sb->u[1], 1,
               sb_bin(sb, RSLC_B_MUL, ec_swz(sb, tex_sample, "x"), sb_f(sb, 16777216.0))),
         false);
   rslc_b_stmt(sb->b,
         rslc_b_return(sb->b,
               sb_con(sb, sb->u[4], 4,
                     sb_bin(sb, RSLC_B_BAND, sb_bin(sb, RSLC_B_SHR, ec_r(sb, depth), sb_i(sb, 16)),
                           sb_u(sb, 255)),
                     sb_bin(sb, RSLC_B_BAND, sb_bin(sb, RSLC_B_SHR, ec_r(sb, depth), sb_i(sb, 8)),
                           sb_u(sb, 255)),
                     sb_bin(sb, RSLC_B_BAND, ec_r(sb, depth), sb_u(sb, 255)), sb_u(sb, 255))));
   then_s = rslc_b_end_block(sb->b);
   rslc_b_stmt(sb->b, rslc_b_if(sb->b, ec_flag(e, 8), then_s, 0));
   rslc_b_stmt(sb->b,
         rslc_b_return(sb->b,
               sb_con(sb, sb->u[4], 1,
                     sb_bin(sb, RSLC_B_MUL, ec_r(sb, tex_sample), sb_f(sb, 255.0)))));
   rslc_b_func_end(sb->b);
   e->sample_efb0 = f;

   /* The copy filter applies to both color and depth copies. This has been verified on hardware.
    * The filter is only applied to the RGB channels, the alpha channel is left intact. */
   types[2] = sb->i[1];
   f = ec_func(sb, "SampleEFB", sb->f[4], 3, types, names);
   {
      struct rslc_var *current_row, *combined, *prev_row, *next_row, *raw;
      uint32_t fc;
#define ROW(yoff)                                                                                  \
   ec_call4(sb, e->sample_efb0, ec_r(sb, rslc_b_param(f, 0)), ec_r(sb, rslc_b_param(f, 1)),        \
         sb_con(sb, sb->f[1], 1, ec_r(sb, rslc_b_param(f, 2))), ec_float(sb, yoff))
#define FC(i) sb_idx(sb, ec_r(sb, e->ps[EC_FILTER_COEFFICIENTS]), sb_i(sb, i))
      current_row = rslc_b_local(sb->b, "current_row", sb->u[4], ROW(0.0), false);
      combined = rslc_b_local(sb->b, "combined_rows", sb->u[3],
            sb_bin(sb, RSLC_B_MUL, ec_swz(sb, current_row, "rgb"), FC(1)), false);
      rslc_b_begin_block(sb->b);
      prev_row = rslc_b_local(sb->b, "prev_row", sb->u[4], ROW(-1.0), false);
      next_row = rslc_b_local(sb->b, "next_row", sb->u[4], ROW(1.0), false);
      sb_op_set(sb, RSLC_B_ADD, ec_r(sb, combined),
            sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_MUL, ec_swz(sb, prev_row, "rgb"), FC(0)),
                  sb_bin(sb, RSLC_B_MUL, ec_swz(sb, next_row, "rgb"), FC(2))));
      then_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, rslc_b_if(sb->b, ec_flag(e, 32), then_s, 0));
#undef ROW
#undef FC
      /* Shift right by 6 to divide by 64, as filter coefficients
       * that sum to 64 result in no change in brightness */
      raw = rslc_b_local(sb->b, "texcol_raw", sb->u[4],
            sb_con(sb, sb->u[4], 2,
                  sb_bin(sb, RSLC_B_SHR, ec_swz(sb, combined, "rgb"), sb_i(sb, 6)),
                  ec_swz(sb, current_row, "a")),
            false);
      rslc_b_stmt(sb->b,
            rslc_b_if(sb->b, ec_flag(e, 64),
                  rslc_b_expr(
                        sb->b, rslc_b_assign(sb->b, RSLC_B_BAND, ec_r(sb, raw), sb_u(sb, 0x1ff))),
                  0));
      /* Note that overflow occurs when the sum of values is >= 128, but this max situation can be
       * hit on >= 64, so we always include it. */
      sb_set(sb, ec_r(sb, raw),
            sb_call(sb, "min", 2, ec_r(sb, raw),
                  sb_con(sb, sb->u[4], 4, sb_i(sb, 255), sb_i(sb, 255), sb_i(sb, 255),
                        sb_i(sb, 255))));
      rslc_b_begin_block(sb->b);
      fc = sb_con(sb, sb->f[4], 4, ec_r(sb, e->ps[EC_GAMMA_RCP]), ec_r(sb, e->ps[EC_GAMMA_RCP]),
            ec_r(sb, e->ps[EC_GAMMA_RCP]), sb_f(sb, 1.0));
      sb_set(sb, ec_r(sb, raw),
            sb_con(sb, sb->u[4], 1,
                  sb_call(sb, "round", 1,
                        sb_bin(sb, RSLC_B_MUL,
                              sb_call(sb, "pow", 2,
                                    sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[4], 1, ec_r(sb, raw)),
                                          sb_f(sb, 255.0)),
                                    fc),
                              sb_f(sb, 255.0)))));
      then_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, rslc_b_if(sb->b, ec_flag(e, 128), then_s, 0));
      rslc_b_begin_block(sb->b);
      {
         struct rslc_var *k[3];
         uint32_t d[3];
         int c;
         /* Intensity/YUV format conversion constants determined by hardware testing */
         k[0] = rslc_b_local(sb->b, "y_const", sb->f[4], ec_f4i(sb, 66, 129, 25, 16), true);
         k[1] = rslc_b_local(sb->b, "u_const", sb->f[4], ec_f4i(sb, -38, -74, 112, 128), true);
         k[2] = rslc_b_local(sb->b, "v_const", sb->f[4], ec_f4i(sb, 112, -94, -18, 128), true);
         /* Intensity/YUV format conversion */
         for (c = 0; c < 3; c++)
            d[c] = sb_call(sb, "dot", 2, ec_r(sb, k[c]),
                  sb_con(sb, sb->f[4], 2, ec_swz(sb, raw, "rgb"), sb_i(sb, 256)));
         sb_set(sb, ec_swz(sb, raw, "rgb"), sb_con(sb, sb->u[3], 3, d[0], d[1], d[2]));
         /* Divide by 256 and round .5 and higher up */
         sb_set(sb, ec_swz(sb, raw, "rgb"),
               sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_SHR, ec_swz(sb, raw, "rgb"), sb_i(sb, 8)),
                     sb_bin(sb, RSLC_B_BAND,
                           sb_bin(sb, RSLC_B_SHR, ec_swz(sb, raw, "rgb"), sb_i(sb, 7)),
                           sb_u(sb, 1))));
      }
      then_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, rslc_b_if(sb->b, ec_flag(e, 16), then_s, 0));
      rslc_b_stmt(sb->b,
            rslc_b_return(sb->b,
                  sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[4], 1, ec_r(sb, raw)), sb_f(sb, 255.0))));
   }
   rslc_b_func_end(sb->b);
   e->sample_efb = f;
}

/* SampleEFB(uv0, pixel_size, x_offset).comp */
static uint32_t ec_sample(const struct ec_build *e, int x_offset, const char *comp)
{
   const struct shader_build *sb = e->sb;
   uint32_t a[3];
   a[0] = ec_r(sb, e->uv0);
   a[1] = ec_r(sb, e->pixel_size);
   a[2] = sb_i(sb, x_offset);
   return sb_swz(sb, rslc_b_call(sb->b, e->sample_efb, a, 3), comp);
}

/* floor(src * 255.0 / exp2(8.0 - depth.0)) */
static uint32_t ec_bit_depth(const struct shader_build *sb, int depth, uint32_t src)
{
   return sb_call(sb, "floor", 1,
         sb_bin(sb, RSLC_B_DIV, sb_bin(sb, RSLC_B_MUL, src, sb_f(sb, 255.0)),
               sb_call(sb, "exp2", 1, sb_bin(sb, RSLC_B_SUB, sb_f(sb, 8.0), sb_f(sb, depth)))));
}

static uint32_t ec_o(const struct ec_build *e, const char *c)
{
   return ec_swz(e->sb, e->ocol0, c);
}

/* ocol0 = ocol0 / 255.0; */
static void ec_normalize(const struct ec_build *e)
{
   const struct shader_build *sb = e->sb;
   sb_set(sb, ec_r(sb, e->ocol0), sb_bin(sb, RSLC_B_DIV, ec_r(sb, e->ocol0), sb_f(sb, 255.0)));
}

static void ec_rgb565(const struct ec_build *e)
{
   const struct shader_build *sb = e->sb;
   struct rslc_var *s0, *s1, *rs, *gs, *bs, *g_int, *g_upper, *g_lower;
   s0 = rslc_b_local(sb->b, "texSample0", sb->f[3], 0, false);
   s1 = rslc_b_local(sb->b, "texSample1", sb->f[3], 0, false);
   sb_set(sb, ec_r(sb, s0), ec_sample(e, 0, "rgb"));
   sb_set(sb, ec_r(sb, s1), ec_sample(e, 1, "rgb"));
   rs = rslc_b_local(sb->b, "texRs", sb->f[2],
         sb_con(sb, sb->f[2], 2, ec_swz(sb, s0, "r"), ec_swz(sb, s1, "r")), false);
   gs = rslc_b_local(sb->b, "texGs", sb->f[2],
         sb_con(sb, sb->f[2], 2, ec_swz(sb, s0, "g"), ec_swz(sb, s1, "g")), false);
   bs = rslc_b_local(sb->b, "texBs", sb->f[2],
         sb_con(sb, sb->f[2], 2, ec_swz(sb, s0, "b"), ec_swz(sb, s1, "b")), false);
   g_int = rslc_b_local(sb->b, "gInt", sb->f[2], ec_bit_depth(sb, 6, ec_r(sb, gs)), false);
   g_upper = rslc_b_local(sb->b, "gUpper", sb->f[2],
         sb_call(sb, "floor", 1, sb_bin(sb, RSLC_B_DIV, ec_r(sb, g_int), sb_f(sb, 8.0))), false);
   g_lower = rslc_b_local(sb->b, "gLower", sb->f[2],
         sb_bin(sb, RSLC_B_SUB, ec_r(sb, g_int),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, g_upper), sb_f(sb, 8.0))),
         false);
   sb_set(sb, ec_o(e, "br"), ec_bit_depth(sb, 5, ec_r(sb, rs)));
   sb_set(sb, ec_o(e, "br"),
         sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_MUL, ec_o(e, "br"), sb_f(sb, 8.0)),
               ec_r(sb, g_upper)));
   sb_set(sb, ec_o(e, "ga"), ec_bit_depth(sb, 5, ec_r(sb, bs)));
   sb_set(sb, ec_o(e, "ga"),
         sb_bin(sb, RSLC_B_ADD, ec_o(e, "ga"),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, g_lower), sb_f(sb, 32.0))));
   ec_normalize(e);
}

/* one RGB5A3 texel into ocol0's c_hi and c_lo */
static void ec_rgb5a3_texel(const struct ec_build *e, struct rslc_var *tex, struct rslc_var *color0,
      struct rslc_var *g_upper, struct rslc_var *g_lower, const char *c_hi, const char *c_lo)
{
   const struct shader_build *sb = e->sb;
   uint32_t then_s, else_s;
   /* 0.8784 = 224 / 255 which is the maximum alpha value that can be represented in 3 bits */
   rslc_b_begin_block(sb->b);
   sb_set(sb, ec_r(sb, color0), ec_bit_depth(sb, 5, ec_swz(sb, tex, "g")));
   sb_set(sb, ec_r(sb, g_upper),
         sb_call(sb, "floor", 1, sb_bin(sb, RSLC_B_DIV, ec_r(sb, color0), sb_f(sb, 8.0))));
   sb_set(sb, ec_r(sb, g_lower),
         sb_bin(sb, RSLC_B_SUB, ec_r(sb, color0),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, g_upper), sb_f(sb, 8.0))));
   sb_set(sb, ec_o(e, c_hi), ec_bit_depth(sb, 5, ec_swz(sb, tex, "r")));
   sb_set(sb, ec_o(e, c_hi),
         sb_bin(sb, RSLC_B_ADD,
               sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_MUL, ec_o(e, c_hi), sb_f(sb, 4.0)),
                     ec_r(sb, g_upper)),
               sb_f(sb, 128.0)));
   sb_set(sb, ec_o(e, c_lo), ec_bit_depth(sb, 5, ec_swz(sb, tex, "b")));
   sb_set(sb, ec_o(e, c_lo),
         sb_bin(sb, RSLC_B_ADD, ec_o(e, c_lo),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, g_lower), sb_f(sb, 32.0))));
   then_s = rslc_b_end_block(sb->b);
   rslc_b_begin_block(sb->b);
   sb_set(sb, ec_o(e, c_hi), ec_bit_depth(sb, 4, ec_swz(sb, tex, "r")));
   sb_set(sb, ec_o(e, c_lo), ec_bit_depth(sb, 4, ec_swz(sb, tex, "b")));
   sb_set(sb, ec_r(sb, color0), ec_bit_depth(sb, 3, ec_swz(sb, tex, "a")));
   sb_set(sb, ec_o(e, c_hi),
         sb_bin(sb, RSLC_B_ADD, ec_o(e, c_hi),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, color0), sb_f(sb, 16.0))));
   sb_set(sb, ec_r(sb, color0), ec_bit_depth(sb, 4, ec_swz(sb, tex, "g")));
   sb_set(sb, ec_o(e, c_lo),
         sb_bin(sb, RSLC_B_ADD, ec_o(e, c_lo),
               sb_bin(sb, RSLC_B_MUL, ec_r(sb, color0), sb_f(sb, 16.0))));
   else_s = rslc_b_end_block(sb->b);
   rslc_b_stmt(sb->b,
         rslc_b_if(sb->b, sb_bin(sb, RSLC_B_GT, ec_swz(sb, tex, "a"), sb_f(sb, 0.878)), then_s,
               else_s));
}

static void ec_rgb5a3(const struct ec_build *e)
{
   const struct shader_build *sb = e->sb;
   struct rslc_var *tex, *color0, *g_upper, *g_lower;
   tex = rslc_b_local(sb->b, "texSample", sb->f[4], 0, false);
   color0 = rslc_b_local(sb->b, "color0", sb->f[1], 0, false);
   g_upper = rslc_b_local(sb->b, "gUpper", sb->f[1], 0, false);
   g_lower = rslc_b_local(sb->b, "gLower", sb->f[1], 0, false);
   sb_set(sb, ec_r(sb, tex), ec_sample(e, 0, "rgba"));
   ec_rgb5a3_texel(e, tex, color0, g_upper, g_lower, "b", "g");
   sb_set(sb, ec_r(sb, tex), ec_sample(e, 1, "rgba"));
   ec_rgb5a3_texel(e, tex, color0, g_upper, g_lower, "r", "a");
   ec_normalize(e);
}

static void ec_rgba8(const struct ec_build *e, struct rslc_var *first)
{
   const struct shader_build *sb = e->sb;
   struct rslc_var *tex, *color0, *color1;
   tex = rslc_b_local(sb->b, "texSample", sb->f[4], 0, false);
   color0 = rslc_b_local(sb->b, "color0", sb->f[4], 0, false);
   color1 = rslc_b_local(sb->b, "color1", sb->f[4], 0, false);
   sb_set(sb, ec_r(sb, tex), ec_sample(e, 0, "rgba"));
   sb_set(sb, ec_swz(sb, color0, "b"), ec_swz(sb, tex, "a"));
   sb_set(sb, ec_swz(sb, color0, "g"), ec_swz(sb, tex, "r"));
   sb_set(sb, ec_swz(sb, color1, "b"), ec_swz(sb, tex, "g"));
   sb_set(sb, ec_swz(sb, color1, "g"), ec_swz(sb, tex, "b"));
   sb_set(sb, ec_r(sb, tex), ec_sample(e, 1, "rgba"));
   sb_set(sb, ec_swz(sb, color0, "r"), ec_swz(sb, tex, "a"));
   sb_set(sb, ec_swz(sb, color0, "a"), ec_swz(sb, tex, "r"));
   sb_set(sb, ec_swz(sb, color1, "r"), ec_swz(sb, tex, "g"));
   sb_set(sb, ec_swz(sb, color1, "a"), ec_swz(sb, tex, "b"));
   sb_set(sb, ec_r(sb, e->ocol0),
         rslc_b_select(sb->b, ec_r(sb, first), ec_r(sb, color0), ec_r(sb, color1)));
}

/* color0, color1 to 4 bits; ocol0 = (color0 * 16.0 + color1) / 255.0; */
static void ec_pack4(const struct ec_build *e, struct rslc_var *color0, struct rslc_var *color1)
{
   const struct shader_build *sb = e->sb;
   sb_set(sb, ec_r(sb, color0), ec_bit_depth(sb, 4, ec_r(sb, color0)));
   sb_set(sb, ec_r(sb, color1), ec_bit_depth(sb, 4, ec_r(sb, color1)));
   sb_set(sb, ec_r(sb, e->ocol0),
         sb_bin(sb, RSLC_B_DIV,
               sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_MUL, ec_r(sb, color0), sb_f(sb, 16.0)),
                     ec_r(sb, color1)),
               sb_f(sb, 255.0)));
}

static void ec_c4(const struct ec_build *e, const char *comp)
{
   static const char *const dst[4] = {"b", "g", "r", "a"};
   const struct shader_build *sb = e->sb;
   struct rslc_var *color0, *color1;
   int k;
   color0 = rslc_b_local(sb->b, "color0", sb->f[4], 0, false);
   color1 = rslc_b_local(sb->b, "color1", sb->f[4], 0, false);
   for (k = 0; k < 8; k++)
      sb_set(sb, ec_swz(sb, (k & 1) ? color1 : color0, dst[k >> 1]), ec_sample(e, k, comp));
   ec_pack4(e, color0, color1);
}

static void ec_c8(const struct ec_build *e, const char *comp)
{
   static const char *const dst[4] = {"b", "g", "r", "a"};
   int k;
   for (k = 0; k < 4; k++)
      sb_set(e->sb, ec_o(e, dst[k]), ec_sample(e, k, comp));
}

static void ec_cc4(const struct ec_build *e, const char *comp)
{
   static const char *const dst[4] = {"b", "g", "r", "a"};
   const struct shader_build *sb = e->sb;
   struct rslc_var *tex, *color0, *color1;
   int k;
   tex = rslc_b_local(sb->b, "texSample", sb->f[2], 0, false);
   color0 = rslc_b_local(sb->b, "color0", sb->f[4], 0, false);
   color1 = rslc_b_local(sb->b, "color1", sb->f[4], 0, false);
   for (k = 0; k < 4; k++)
   {
      sb_set(sb, ec_r(sb, tex), ec_sample(e, k, comp));
      sb_set(sb, ec_swz(sb, color0, dst[k]), ec_swz(sb, tex, "x"));
      sb_set(sb, ec_swz(sb, color1, dst[k]), ec_swz(sb, tex, "y"));
   }
   ec_pack4(e, color0, color1);
}

static void ec_cc8(const struct ec_build *e, const char *comp)
{
   sb_set(e->sb, ec_o(e, "bg"), ec_sample(e, 0, comp));
   sb_set(e->sb, ec_o(e, "ra"), ec_sample(e, 1, comp));
}

static void ec_xfb(const struct ec_build *e)
{
   static const char *const dst[4] = {"b", "g", "r", "a"};
   const struct shader_build *sb = e->sb;
   struct rslc_var *color0, *color1, *k[3], *average;
   int c;
   color0 = rslc_b_local(sb->b, "color0", sb->f[4], ec_f4i(sb, 0, 0, 0, 1), false);
   color1 = rslc_b_local(sb->b, "color1", sb->f[4], ec_f4i(sb, 0, 0, 0, 1), false);
   sb_set(sb, ec_swz(sb, color0, "rgb"), ec_sample(e, 0, "rgb"));
   sb_set(sb, ec_swz(sb, color1, "rgb"), ec_sample(e, 1, "rgb"));
   /* Convert to YUV. Intensity/YUV format conversion constants determined by hardware testing */
   k[0] = rslc_b_local(sb->b, "y_const", sb->f[4], ec_f4i(sb, 66, 129, 25, 16), true);
   k[1] = rslc_b_local(sb->b, "u_const", sb->f[4], ec_f4i(sb, -38, -74, 112, 128), true);
   k[2] = rslc_b_local(sb->b, "v_const", sb->f[4], ec_f4i(sb, 112, -94, -18, 128), true);
   average = rslc_b_local(sb->b, "average", sb->f[4],
         sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_ADD, ec_r(sb, color0), ec_r(sb, color1)),
               sb_f(sb, 0.5)),
         false);
   /* TODO: check rounding */
   for (c = 0; c < 4; c++)
   {
      /* b: color0 y, g: average u, r: color1 y, a: average v */
      struct rslc_var *v = c == 0 ? color0 : c == 2 ? color1 : average;
      struct rslc_var *kc = c == 1 ? k[1] : c == 3 ? k[2] : k[0];
      sb_set(sb, ec_o(e, dst[c]),
            sb_bin(sb, RSLC_B_DIV,
                  sb_call(sb, "round", 1, sb_call(sb, "dot", 2, ec_r(sb, v), ec_r(sb, kc))),
                  sb_f(sb, 256.0)));
   }
}

bool efb_encoding_shader_build(struct shader_build *sb, const void *arg)
{
   static const char *const names[EC_COUNT] = {
         "position", "y_scale", "gamma_rcp", "clamp_tb", "filter_coefficients", "copy_flags"};
   const struct efb_encoding_args *a = (const struct efb_encoding_args *)arg;
   const EFBCopyFormat format = a->format;
   const struct rslc_type *types[EC_COUNT];
   struct ec_build eb;
   struct ec_build *e = &eb;
   struct rslc_b_quals q;
   struct rslc_var *sample_uv, *uv1, *x_block, *y_block, *first = NULL, *offset_in_block;
   struct rslc_var *y_off, *x_off;
   struct rslc_func *fmain;
   const int blkW = efb_copy_block_width(format);
   const int blkH = efb_copy_block_height(format);
   int samples = efb_encoding_sample_count(format);

   memset(e, 0, sizeof(*e));
   e->sb = sb;
   e->api_type = a->api_type;

   /* left, top, of source rectangle within source texture
    * width of the destination rectangle, scale_factor (1 or 2) */
   types[EC_POSITION] = sb->i[4];
   types[EC_Y_SCALE] = types[EC_GAMMA_RCP] = sb->f[1];
   types[EC_CLAMP_TB] = sb->f[2];
   types[EC_FILTER_COEFFICIENTS] = sb->u[3];
   types[EC_COPY_FLAGS] = sb->u[1];
   rslc_b_quals_init(&q);
   sb_ubo(sb, &q, 1);
   rslc_b_block_q(sb->b, &q, "PSBlock", NULL, types, names, EC_COUNT, e->ps);
   {
      static const char *const vnames[1] = {"v_tex0"};
      const struct rslc_type *vtypes[1];
      vtypes[0] = sb->f[3];
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_IN;
      q.location = sb_varying_location(sb, 0);
      if (g_backend_info.bSupportsGeometryShaders)
         rslc_b_io_block(sb->b, &q, "VertexData", NULL, vtypes, vnames, NULL, NULL, 1, -1);
      else
         rslc_b_declare(sb->b, &q, "v_tex0", sb->f[3], 0);
   }
   rslc_b_quals_init(&q);
   sb_sampler(sb, &q, 0);
   e->samp0 = rslc_b_declare(sb->b, &q, "samp0",
         rslc_b_sampler_type(sb->b, RSLC_B_SAMPLER_2D_ARRAY, RSLC_BASE_FLOAT), 0);
   rslc_b_quals_init(&q);
   q.storage = RSLC_B_ST_OUT;
   q.location = sb_output_location(sb, 0);
   e->ocol0 = rslc_b_declare(sb->b, &q, "ocol0", sb->f[4], 0);

   ec_format_functions(e);
   ec_sample_functions(e);

   /* Block dimensions   : widthStride, heightStride
    * Texture dimensions : width, height, x offset, y offset */
   fmain = rslc_b_func(sb->b, "main", sb->v, 0, NULL, NULL, NULL);
   rslc_b_func_begin(sb->b, fmain);
   sample_uv = rslc_b_local(sb->b, "sampleUv", sb->i[2], 0, false);
   uv1 = rslc_b_local(sb->b, "uv1", sb->i[2],
         sb_con(sb, sb->i[2], 1, sb_swz(sb, sb_bi(sb, "gl_FragCoord"), "xy")), false);
   x_block = rslc_b_local(sb->b, "x_block_position", sb->i[1],
         sb_bin(sb, RSLC_B_SHL,
               sb_bin(sb, RSLC_B_SHR, ec_swz(sb, uv1, "x"),
                     sb_i(sb, common_int_log2(blkH * blkW / samples))),
               sb_i(sb, common_int_log2(blkW))),
         false);
   y_block = rslc_b_local(sb->b, "y_block_position", sb->i[1],
         sb_bin(sb, RSLC_B_SHL, ec_swz(sb, uv1, "y"), sb_i(sb, common_int_log2(blkH))), false);
   if (samples == 1)
   {
      /* With samples == 1, we write out pairs of blocks; one A8R8, one G8B8. */
      first = rslc_b_local(sb->b, "first", sb->bl,
            sb_bin(sb, RSLC_B_EQ,
                  sb_bin(sb, RSLC_B_BAND, ec_swz(sb, uv1, "x"), sb_i(sb, blkH * blkW / 2)),
                  sb_i(sb, 0)),
            false);
      samples = 2;
   }
   offset_in_block = rslc_b_local(sb->b, "offset_in_block", sb->i[1],
         sb_bin(sb, RSLC_B_BAND, ec_swz(sb, uv1, "x"), sb_i(sb, (blkH * blkW / samples) - 1)),
         false);
   y_off = rslc_b_local(sb->b, "y_offset_in_block", sb->i[1],
         sb_bin(sb, RSLC_B_SHR, ec_r(sb, offset_in_block),
               sb_i(sb, common_int_log2(blkW / samples))),
         false);
   x_off = rslc_b_local(sb->b, "x_offset_in_block", sb->i[1],
         sb_bin(sb, RSLC_B_SHL,
               sb_bin(sb, RSLC_B_BAND, ec_r(sb, offset_in_block), sb_i(sb, (blkW / samples) - 1)),
               sb_i(sb, common_int_log2(samples))),
         false);
   sb_set(sb, ec_swz(sb, sample_uv, "x"),
         sb_bin(sb, RSLC_B_ADD, ec_r(sb, x_block), ec_r(sb, x_off)));
   sb_set(sb, ec_swz(sb, sample_uv, "y"),
         sb_bin(sb, RSLC_B_ADD, ec_r(sb, y_block), ec_r(sb, y_off)));

   /* sampleUv is the sample position in (int)gx_coords */
   e->uv0 = rslc_b_local(
         sb->b, "uv0", sb->f[2], sb_con(sb, sb->f[2], 1, ec_r(sb, sample_uv)), false);
   /* Move to center of pixel */
   sb_op_set(
         sb, RSLC_B_ADD, ec_r(sb, e->uv0), sb_con(sb, sb->f[2], 2, sb_f(sb, 0.5), sb_f(sb, 0.5)));
   /* Scale by two if needed (also move to pixel borders so that linear filtering will average
    * adjacent pixel) */
   sb_op_set(sb, RSLC_B_MUL, ec_r(sb, e->uv0),
         sb_con(sb, sb->f[1], 1, ec_swz(sb, e->ps[EC_POSITION], "w")));
   /* Move to copied rect */
   sb_op_set(sb, RSLC_B_ADD, ec_r(sb, e->uv0),
         sb_con(sb, sb->f[2], 1, ec_swz(sb, e->ps[EC_POSITION], "xy")));
   /* Normalize to [0:1] */
   sb_op_set(sb, RSLC_B_DIV, ec_r(sb, e->uv0),
         sb_con(sb, sb->f[2], 2, sb_i(sb, GFX_NATIVE_EFB_WIDTH), sb_i(sb, GFX_NATIVE_EFB_HEIGHT)));
   /* Apply the y scaling */
   sb_op_set(sb, RSLC_B_DIV, ec_r(sb, e->uv0),
         sb_con(sb, sb->f[2], 2, sb_i(sb, 1), ec_r(sb, e->ps[EC_Y_SCALE])));
   /* OGL has to flip up and down */
   if (a->api_type == API_TYPE_OPENGL)
      sb_set(sb, ec_swz(sb, e->uv0, "y"),
            sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), ec_swz(sb, e->uv0, "y")));
   e->pixel_size = rslc_b_local(sb->b, "pixel_size", sb->f[2],
         sb_bin(sb, RSLC_B_DIV,
               sb_con(sb, sb->f[2], 2, ec_swz(sb, e->ps[EC_POSITION], "w"),
                     ec_swz(sb, e->ps[EC_POSITION], "w")),
               sb_con(sb, sb->f[2], 2, sb_i(sb, GFX_NATIVE_EFB_WIDTH),
                     sb_i(sb, GFX_NATIVE_EFB_HEIGHT))),
         false);

   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         ec_c4(e, "r");
         break;
      case EFB_COPY_FORMAT_RA4:
         ec_cc4(e, "ar");
         break;
      case EFB_COPY_FORMAT_RA8:
         ec_cc8(e, "ar");
         break;
      case EFB_COPY_FORMAT_RGB565:
         ec_rgb565(e);
         break;
      case EFB_COPY_FORMAT_RGB5A3:
         ec_rgb5a3(e);
         break;
      case EFB_COPY_FORMAT_RGBA8:
         ec_rgba8(e, first);
         break;
      case EFB_COPY_FORMAT_A8:
         ec_c8(e, "a");
         break;
      case EFB_COPY_FORMAT_R8_0X1:
      case EFB_COPY_FORMAT_R8:
         ec_c8(e, "r");
         break;
      case EFB_COPY_FORMAT_G8:
         ec_c8(e, "g");
         break;
      case EFB_COPY_FORMAT_B8:
         ec_c8(e, "b");
         break;
      case EFB_COPY_FORMAT_RG8:
         ec_cc8(e, "gr");
         break;
      case EFB_COPY_FORMAT_GB8:
         ec_cc8(e, "bg");
         break;
      case EFB_COPY_FORMAT_XFB:
         ec_xfb(e);
         break;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Invalid EFB Copy Format %u! (efb_encoding_shader_build)", (unsigned)format);
         break;
   }
   return rslc_b_func_end(sb->b);
}

/* clang-format off */
/* NOTE: In these uniforms, a row refers to a row of blocks, not texels. A string of C89 has no
 * room for the whole text: it is in pieces, up to the NULL. */
static const char *const decoding_header[] = {
   "\n#if defined(PALETTE_FORMAT_IA8) || defined(PALETTE_FORMAT_RGB565) || "
   "defined(PALETTE_FORMAT_RGB5A3)\n"
   "#define HAS_PALETTE 1\n"
   "#endif\n"
   "\nUBO_BINDING(std140, 1) uniform UBO {\n"
   "  uint2 u_dst_size;\n"
   "  uint2 u_src_size;\n"
   "  uint u_src_offset;\n"
   "  uint u_src_row_stride;\n"
   "  uint u_palette_offset;\n"
   "};\n"
   "\n#if defined(API_METAL)\n"
   "\n// The buffers are read a word at a time: bytes and halves are picked out\n"
   "// of it, the first in the low bits.\n"
   "#if defined(TEXEL_BUFFER_FORMAT_R8)\n",
   "  SSBO_BINDING(0) readonly buffer Input { uint s_input_buffer[]; };\n"
   "  #define FETCH(offset) ((s_input_buffer[uint(offset) >> 2] >> ((uint(offset) & 3u) << "
   "3)) & 0xFFu)\n"
   "#elif defined(TEXEL_BUFFER_FORMAT_R16)\n"
   "  SSBO_BINDING(0) readonly buffer Input { uint s_input_buffer[]; };\n"
   "  #define FETCH(offset) ((s_input_buffer[uint(offset) >> 1] >> ((uint(offset) & 1u) << "
   "4)) & 0xFFFFu)\n"
   "#elif defined(TEXEL_BUFFER_FORMAT_RGBA8)\n",
   "  SSBO_BINDING(0) readonly buffer Input { uint s_input_buffer[]; };\n"
   "  #define FETCH(offset) ((uvec4(s_input_buffer[uint(offset)]) >> uvec4(0u, 8u, 16u, "
   "24u)) & 0xFFu)\n"
   "#elif defined(TEXEL_BUFFER_FORMAT_R32G32)\n"
   "  SSBO_BINDING(0) readonly buffer Input { uvec2 s_input_buffer[]; };\n"
   "  #define FETCH(offset) s_input_buffer[offset]\n"
   "#else\n"
   "  #error No texel buffer?\n"
   "#endif\n"
   "\n#ifdef HAS_PALETTE\n"
   "  SSBO_BINDING(1) readonly buffer Palette { uint s_palette_buffer[]; };\n",
   "  #define FETCH_PALETTE(offset) ((s_palette_buffer[uint(offset) >> 1] >> ((uint(offset) "
   "& 1u) << 4)) & 0xFFFFu)\n"
   "#endif\n"
   "\n#else\n"
   "\nTEXEL_BUFFER_BINDING(0) uniform usamplerBuffer s_input_buffer;\n"
   "\n#if defined(TEXEL_BUFFER_FORMAT_R8) || defined(TEXEL_BUFFER_FORMAT_R16)\n"
   "  #define FETCH(offset) texelFetch(s_input_buffer, int((offset) + u_src_offset)).r\n"
   "#elif defined(TEXEL_BUFFER_FORMAT_RGBA8)\n"
   "  #define FETCH(offset) texelFetch(s_input_buffer, int((offset) + u_src_offset))\n",
   "#elif defined(TEXEL_BUFFER_FORMAT_R32G32)\n"
   "  #define FETCH(offset) texelFetch(s_input_buffer, int((offset) + u_src_offset)).rg\n"
   "#else\n"
   "  #error No texel buffer?\n"
   "#endif\n"
   "\n#ifdef HAS_PALETTE\n"
   "  TEXEL_BUFFER_BINDING(1) uniform usamplerBuffer s_palette_buffer;\n"
   "  #define FETCH_PALETTE(offset) texelFetch(s_palette_buffer, int((offset) + "
   "u_palette_offset)).r\n"
   "#endif\n"
   "\n#endif // defined(API_METAL)\n"
   "IMAGE_BINDING(rgba8, 0) uniform writeonly image2DArray output_image;\n"
   "\n",
   "#define GROUP_MEMORY_BARRIER_WITH_SYNC memoryBarrierShared(); barrier();\n"
   "#define GROUP_SHARED shared\n"
   "\n#define DEFINE_MAIN(lx, ly) \\\n"
   "  layout(local_size_x = lx, local_size_y = ly) in; \\\n"
   "  void main()\n"
   "\nuint Swap16(uint v)\n"
   "{\n"
   "  // Convert BE to LE.\n"
   "  return ((v >> 8) | (v << 8)) & 0xFFFFu;\n"
   "}\n"
   "\nuint Convert3To8(uint v)\n"
   "{\n"
   "  // Swizzle bits: 00000123 -> 12312312\n"
   "  return (v << 5) | (v << 2) | (v >> 1);\n"
   "}\n"
   "uint Convert4To8(uint v)\n"
   "{\n"
   "  // Swizzle bits: 00001234 -> 12341234\n",
   "  return (v << 4) | v;\n"
   "}\n"
   "uint Convert5To8(uint v)\n"
   "{\n"
   "  // Swizzle bits: 00012345 -> 12345123\n"
   "  return (v << 3) | (v >> 2);\n"
   "}\n"
   "uint Convert6To8(uint v)\n"
   "{\n"
   "  // Swizzle bits: 00123456 -> 12345612\n"
   "  return (v << 2) | (v >> 4);\n"
   "}\n"
   "\nuint GetTiledTexelOffset(uint2 block_size, uint2 coords)\n"
   "{\n"
   "  uint2 block = coords / block_size;\n"
   "  uint2 offset = coords % block_size;\n"
   "  uint buffer_pos = 0u;\n"
   "  buffer_pos += block.y * u_src_row_stride;\n",
   "  buffer_pos += block.x * (block_size.x * block_size.y);\n"
   "  buffer_pos += offset.y * block_size.x;\n"
   "  buffer_pos += offset.x;\n"
   "  return buffer_pos;\n"
   "}\n"
   "\n#if defined(HAS_PALETTE)\n"
   "uint4 GetPaletteColor(uint index)\n"
   "{\n"
   "  // Fetch and swap BE to LE.\n"
   "  uint val = Swap16(FETCH_PALETTE(index));\n"
   "\n  uint4 color;\n"
   "#if defined(PALETTE_FORMAT_IA8)\n"
   "  uint a = bitfieldExtract(val, 8, 8);\n"
   "  uint i = bitfieldExtract(val, 0, 8);\n"
   "  color = uint4(i, i, i, a);\n"
   "#elif defined(PALETTE_FORMAT_RGB565)\n",
   "  color.x = Convert5To8(bitfieldExtract(val, 11, 5));\n"
   "  color.y = Convert6To8(bitfieldExtract(val, 5, 6));\n"
   "  color.z = Convert5To8(bitfieldExtract(val, 0, 5));\n"
   "  color.a = 255u;\n"
   "\n#elif defined(PALETTE_FORMAT_RGB5A3)\n"
   "  if ((val & 0x8000u) != 0u)\n"
   "  {\n"
   "    color.x = Convert5To8(bitfieldExtract(val, 10, 5));\n"
   "    color.y = Convert5To8(bitfieldExtract(val, 5, 5));\n"
   "    color.z = Convert5To8(bitfieldExtract(val, 0, 5));\n"
   "    color.a = 255u;\n"
   "  }\n"
   "  else\n"
   "  {\n",
   "    color.a = Convert3To8(bitfieldExtract(val, 12, 3));\n"
   "    color.r = Convert4To8(bitfieldExtract(val, 8, 4));\n"
   "    color.g = Convert4To8(bitfieldExtract(val, 4, 4));\n"
   "    color.b = Convert4To8(bitfieldExtract(val, 0, 4));\n"
   "  }\n"
   "#else\n"
   "  // Not used.\n"
   "  color = uint4(0, 0, 0, 0);\n"
   "#endif\n"
   "\n  return color;\n"
   "}\n"
   "\nfloat4 GetPaletteColorNormalized(uint index)\n"
   "{\n"
   "  uint4 color = GetPaletteColor(index);\n"
   "  return float4(color) / 255.0;\n"
   "}\n"
   "#endif // defined(HAS_PALETTE)\n"
   "\n",
   NULL};

static const char *const decoding_i4[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 8x8 blocks, 4 bits per pixel\n"
   "        // We need to do the tiling manually here because the texel size is smaller than\n"
   "        // the size of the buffer elements.\n"
   "        uint2 block = coords.xy / 8u;\n"
   "        uint2 offset = coords.xy % 8u;\n"
   "        uint buffer_pos = 0u;\n"
   "        buffer_pos += block.y * u_src_row_stride;\n"
   "        buffer_pos += block.x * 32u;\n",
   "        buffer_pos += offset.y * 4u;\n"
   "        buffer_pos += offset.x / 2u;\n"
   "\n        // Select high nibble for odd texels, low for even.\n"
   "        uint val = FETCH(buffer_pos);\n"
   "        uint i;\n"
   "        if ((coords.x & 1u) == 0u)\n"
   "          i = Convert4To8((val >> 4));\n"
   "        else\n"
   "          i = Convert4To8((val & 0x0Fu));\n"
   "\n        uint4 color = uint4(i, i, i, i);\n"
   "        float4 norm_color = float4(color) / 255.0;\n"
   "\n",
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "\n      ",
   NULL};

static const char *const decoding_ia4[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 8x4 blocks, 8 bits per pixel\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(8u, 4u), coords);\n"
   "        uint val = FETCH(buffer_pos);\n"
   "        uint i = Convert4To8((val & 0x0Fu));\n"
   "        uint a = Convert4To8((val >> 4));\n"
   "        uint4 color = uint4(i, i, i, a);\n"
   "        float4 norm_color = float4(color) / 255.0;\n"
   "\n",
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_i8[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 8x4 blocks, 8 bits per pixel\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(8u, 4u), coords);\n"
   "        uint i = FETCH(buffer_pos);\n"
   "        uint4 color = uint4(i, i, i, i);\n"
   "        float4 norm_color = float4(color) / 255.0;\n"
   "\n        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_ia8[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 4x4 blocks, 16 bits per pixel\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(4u, 4u), coords);\n"
   "        uint val = FETCH(buffer_pos);\n"
   "        uint a = (val & 0xFFu);\n"
   "        uint i = (val >> 8);\n"
   "        uint4 color = uint4(i, i, i, a);\n"
   "        float4 norm_color = float4(color) / 255.0;\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_rgb565[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 4x4 blocks\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(4u, 4u), coords);\n"
   "        uint val = Swap16(FETCH(buffer_pos));\n"
   "\n        uint4 color;\n"
   "        color.x = Convert5To8(bitfieldExtract(val, 11, 5));\n"
   "        color.y = Convert6To8(bitfieldExtract(val, 5, 6));\n"
   "        color.z = Convert5To8(bitfieldExtract(val, 0, 5));\n"
   "        color.a = 255u;\n"
   "\n",
   "        float4 norm_color = float4(color) / 255.0;\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "\n      ",
   NULL};

static const char *const decoding_rgb5a3[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 4x4 blocks\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(4u, 4u), coords);\n"
   "        uint val = Swap16(FETCH(buffer_pos));\n"
   "\n        uint4 color;\n"
   "        if ((val & 0x8000u) != 0u)\n"
   "        {\n"
   "          color.x = Convert5To8(bitfieldExtract(val, 10, 5));\n"
   "          color.y = Convert5To8(bitfieldExtract(val, 5, 5));\n",
   "          color.z = Convert5To8(bitfieldExtract(val, 0, 5));\n"
   "          color.a = 255u;\n"
   "        }\n"
   "        else\n"
   "        {\n"
   "          color.a = Convert3To8(bitfieldExtract(val, 12, 3));\n"
   "          color.r = Convert4To8(bitfieldExtract(val, 8, 4));\n"
   "          color.g = Convert4To8(bitfieldExtract(val, 4, 4));\n"
   "          color.b = Convert4To8(bitfieldExtract(val, 0, 4));\n"
   "        }\n"
   "\n        float4 norm_color = float4(color) / 255.0;\n",
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "\n      ",
   NULL};

static const char *const decoding_rgba8[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 4x4 blocks\n"
   "        // We can't use the normal calculation function, as these are packed as the AR "
   "channels\n"
   "        // for the entire block, then the GB channels afterwards.\n"
   "        uint2 block = coords.xy / 4u;\n"
   "        uint2 offset = coords.xy % 4u;\n"
   "        uint buffer_pos = 0u;\n"
   "\n",
   "        // Our buffer has 16-bit elements, so the offsets here are half what they would "
   "be in bytes.\n"
   "        buffer_pos += block.y * u_src_row_stride;\n"
   "        buffer_pos += block.x * 32u;\n"
   "        buffer_pos += offset.y * 4u;\n"
   "        buffer_pos += offset.x;\n"
   "\n        // The two GB channels follow after the block's AR channels.\n"
   "        uint val1 = FETCH(buffer_pos +  0u);\n"
   "        uint val2 = FETCH(buffer_pos + 16u);\n"
   "\n        uint4 color;\n"
   "        color.a = (val1 & 0xFFu);\n",
   "        color.r = (val1 >> 8);\n"
   "        color.g = (val2 & 0xFFu);\n"
   "        color.b = (val2 >> 8);\n"
   "\n        float4 norm_color = float4(color) / 255.0;\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_cmpr[] = {
   "\n      // In the compute version of this decoder, we flatten the blocks to a "
   "one-dimension array.\n"
   "      // Each group is subdivided into 16, and the first thread in each group fetches "
   "the DXT data.\n"
   "      // All threads then calculate the possible colors for the block and write to the "
   "output image.\n"
   "\n      #define GROUP_SIZE 64u\n"
   "      #define BLOCK_SIZE_X 4u\n"
   "      #define BLOCK_SIZE_Y 4u\n"
   "      #define BLOCK_SIZE (BLOCK_SIZE_X * BLOCK_SIZE_Y)\n",
   "      #define BLOCKS_PER_GROUP (GROUP_SIZE / BLOCK_SIZE)\n"
   "\n      uint DXTBlend(uint v1, uint v2)\n"
   "      {\n"
   "        // 3/8 blend, which is close to 1/3\n"
   "        return ((v1 * 3u + v2 * 5u) >> 3);\n"
   "      }\n"
   "\n      GROUP_SHARED uint2 shared_temp[BLOCKS_PER_GROUP];\n"
   "\n      DEFINE_MAIN(GROUP_SIZE, 1)\n"
   "      {\n"
   "        uint local_thread_id = gl_LocalInvocationID.x;\n"
   "        uint block_in_group = local_thread_id / BLOCK_SIZE;\n"
   "        uint thread_in_block = local_thread_id % BLOCK_SIZE;\n",
   "        uint block_index = gl_WorkGroupID.x * BLOCKS_PER_GROUP + block_in_group;\n"
   "\n        // Annoyingly, we can't precalculate this as a uniform because the DXT block "
   "size differs\n"
   "        // from the block size of the overall texture (4 vs 8). We can however use a "
   "multiply and\n"
   "        // subtraction to avoid the modulo for calculating the block's X coordinate.\n"
   "        uint blocks_wide = u_src_size.x / BLOCK_SIZE_X;\n"
   "        uint2 block_coords;\n",
   "        block_coords.y = block_index / blocks_wide;\n"
   "        block_coords.x = block_index - (block_coords.y * blocks_wide);\n"
   "\n        // Only the first thread for each block reads from the texel buffer.\n"
   "        if (thread_in_block == 0u)\n"
   "        {\n"
   "          // Calculate tiled block coordinates.\n"
   "          uint2 tile_block_coords = block_coords / 2u;\n"
   "          uint2 subtile_block_coords = block_coords % 2u;\n"
   "          uint buffer_pos = 0u;\n",
   "          buffer_pos += tile_block_coords.y * u_src_row_stride;\n"
   "          buffer_pos += tile_block_coords.x * 4u;\n"
   "          buffer_pos += subtile_block_coords.y * 2u;\n"
   "          buffer_pos += subtile_block_coords.x;\n"
   "\n          // Read the entire DXT block to shared memory.\n"
   "          uint2 raw_data = FETCH(buffer_pos);\n"
   "          shared_temp[block_in_group] = raw_data;\n"
   "        }\n"
   "\n        // Ensure store is completed before the remaining threads in the block continue.\n",
   "        GROUP_MEMORY_BARRIER_WITH_SYNC;\n"
   "\n        // Unpack colors and swap BE to LE.\n"
   "        uint2 raw_data = shared_temp[block_in_group];\n"
   "        uint swapped = ((raw_data.x & 0xFF00FF00u) >> 8) | ((raw_data.x & 0x00FF00FFu) "
   "<< 8);\n"
   "        uint c1 = swapped & 0xFFFFu;\n"
   "        uint c2 = swapped >> 16;\n"
   "\n        // Expand 5/6 bit channels to 8-bits per channel.\n"
   "        uint blue1 = Convert5To8(bitfieldExtract(c1, 0, 5));\n",
   "        uint blue2 = Convert5To8(bitfieldExtract(c2, 0, 5));\n"
   "        uint green1 = Convert6To8(bitfieldExtract(c1, 5, 6));\n"
   "        uint green2 = Convert6To8(bitfieldExtract(c2, 5, 6));\n"
   "        uint red1 = Convert5To8(bitfieldExtract(c1, 11, 5));\n"
   "        uint red2 = Convert5To8(bitfieldExtract(c2, 11, 5));\n"
   "\n        // Determine the four colors the block can use.\n"
   "        // It's quicker to just precalculate all four colors rather than branching on "
   "the index.\n",
   "        // NOTE: These must be masked with 0xFF. This is done at the normalization "
   "stage below.\n"
   "        uint4 color0, color1, color2, color3;\n"
   "        color0 = uint4(red1, green1, blue1, 255u);\n"
   "        color1 = uint4(red2, green2, blue2, 255u);\n"
   "        if (c1 > c2)\n"
   "        {\n"
   "          color2 = uint4(DXTBlend(red2, red1), DXTBlend(green2, green1), "
   "DXTBlend(blue2, blue1), 255u);\n",
   "          color3 = uint4(DXTBlend(red1, red2), DXTBlend(green1, green2), "
   "DXTBlend(blue1, blue2), 255u);\n"
   "        }\n"
   "        else\n"
   "        {\n"
   "          color2 = uint4((red1 + red2) / 2u, (green1 + green2) / 2u, (blue1 + blue2) / "
   "2u, 255u);\n"
   "          color3 = uint4((red1 + red2) / 2u, (green1 + green2) / 2u, (blue1 + blue2) / "
   "2u, 0u);\n"
   "        }\n"
   "\n        // Calculate the texel coordinates that we will write to.\n",
   "        // The divides/modulo here should be turned into a shift/binary AND.\n"
   "        uint local_y = thread_in_block / BLOCK_SIZE_X;\n"
   "        uint local_x = thread_in_block % BLOCK_SIZE_X;\n"
   "        uint global_x = block_coords.x * BLOCK_SIZE_X + local_x;\n"
   "        uint global_y = block_coords.y * BLOCK_SIZE_Y + local_y;\n"
   "\n        // Use the coordinates within the block to shift the 32-bit value containing\n"
   "        // all 16 indices to a single 2-bit index.\n",
   "        uint index = bitfieldExtract(raw_data.y, int((local_y * 8u) + (6u - local_x * "
   "2u)), 2);\n"
   "\n        // Select the un-normalized color from the precalculated color array.\n"
   "        // Using a switch statement here removes the need for dynamic indexing of an array.\n"
   "        uint4 color;\n"
   "        switch (index)\n"
   "        {\n"
   "        case 0u:  color = color0;   break;\n"
   "        case 1u:  color = color1;   break;\n"
   "        case 2u:  color = color2;   break;\n",
   "        case 3u:  color = color3;   break;\n"
   "        default:  color = color0;   break;\n"
   "        }\n"
   "\n        // Normalize and write to the output image.\n"
   "        float4 norm_color = float4(color & 0xFFu) / 255.0;\n"
   "        imageStore(output_image, int3(int2(uint2(global_x, global_y)), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_c4[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 8x8 blocks, 4 bits per pixel\n"
   "        // We need to do the tiling manually here because the texel size is smaller than\n"
   "        // the size of the buffer elements.\n"
   "        uint2 block = coords.xy / 8u;\n"
   "        uint2 offset = coords.xy % 8u;\n"
   "        uint buffer_pos = 0u;\n"
   "        buffer_pos += block.y * u_src_row_stride;\n"
   "        buffer_pos += block.x * 32u;\n",
   "        buffer_pos += offset.y * 4u;\n"
   "        buffer_pos += offset.x / 2u;\n"
   "\n        // Select high nibble for odd texels, low for even.\n"
   "        uint val = FETCH(buffer_pos);\n"
   "        uint index = ((coords.x & 1u) == 0u) ? (val >> 4) : (val & 0x0Fu);\n"
   "        float4 norm_color = GetPaletteColorNormalized(index);\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "\n      ",
   NULL};

static const char *const decoding_c8[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 8x4 blocks, 8 bits per pixel\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(8u, 4u), coords);\n"
   "        uint index = FETCH(buffer_pos);\n"
   "        float4 norm_color = GetPaletteColorNormalized(index);\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

static const char *const decoding_c14x2[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 coords = gl_GlobalInvocationID.xy;\n"
   "\n        // Tiled in 4x4 blocks, 16 bits per pixel\n"
   "        uint buffer_pos = GetTiledTexelOffset(uint2(4u, 4u), coords);\n"
   "        uint index = Swap16(FETCH(buffer_pos)) & 0x3FFFu;\n"
   "        float4 norm_color = GetPaletteColorNormalized(index);\n"
   "        imageStore(output_image, int3(int2(coords), 0), norm_color);\n"
   "      }\n"
   "      ",
   NULL};

/* We do the inverse BT.601 conversion for YCbCr to RGB
 * http://www.equasys.de/colorconversion.html#YCbCr-RGBColorFormatConversion
 * TODO: Use more precise numbers for this conversion (although on real hardware, the XFB isn't
 * in a real texture format, so does this conversion actually ever happen?) */
static const char *const decoding_xfb[] = {
   "\n      DEFINE_MAIN(8, 8)\n"
   "      {\n"
   "        uint2 uv = gl_GlobalInvocationID.xy;\n"
   "        uint buffer_pos = (uv.y * u_src_row_stride) + (uv.x / 2u);\n"
   "        float4 yuyv = float4(FETCH(buffer_pos));\n"
   "\n        float y = (uv.x & 1u) != 0u ? yuyv.b : yuyv.r;\n"
   "\n        float yComp = 1.164 * (y - 16.0);\n"
   "        float uComp = yuyv.g - 128.0;\n"
   "        float vComp = yuyv.a - 128.0;\n"
   "\n        float4 rgb = float4(yComp + (1.596 * vComp),\n",
   "                        yComp - (0.813 * vComp) - (0.391 * uComp),\n"
   "                        yComp + (2.018 * uComp),\n"
   "                        255.0);\n"
   "        float4 rgba_norm = rgb / 255.0;\n"
   "        imageStore(output_image, int3(int2(uv), 0), rgba_norm);\n"
   "      }\n"
   "      ",
   NULL};

static const struct
{
   TextureFormat format;
   struct decoding_shader_info info;
} decoding_shaders[] = {
   {TEXTURE_FORMAT_I4, {TEXEL_BUFFER_FORMAT_R8_UINT, 0, 8, 8, false, decoding_i4}},
   {TEXTURE_FORMAT_IA4, {TEXEL_BUFFER_FORMAT_R8_UINT, 0, 8, 8, false, decoding_ia4}},
   {TEXTURE_FORMAT_I8, {TEXEL_BUFFER_FORMAT_R8_UINT, 0, 8, 8, false, decoding_i8}},
   {TEXTURE_FORMAT_IA8, {TEXEL_BUFFER_FORMAT_R16_UINT, 0, 8, 8, false, decoding_ia8}},
   {TEXTURE_FORMAT_RGB565, {TEXEL_BUFFER_FORMAT_R16_UINT, 0, 8, 8, false, decoding_rgb565}},
   {TEXTURE_FORMAT_RGB5A3, {TEXEL_BUFFER_FORMAT_R16_UINT, 0, 8, 8, false, decoding_rgb5a3}},
   {TEXTURE_FORMAT_RGBA8, {TEXEL_BUFFER_FORMAT_R16_UINT, 0, 8, 8, false, decoding_rgba8}},
   {TEXTURE_FORMAT_CMPR, {TEXEL_BUFFER_FORMAT_R32G32_UINT, 0, 64, 1, true, decoding_cmpr}},
   {TEXTURE_FORMAT_C4, {TEXEL_BUFFER_FORMAT_R8_UINT, 16 * 2, 8, 8, false, decoding_c4}},
   {TEXTURE_FORMAT_C8, {TEXEL_BUFFER_FORMAT_R8_UINT, 256 * 2, 8, 8, false, decoding_c8}},
   {TEXTURE_FORMAT_C14X2, {TEXEL_BUFFER_FORMAT_R16_UINT, 16384 * 2, 8, 8, false, decoding_c14x2}},
   {TEXTURE_FORMAT_XFB, {TEXEL_BUFFER_FORMAT_RGBA8_UINT, 0, 8, 8, false, decoding_xfb}}};
/* clang-format on */

const struct decoding_shader_info *decoding_shader_find(TextureFormat format)
{
   size_t i;
   for (i = 0; i < ARRAY_SIZE(decoding_shaders); i++)
   {
      if (decoding_shaders[i].format == format)
         return &decoding_shaders[i].info;
   }
   return NULL;
}

void decoding_shader_groups(
      const struct decoding_shader_info *info, u32 width, u32 height, u32 *groups_x, u32 *groups_y)
{
   /* Flatten to a single dimension? */
   if (info->group_flatten)
   {
      *groups_x = (width * height + (info->group_size_x - 1)) / info->group_size_x;
      *groups_y = 1;
      return;
   }

   *groups_x = (width + (info->group_size_x - 1)) / info->group_size_x;
   *groups_y = (height + (info->group_size_y - 1)) / info->group_size_y;
}

/* A text in pieces */
static void text_puts(struct shader_text *t, const char *const *pieces)
{
   for (; *pieces; pieces++)
      shader_text_puts(t, *pieces);
}

bool decoding_shader_text(
      struct shader_text *t, TextureFormat format, const TLUTFormat *palette_format)
{
   const struct decoding_shader_info *info = decoding_shader_find(format);
   if (!info)
      return false;

   if (palette_format)
   {
      switch (*palette_format)
      {
         case TLUT_FORMAT_IA8:
            shader_text_puts(t, "#define PALETTE_FORMAT_IA8 1\n");
            break;
         case TLUT_FORMAT_RGB565:
            shader_text_puts(t, "#define PALETTE_FORMAT_RGB565 1\n");
            break;
         case TLUT_FORMAT_RGB5A3:
            shader_text_puts(t, "#define PALETTE_FORMAT_RGB5A3 1\n");
            break;
         default:
            break;
      }
   }

   switch (info->buffer_format)
   {
      case TEXEL_BUFFER_FORMAT_R8_UINT:
         shader_text_puts(t, "#define TEXEL_BUFFER_FORMAT_R8 1\n");
         break;
      case TEXEL_BUFFER_FORMAT_R16_UINT:
         shader_text_puts(t, "#define TEXEL_BUFFER_FORMAT_R16 1\n");
         break;
      case TEXEL_BUFFER_FORMAT_RGBA8_UINT:
         shader_text_puts(t, "#define TEXEL_BUFFER_FORMAT_RGBA8 1\n");
         break;
      case TEXEL_BUFFER_FORMAT_R32G32_UINT:
         shader_text_puts(t, "#define TEXEL_BUFFER_FORMAT_R32G32 1\n");
         break;
      default:
         break;
   }

   text_puts(t, decoding_header);
   text_puts(t, info->text);
   return true;
}

/* clang-format off */
static const char *const palette_header[] = {
   "\nint Convert3To8(int v)\n"
   "{\n"
   "  // Swizzle bits: 00000123 -> 12312312\n"
   "  return (v << 5) | (v << 2) | (v >> 1);\n"
   "}\n"
   "int Convert4To8(int v)\n"
   "{\n"
   "  // Swizzle bits: 00001234 -> 12341234\n"
   "  return (v << 4) | v;\n"
   "}\n"
   "int Convert5To8(int v)\n"
   "{\n"
   "  // Swizzle bits: 00012345 -> 12345123\n"
   "  return (v << 3) | (v >> 2);\n"
   "}\n"
   "int Convert6To8(int v)\n"
   "{\n"
   "  // Swizzle bits: 00123456 -> 12345612\n"
   "  return (v << 2) | (v >> 4);\n"
   "}",
   NULL};
static const char *const palette_ia8[] = {
   "\nfloat4 DecodePixel(int val)\n"
   "{\n"
   "  int i = val & 0xFF;\n"
   "  int a = val >> 8;\n"
   "  return float4(i, i, i, a) / 255.0;\n"
   "}",
   NULL};
static const char *const palette_rgb565[] = {
   "\nfloat4 DecodePixel(int val)\n"
   "{\n"
   "  int r, g, b, a;\n"
   "  r = Convert5To8((val >> 11) & 0x1f);\n"
   "  g = Convert6To8((val >> 5) & 0x3f);\n"
   "  b = Convert5To8((val) & 0x1f);\n"
   "  a = 0xFF;\n"
   "  return float4(r, g, b, a) / 255.0;\n"
   "}",
   NULL};
static const char *const palette_rgb5a3[] = {
   "\nfloat4 DecodePixel(int val)\n"
   "{\n"
   "  int r,g,b,a;\n"
   "  if ((val&0x8000) > 0)\n"
   "  {\n"
   "    r=Convert5To8((val>>10) & 0x1f);\n"
   "    g=Convert5To8((val>>5 ) & 0x1f);\n"
   "    b=Convert5To8((val    ) & 0x1f);\n"
   "    a=0xFF;\n"
   "  }\n"
   "  else\n"
   "  {\n"
   "    a=Convert3To8((val>>12) & 0x7);\n"
   "    r=Convert4To8((val>>8 ) & 0xf);\n"
   "    g=Convert4To8((val>>4 ) & 0xf);\n"
   "    b=Convert4To8((val    ) & 0xf);\n"
   "  }\n"
   "  return float4(r, g, b, a) / 255.0;\n"
   "}",
   NULL};
/* clang-format on */

void palette_shader_text(struct shader_text *t, TLUTFormat palette_format, api_type_t api_type)
{
   text_puts(t, palette_header);

   switch (palette_format)
   {
      case TLUT_FORMAT_IA8:
         text_puts(t, palette_ia8);
         break;

      case TLUT_FORMAT_RGB565:
         text_puts(t, palette_rgb565);
         break;

      case TLUT_FORMAT_RGB5A3:
         text_puts(t, palette_rgb5a3);
         break;

      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Unknown format");
         break;
   }

   shader_text_puts(t, "\n");

   if (api_type == API_TYPE_METAL)
      shader_text_puts(t, "SSBO_BINDING(0) readonly buffer Palette { uint palette[]; };\n");
   else
      shader_text_puts(t, "TEXEL_BUFFER_BINDING(0) uniform usamplerBuffer samp0;\n");
   shader_text_puts(t, "SAMPLER_BINDING(1) uniform sampler2DArray samp1;\n");
   shader_text_puts(t, "UBO_BINDING(std140, 1) uniform PSBlock {\n");

   shader_text_puts(t, "  float multiplier;\n");
   shader_text_puts(t, "  int texel_buffer_offset;\n");
   shader_text_puts(t, "};\n");

   if (g_backend_info.bSupportsGeometryShaders)
   {
      shader_text_puts(t, "VARYING_LOCATION(0) in VertexData {\n");
      shader_text_puts(t, "  float3 v_tex0;\n");
      shader_text_puts(t, "};\n");
   }
   else
   {
      shader_text_puts(t, "VARYING_LOCATION(0) in float3 v_tex0;\n");
   }
   shader_text_puts(t, "FRAGMENT_OUTPUT_LOCATION(0) out float4 ocol0;\n");
   shader_text_puts(t, "void main() {\n");
   shader_text_puts(t, "  float3 coords = v_tex0;\n");
   shader_text_puts(t, "  int src = int(round(texture(samp1, coords).r * multiplier));\n");
   if (api_type == API_TYPE_METAL)
      shader_text_puts(
            t, "  src = int((palette[uint(src) >> 1] >> ((uint(src) & 1u) << 4)) & 0xFFFFu);\n");
   else
      shader_text_puts(t, "  src = int(texelFetch(samp0, src + texel_buffer_offset).r);\n");

   shader_text_puts(t, "  src = ((src << 8) | (src >> 8)) & 0xFFFF;\n");
   shader_text_puts(t, "  ocol0 = DecodePixel(src);\n");
   shader_text_puts(t, "}\n");
}
