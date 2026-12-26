/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/Tev.h"

#include <math.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/BitUtils.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/SystemC.h"
#include "VideoBackends/Software/SWBoundingBox.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoBackends/Software/TextureSampler.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/XFMemory.h"

/* A color of the TEV's: its registers are signed, and wider than eight bits. By SW_ALPHA and so on
 * too. */
union tev_color
{
   s16 c[4];
   struct
   {
      s16 a;
      s16 b;
      s16 g;
      s16 r;
   } s;
};

/* A combiner's inputs for one component. a, b and c are cut to eight bits, d to eleven. */
struct tev_input
{
   s32 a;
   s32 b;
   s32 c;
   s32 d;
};

struct sw_tev g_sw_tev;

static struct
{
   union tev_color regs[4]; /* by TevOutput */
   union tev_color constants[4];
   union tev_color raw_texture; /* before the swap */
   union tev_color texture;
   union tev_color raster;
   union tev_color constant; /* the stage's */
   u8 alpha_bump;
   u8 indirect[4][4]; /* what the indirect stages sampled */
   struct sw_tev_coords coords;
} s_tev;

/* KonstSel's fixed values */
static const s16 s_fixed[9] = {0, 32, 64, 96, 128, 159, 191, 223, 255};

struct color_ref
{
   const s16 *r;
   const s16 *g;
   const s16 *b;
};

#define COLOR_OF(color)                                                                            \
   {                                                                                               \
      &(color).s.r, &(color).s.g, &(color).s.b                                                     \
   }
#define ALL_OF(value)                                                                              \
   {                                                                                               \
      &(value), &(value), &(value)                                                                 \
   }

/* By TevColorArg */
static const struct color_ref s_color_inputs[16] = {COLOR_OF(s_tev.regs[0]),
      ALL_OF(s_tev.regs[0].s.a), COLOR_OF(s_tev.regs[1]), ALL_OF(s_tev.regs[1].s.a),
      COLOR_OF(s_tev.regs[2]), ALL_OF(s_tev.regs[2].s.a), COLOR_OF(s_tev.regs[3]),
      ALL_OF(s_tev.regs[3].s.a), COLOR_OF(s_tev.texture), ALL_OF(s_tev.texture.s.a),
      COLOR_OF(s_tev.raster), ALL_OF(s_tev.raster.s.a), ALL_OF(s_fixed[8]), ALL_OF(s_fixed[4]),
      COLOR_OF(s_tev.constant), ALL_OF(s_fixed[0])};

/* By TevAlphaArg */
static const s16 *const s_alpha_inputs[8] = {&s_tev.regs[0].s.a, &s_tev.regs[1].s.a,
      &s_tev.regs[2].s.a, &s_tev.regs[3].s.a, &s_tev.texture.s.a, &s_tev.raster.s.a,
      &s_tev.constant.s.a, &s_fixed[0]};

/* By KonstSel. Those after the fixed values are not meant to be used, and are zero; the next four
 * are a color's alone. */
static const struct color_ref s_constant_colors[32] = {ALL_OF(s_fixed[8]), ALL_OF(s_fixed[7]),
      ALL_OF(s_fixed[6]), ALL_OF(s_fixed[5]), ALL_OF(s_fixed[4]), ALL_OF(s_fixed[3]),
      ALL_OF(s_fixed[2]), ALL_OF(s_fixed[1]), ALL_OF(s_fixed[0]), ALL_OF(s_fixed[0]),
      ALL_OF(s_fixed[0]), ALL_OF(s_fixed[0]), COLOR_OF(s_tev.constants[0]),
      COLOR_OF(s_tev.constants[1]), COLOR_OF(s_tev.constants[2]), COLOR_OF(s_tev.constants[3]),
      ALL_OF(s_tev.constants[0].s.r), ALL_OF(s_tev.constants[1].s.r),
      ALL_OF(s_tev.constants[2].s.r), ALL_OF(s_tev.constants[3].s.r),
      ALL_OF(s_tev.constants[0].s.g), ALL_OF(s_tev.constants[1].s.g),
      ALL_OF(s_tev.constants[2].s.g), ALL_OF(s_tev.constants[3].s.g),
      ALL_OF(s_tev.constants[0].s.b), ALL_OF(s_tev.constants[1].s.b),
      ALL_OF(s_tev.constants[2].s.b), ALL_OF(s_tev.constants[3].s.b),
      ALL_OF(s_tev.constants[0].s.a), ALL_OF(s_tev.constants[1].s.a),
      ALL_OF(s_tev.constants[2].s.a), ALL_OF(s_tev.constants[3].s.a)};

/* A field that has a value it cannot */
static void alert_invalid(const char *what, u32 value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Invalid %s %u", what, (unsigned)value);
}

static void set_color(union tev_color *color, const int4 values)
{
   color->s.r = (s16)values[0];
   color->s.g = (s16)values[1];
   color->s.b = (s16)values[2];
   color->s.a = (s16)values[3];
}

static INLINE void set_all(union tev_color *color, s16 value)
{
   color->s.a = value;
   color->s.b = value;
   color->s.g = value;
   color->s.r = value;
}

/* A color of bytes, red first, through a swap table */
static INLINE void set_swapped(union tev_color *color, const u8 *from, u32 table)
{
   ColorChannel swap[4];
   tev_swap_table(&bpmem.tevksel, table, swap);
   color->s.r = from[swap[0]];
   color->s.g = from[swap[1]];
   color->s.b = from[swap[2]];
   color->s.a = from[swap[3]];
}

static INLINE void set_raster_color(u32 channel, u32 swap)
{
   switch (channel)
   {
      case RAS_COLOR_CHAN_COLOR0:
      case RAS_COLOR_CHAN_COLOR1:
         set_swapped(&s_tev.raster, g_sw_tev.color[channel == RAS_COLOR_CHAN_COLOR1], swap);
         break;
      case RAS_COLOR_CHAN_ALPHA_BUMP:
         set_all(&s_tev.raster, s_tev.alpha_bump);
         break;
      case RAS_COLOR_CHAN_NORMALIZED_ALPHA_BUMP:
         set_all(&s_tev.raster, s_tev.alpha_bump | s_tev.alpha_bump >> 5);
         break;
      default:
         if (channel != RAS_COLOR_CHAN_ZERO)
            alert_invalid("ras color channel", channel);
         set_all(&s_tev.raster, 0);
         break;
   }
}

/* ---- the combiners */

static INLINE s16 clamp_output(s16 value, bool to_byte)
{
   return (s16)(to_byte ? sw_clamp_s32(value, 0, 255) : sw_clamp_s32(value, -1024, 1023));
}

/* TevBias and TevScale's */
static const s16 s_biases[4] = {0, 128, -128, 0};
static const u8 s_left_shifts[4] = {0, 1, 2, 0};

/* d + lerp(a, b, c), or less it, biased and scaled */
static INLINE s16 combine(
      const struct tev_input *in, s32 bias, u32 scale, bool subtract, bool rounds_first)
{
   const u32 shift = s_left_shifts[scale];
   const s32 c = in->c + (in->c >> 7);
   s32 value = (in->a * (256 - c) + in->b * c) * (1 << shift);
   s32 result;
   value += scale == TEV_SCALE_DIVIDE2 ? 0 : subtract ? 127 : 128;
   /* a color is rounded down before it is negated, and alpha after */
   if (rounds_first)
      value = subtract ? -(value >> 8) : value >> 8;
   else
      value = (subtract ? -value : value) >> 8;
   result = (in->d + bias) * (1 << shift) + value;
   return (s16)(scale == TEV_SCALE_DIVIDE2 ? result >> 1 : result);
}

/* Whether the comparison of a and b in a mode holds; own is of the component it is for */
static INLINE bool compare(
      const struct tev_input inputs[4], const struct tev_input *own, u32 mode, u32 comparison)
{
   s32 a = own->a;
   s32 b = own->b;
   switch (mode)
   {
      case TEV_COMPARE_MODE_R8:
         a = inputs[SW_RED].a;
         b = inputs[SW_RED].b;
         break;
      case TEV_COMPARE_MODE_GR16:
         a = inputs[SW_GREEN].a << 8 | inputs[SW_RED].a;
         b = inputs[SW_GREEN].b << 8 | inputs[SW_RED].b;
         break;
      case TEV_COMPARE_MODE_BGR24:
         a = inputs[SW_BLUE].a << 16 | inputs[SW_GREEN].a << 8 | inputs[SW_RED].a;
         b = inputs[SW_BLUE].b << 16 | inputs[SW_GREEN].b << 8 | inputs[SW_RED].b;
         break;
      default:
         /* TEV_COMPARE_MODE_RGB8, which is TEV_COMPARE_MODE_A8 */
         break;
   }
   return comparison == TEV_COMPARISON_GT ? a > b : a == b;
}

/* cc and ac are the words of the stage's color and alpha combiners. A comparison has its mode where
 * the scale would be, and its kind where the operation would. */
static INLINE void combine_color(u32 cc, const struct tev_input inputs[4])
{
   union tev_color *const dest = &s_tev.regs[common_bits(cc, ColorCombiner_dest_BITS)];
   const bool to_byte = common_bits(cc, ColorCombiner_clamp_BITS) != 0;
   int i;
   if (common_bits(cc, ColorCombiner_bias_BITS) != TEV_BIAS_COMPARE)
   {
      const s32 bias = s_biases[common_bits(cc, ColorCombiner_bias_BITS)];
      const u32 scale = common_bits(cc, ColorCombiner_scale_BITS);
      const bool subtract = common_bits(cc, ColorCombiner_op_BITS) == TEV_OP_SUB;
      for (i = SW_BLUE; i <= SW_RED; i++)
         dest->c[i] = clamp_output(combine(&inputs[i], bias, scale, subtract, true), to_byte);
   }
   else
   {
      const u32 mode = common_bits(cc, ColorCombiner_scale_BITS);
      const u32 comparison = common_bits(cc, ColorCombiner_op_BITS);
      for (i = SW_BLUE; i <= SW_RED; i++)
         dest->c[i] = clamp_output(
               (s16)(inputs[i].d
                     + (compare(inputs, &inputs[i], mode, comparison) ? inputs[i].c : 0)),
               to_byte);
   }
}

static INLINE void combine_alpha(u32 ac, const struct tev_input inputs[4])
{
   const struct tev_input *const in = &inputs[SW_ALPHA];
   const bool to_byte = common_bits(ac, AlphaCombiner_clamp_BITS) != 0;
   s16 value;
   if (common_bits(ac, AlphaCombiner_bias_BITS) != TEV_BIAS_COMPARE)
      value = combine(in, s_biases[common_bits(ac, AlphaCombiner_bias_BITS)],
            common_bits(ac, AlphaCombiner_scale_BITS),
            common_bits(ac, AlphaCombiner_op_BITS) == TEV_OP_SUB, false);
   else
      value = (s16)(in->d
            + (compare(inputs, in, common_bits(ac, AlphaCombiner_scale_BITS),
                     common_bits(ac, AlphaCombiner_op_BITS)) ?
                        in->c :
                        0));
   s_tev.regs[common_bits(ac, AlphaCombiner_dest_BITS)].s.a = clamp_output(value, to_byte);
}

/* ---- indirect texturing */

static INLINE s32 wrap_indirect(s32 coord, IndTexWrap mode)
{
   if (mode == IND_TEX_WRAP_OFF)
      return coord;
   if (mode >= IND_TEX_WRAP_0)
   {
      if (mode != IND_TEX_WRAP_0)
         alert_invalid("indirect wrap mode", mode);
      return 0;
   }
   /* 256 to 16 texels, by their order */
   return coord & ((256 << 7 >> (mode - IND_TEX_WRAP_256)) - 1);
}

/* A stage's texture coordinates, from the interpolated ones and what an indirect stage sampled */
static void indirect(u32 stage, s32 s, s32 t)
{
   /* by IndTexFormat: what the samples lose, and what is left of the alpha bump */
   static const u8 shifts[4] = {0, 3, 4, 5};
   static const u8 bump_shifts[4] = {0, 5, 4, 3};
   const u32 word = bpmem.tevind[stage].fullhex;
   const u32 format = common_bits(word, TevStageIndirect_fmt_BITS);
   const u32 matrix = common_bits(word, TevStageIndirect_matrix_index_BITS);
   const u32 matrix_id = common_bits(word, TevStageIndirect_matrix_id_BITS);
   const u32 bump = common_bits(word, TevStageIndirect_bs_BITS);
   const u8 *const sample = s_tev.indirect[common_bits(word, TevStageIndirect_bt_BITS)];
   const s32 bias = format == IND_TEX_FORMAT_8 ? -128 : 1;
   s32 offset[2] = {0, 0};

   /* The samples are alpha, blue and green, which are S, T and U */
   s_tev.alpha_bump = bump == IND_TEX_BUMP_ALPHA_OFF ? 0 : sample[4 - bump];
   if (format == IND_TEX_FORMAT_8)
      s_tev.alpha_bump &= 0xf8;
   else
      s_tev.alpha_bump = (u8)(s_tev.alpha_bump << bump_shifts[format]);

   /* What overflows is of no matter: the lower 24 bits are used */
   if (matrix != IND_MTX_INDEX_OFF)
   {
      const IND_MTX *const mtx = &bpmem.indmtx[matrix - 1];
      const int shift = 17 - (int)ind_mtx_scale(mtx);
      s32 in[3];
      int i;
      for (i = 0; i < 3; i++)
         in[i] = (sample[SW_SAMPLE_ALPHA - i] >> shifts[format])
               + ((word & COMMON_BIT(4 + i)) ? bias : 0);

      switch (matrix_id)
      {
         case IND_MTX_ID_INDIRECT:
            /* The elements are S0.10, and what comes out S17.7 */
            offset[0] = (mtx->col0.ma * in[0] + mtx->col1.mc * in[1] + mtx->col2.me * in[2]) >> 3;
            offset[1] = (mtx->col0.mb * in[0] + mtx->col1.md * in[1] + mtx->col2.mf * in[2]) >> 3;
            break;
         case IND_MTX_ID_S:
         case IND_MTX_ID_T:
            /* The coordinates are S17.7, and the elements are divided by 256.
             * TODO: by 256 * 64, for they are stored as S24? */
            offset[0] = (s32)((u32)s * (u32)in[matrix_id - IND_MTX_ID_S]) / 256;
            offset[1] = (s32)((u32)t * (u32)in[matrix_id - IND_MTX_ID_S]) / 256;
            break;
         default:
            alert_invalid("indirect matrix ID", matrix_id);
            return;
      }
      for (i = 0; i < 2; i++)
         offset[i] = shift >= 0 ? offset[i] >> shift : (s32)((u32)offset[i] << -shift);
   }

   offset[0] += wrap_indirect(s, common_bits(word, TevStageIndirect_sw_BITS));
   offset[1] += wrap_indirect(t, common_bits(word, TevStageIndirect_tw_BITS));
   if (word & COMMON_BIT(TevStageIndirect_fb_addprev_SHIFT))
   {
      offset[0] += s_tev.coords.s;
      offset[1] += s_tev.coords.t;
   }
   s_tev.coords.s = sw_tev_coord(offset[0]);
   s_tev.coords.t = sw_tev_coord(offset[1]);
}

/* The coordinates a stage names. Those of a texgen there is not are the first's, though the
 * console glitches at times; one game counts on it (bug 11462). */
static INLINE const struct sw_tev_coords *stage_coords(u32 texcoord)
{
   return &g_sw_tev.uv[texcoord < bpmem.genMode.numtexgens ? texcoord : 0];
}

static void sample_indirect_stages(void)
{
   const u32 num_stages = MIN(bpmem.genMode.numindstages, 4u);
   u32 stage;
   for (stage = 0; stage < num_stages; stage++)
   {
      const TEXSCALE scale = bpmem.texscale[stage >> 1];
      const struct sw_tev_coords *const uv = stage_coords(iref_texcoord(bpmem.tevindref, stage));
      const struct sw_tev_lod *const lod = &g_sw_tev.indirect_lods[stage];
      sw_sample_texture(uv->s >> ((stage & 1) ? scale.ss1 : scale.ss0),
            uv->t >> ((stage & 1) ? scale.ts1 : scale.ts0), lod->lod, lod->linear,
            iref_texmap(bpmem.tevindref, stage), s_tev.indirect[stage]);
   }
}

/* ---- the stages */

static INLINE void run_stage(u32 stage)
{
   /* an odd stage's, moved down to where the even one's are */
   const u32 order = bpmem.tevorders[stage >> 1].hex >> ((stage & 1) ? 12 : 0);
   const u32 constants = bpmem.tevksel.ksel[stage >> 1].hex >> ((stage & 1) ? 10 : 0);
   const u32 cc = bpmem.combiners[stage].colorC.hex;
   const u32 ac = bpmem.combiners[stage].alphaC.hex;
   const struct sw_tev_coords *const uv = stage_coords(
         common_bits(order, TwoTevStageOrders_texcoord_even_BITS));
   const struct color_ref *const constant =
         &s_constant_colors[common_bits(constants, TevKSel_kcsel_even_BITS)];
   const u32 constant_alpha = common_bits(constants, TevKSel_kasel_even_BITS);
   const struct color_ref *const a = &s_color_inputs[common_bits(cc, ColorCombiner_a_BITS)];
   const struct color_ref *const b = &s_color_inputs[common_bits(cc, ColorCombiner_b_BITS)];
   const struct color_ref *const c = &s_color_inputs[common_bits(cc, ColorCombiner_c_BITS)];
   const struct color_ref *const d = &s_color_inputs[common_bits(cc, ColorCombiner_d_BITS)];
   struct tev_input inputs[4];
   int i;

   indirect(stage, uv->s, uv->t);

   if (order & COMMON_BIT(TwoTevStageOrders_enable_tex_even_SHIFT))
   {
      u8 texel[4]; /* red first */
      /* With no texgens it seems to be black; more is to be tested on the console */
      if (bpmem.genMode.numtexgens > 0)
         sw_sample_texture(s_tev.coords.s, s_tev.coords.t, g_sw_tev.texture_lods[stage].lod,
               g_sw_tev.texture_lods[stage].linear,
               common_bits(order, TwoTevStageOrders_texmap_even_BITS), texel);
      else
         memset(texel, 0, sizeof(texel));
      s_tev.raw_texture.s.r = texel[COLOR_CHANNEL_RED];
      s_tev.raw_texture.s.g = texel[COLOR_CHANNEL_GREEN];
      s_tev.raw_texture.s.b = texel[COLOR_CHANNEL_BLUE];
      s_tev.raw_texture.s.a = texel[COLOR_CHANNEL_ALPHA];
      set_swapped(&s_tev.texture, texel, common_bits(ac, AlphaCombiner_tswap_BITS));
   }

   s_tev.constant.s.r = *constant->r;
   s_tev.constant.s.g = *constant->g;
   s_tev.constant.s.b = *constant->b;
   /* a whole color has no alpha to give */
   s_tev.constant.s.a = constant_alpha >= 12 && constant_alpha < 16 ?
         0 :
         *s_constant_colors[constant_alpha].r;
   set_raster_color(common_bits(order, TwoTevStageOrders_colorchan_even_BITS),
         common_bits(ac, AlphaCombiner_rswap_BITS));

   inputs[SW_BLUE].a = *a->b;
   inputs[SW_BLUE].b = *b->b;
   inputs[SW_BLUE].c = *c->b;
   inputs[SW_BLUE].d = *d->b;
   inputs[SW_GREEN].a = *a->g;
   inputs[SW_GREEN].b = *b->g;
   inputs[SW_GREEN].c = *c->g;
   inputs[SW_GREEN].d = *d->g;
   inputs[SW_RED].a = *a->r;
   inputs[SW_RED].b = *b->r;
   inputs[SW_RED].c = *c->r;
   inputs[SW_RED].d = *d->r;
   inputs[SW_ALPHA].a = *s_alpha_inputs[common_bits(ac, AlphaCombiner_a_BITS)];
   inputs[SW_ALPHA].b = *s_alpha_inputs[common_bits(ac, AlphaCombiner_b_BITS)];
   inputs[SW_ALPHA].c = *s_alpha_inputs[common_bits(ac, AlphaCombiner_c_BITS)];
   inputs[SW_ALPHA].d = *s_alpha_inputs[common_bits(ac, AlphaCombiner_d_BITS)];
   for (i = 0; i < 4; i++)
   {
      inputs[i].a &= 0xff;
      inputs[i].b &= 0xff;
      inputs[i].c &= 0xff;
      inputs[i].d = (s32)((u32)inputs[i].d << 21) >> 21;
   }
   combine_color(cc, inputs);
   combine_alpha(ac, inputs);
}

/* ---- what is done with the last one's output */

static INLINE bool compare_alpha(u32 alpha, u32 ref, CompareMode mode)
{
   switch (mode)
   {
      case COMPARE_MODE_NEVER:
         return false;
      case COMPARE_MODE_LESS:
         return alpha < ref;
      case COMPARE_MODE_EQUAL:
         return alpha == ref;
      case COMPARE_MODE_LEQUAL:
         return alpha <= ref;
      case COMPARE_MODE_GREATER:
         return alpha > ref;
      case COMPARE_MODE_NEQUAL:
         return alpha != ref;
      case COMPARE_MODE_GEQUAL:
         return alpha >= ref;
      default:
         /* COMPARE_MODE_ALWAYS */
         return true;
   }
}

static bool passes_alpha_test(u32 alpha)
{
   const AlphaTest test = bpmem.alpha_test;
   const bool first = compare_alpha(alpha, test.ref0, test.comp0);
   const bool second = compare_alpha(alpha, test.ref1, test.comp1);
   switch (test.logic)
   {
      case ALPHA_TEST_OP_AND:
         return first && second;
      case ALPHA_TEST_OP_OR:
         return first || second;
      case ALPHA_TEST_OP_XOR:
         return first != second;
      default:
         /* ALPHA_TEST_OP_XNOR */
         return first == second;
   }
}

/* A texture's color as the depth, or added to it */
static void apply_z_texture(void)
{
   const union tev_color *const texel = &s_tev.raw_texture;
   u32 z = bpmem.ztex1.bias;
   switch (bpmem.ztex2.type)
   {
      case ZTEX_FORMAT_U8:
         z += (u32)texel->s.a;
         break;
      case ZTEX_FORMAT_U16:
         z += (u32)(texel->s.a << 8 | texel->s.r);
         break;
      case ZTEX_FORMAT_U24:
         z += (u32)(texel->s.r << 16 | texel->s.g << 8 | texel->s.b);
         break;
      default:
         alert_invalid("ztex format", bpmem.ztex2.type);
         break;
   }
   if (bpmem.ztex2.op == ZTEX_OP_ADD)
      z += (u32)g_sw_tev.position[2];
   g_sw_tev.position[2] = (s32)(z & 0x00ffffff);
}

/* What the eye's depth is multiplied by for how far a pixel is from the middle of the viewport: one
 * over a cosine, sqrt(a^2 + b^2) / b, which GXInitFogAdjTable hides.
 * TODO: this is not tested, and is to be checked against the hardware: whether the offset goes by
 * the viewport's width or by something else, and how k is scaled. */
static float fog_range_factor(void)
{
   /* from the middle, 0 to 1 at the edge */
   const float offset = (g_sw_tev.position[0] - ((s32)bpmem.fogRange.Base.Center - 342))
         / (float)xfmem.viewport.wd;
   /* The last of the ten values is for the middle, and the first for the edge. A viewport without
    * a width has no offset (0/0), which takes the first too. */
   float index = 9.f - fabsf(offset) * 9.f;
   int lower, upper;
   float k_lower, k_upper, weight, k;

   index = index > 0.f ? sw_min_f(index, 9.f) : 0.f;
   lower = MIN((int)index, 8);
   upper = lower + 1;
   /* The fog is too strong without the 4 in the game this was looked at in */
   k_lower = fog_range_k(bpmem.fogRange.K[lower / 2], lower % 2) * 4.f;
   k_upper = fog_range_k(bpmem.fogRange.K[upper / 2], upper % 2) * 4.f;
   weight = upper - index;
   k = k_lower * weight + k_upper * (1.f - weight);
   return (float)(sqrt(offset * offset + k * k) / k);
}

static void apply_fog(u8 output[4])
{
   const FogType type = bpmem.fog.c_proj_fsel.fsel;
   const s32 z = g_sw_tev.position[2];
   float eye_z;
   float fog;
   u32 amount;

   /* the depth is scaled down to 0.24 bits in both */
   if (bpmem.fog.c_proj_fsel.proj == FOG_PROJECTION_PERSPECTIVE)
   {
      const s32 denominator = (s32)(bpmem.fog.b_magnitude - (z >> bpmem.fog.b_shift));
      eye_z = (fog_params_a(&bpmem.fog) * 16777215.0f) / (float)denominator;
   }
   else
      eye_z = fog_params_a(&bpmem.fog) * ((float)z / 16777215.0f);
   if (bpmem.fogRange.Base.Enabled)
      eye_z *= fog_range_factor();
   eye_z -= fog_params_c(&bpmem.fog);

   /* none where there is no depth to go by (0/0) */
   fog = eye_z > 0.f ? sw_min_f(eye_z, 1.f) : 0.f;
   switch (type)
   {
      case FOG_TYPE_EXP:
         fog = (float)(1.0f - pow(2.0f, -8.0f * fog));
         break;
      case FOG_TYPE_EXP_SQ:
         fog = (float)(1.0f - pow(2.0f, -8.0f * fog * fog));
         break;
      case FOG_TYPE_BACKWARDS_EXP:
         fog = 1.0f - fog;
         fog = (float)pow(2.0f, -8.0f * fog);
         break;
      case FOG_TYPE_BACKWARDS_EXP_SQ:
         fog = 1.0f - fog;
         fog = (float)pow(2.0f, -8.0f * fog * fog);
         break;
      default:
         break;
   }
   amount = (u32)(fog * 256);
   output[SW_RED] = (u8)((output[SW_RED] * (256 - amount) + amount * bpmem.fog.color.r) >> 8);
   output[SW_GREEN] = (u8)((output[SW_GREEN] * (256 - amount) + amount * bpmem.fog.color.g) >> 8);
   output[SW_BLUE] = (u8)((output[SW_BLUE] * (256 - amount) + amount * bpmem.fog.color.b) >> 8);
}

void sw_tev_draw(void)
{
   const u32 last_stage = bpmem.genMode.numtevstages;
   const PixelShaderConstants *const constants =
         &core_system_pixel_shader_manager(core_system_instance())->constants;
   const u16 x = (u16)g_sw_tev.position[0];
   const u16 y = (u16)g_sw_tev.position[1];
   const union tev_color *color;
   u8 output[4];
   u32 i;

   for (i = 0; i < 4; i++)
      set_color(&s_tev.regs[i], constants->colors[i]);
   sample_indirect_stages();
   for (i = 0; i <= last_stage; i++)
      run_stage(i);

   /* TODO: verify that it is the last stage's that is shown, whatever register that is */
   color = &s_tev.regs[bpmem.combiners[last_stage].colorC.dest];
   output[SW_ALPHA] = (u8)s_tev.regs[bpmem.combiners[last_stage].alphaC.dest].s.a;
   output[SW_BLUE] = (u8)color->s.b;
   output[SW_GREEN] = (u8)color->s.g;
   output[SW_RED] = (u8)color->s.r;
   if (!passes_alpha_test(output[SW_ALPHA]))
      return;

   if (bpmem.ztex2.op != ZTEX_OP_DISABLED)
      apply_z_texture();
   if (bpmem.fog.c_proj_fsel.fsel != FOG_TYPE_OFF)
      apply_fog(output);

   if (bp_emulated_z(&bpmem) == EMULATED_Z_LATE)
   {
      /* TODO: are these counted with the test off? */
      sw_count_quad_pixel(GFX_QUERY_ZCOMP_INPUT);
      if (!sw_efb_test_depth(x, y, (u32)g_sw_tev.position[2]))
         return;
      sw_count_quad_pixel(GFX_QUERY_ZCOMP_OUTPUT);
   }

   /* The console draws two by two pixels, which the bounding box is of */
   sw_bounding_box_update(x & ~1, x | 1, y & ~1, y | 1);

   sw_count_quad_pixel(GFX_QUERY_BLEND_INPUT);
   sw_efb_blend(x, y, output);
}

void sw_tev_set_constants(void)
{
   const PixelShaderConstants *const constants =
         &core_system_pixel_shader_manager(core_system_instance())->constants;
   int i;
   for (i = 0; i < 4; i++)
      set_color(&s_tev.constants[i], constants->kcolors[i]);
}
