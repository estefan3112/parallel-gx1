/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/PixelShaderGen.h"

#include <stdarg.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/LightingShaderGen.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h" /* for texture projection mode */

/* The coordinate and map indirect stage index takes, back from it */
static void pixel_uid_tevindref(
      const struct pixel_shader_uid_data *uid_data, u32 index, u32 *texcoord, u32 *texmap)
{
   switch (index)
   {
      case 0:
         *texcoord = uid_data->tevindref_bc0;
         *texmap = uid_data->tevindref_bi0;
         break;
      case 1:
         *texcoord = uid_data->tevindref_bc1;
         *texmap = uid_data->tevindref_bi1;
         break;
      case 2:
         *texcoord = uid_data->tevindref_bc2;
         *texmap = uid_data->tevindref_bi2;
         break;
      case 3:
         *texcoord = uid_data->tevindref_bc3;
         *texmap = uid_data->tevindref_bi3;
         break;
      default:
         *texcoord = 0;
         *texmap = 0;
         break;
   }
}

/* An indirect stage's texture coordinate and map, where the shader takes them from */
static void pixel_uid_set_tevindref(
      struct pixel_shader_uid_data *uid_data, u32 index, u32 texcoord, u32 texmap)
{
   if (index == 0)
   {
      uid_data->tevindref_bc0 = texcoord;
      uid_data->tevindref_bi0 = texmap;
   }
   else if (index == 1)
   {
      uid_data->tevindref_bc1 = texcoord;
      uid_data->tevindref_bi1 = texmap;
   }
   else if (index == 2)
   {
      uid_data->tevindref_bc2 = texcoord;
      uid_data->tevindref_bi2 = texmap;
   }
   else if (index == 3)
   {
      uid_data->tevindref_bc3 = texcoord;
      uid_data->tevindref_bi3 = texmap;
   }
}

void pixel_shader_uid_get(struct pixel_shader_uid_data *uid_data, bool bounding_box)
{
   const u32 numTexGens = bpmem.genMode.numtexgens;
   const u32 numIndStages = bpmem.genMode.numindstages;
   const u32 numStages = bpmem.genMode.numtevstages + 1;
   const bool rgba6 = bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24;
   const bool zfreeze = bpmem.genMode.zfreeze;
   const bool depth_test = bpmem.zmode.test_enable;
   const AlphaTestResult pretest = alpha_test_result(bpmem.alpha_test);
   EmulatedZ ztest = bp_emulated_z(&bpmem);
   u32 nIndirectStagesUsed = 0;
   u32 projection = 0;
   u32 i, n;

   uid_data->useDstAlpha = bpmem.dstalpha.enable && bpmem.blendmode.alpha_update && rgba6;
   uid_data->genMode_numindstages = numIndStages;
   uid_data->genMode_numtevstages = numStages - 1;
   uid_data->genMode_numtexgens = numTexGens;
   uid_data->bounding_box = g_ActiveConfig.bBBoxEnable && bounding_box;
   uid_data->rgba6_format = rgba6 && !g_ActiveConfig.bForceTrueColor;
   uid_data->dither = bpmem.blendmode.dither && rgba6 && !g_ActiveConfig.bForceTrueColor;
   uid_data->uint_output = blend_mode_uses_logic_op(bpmem.blendmode);

   /* We can't allow early_ztest for zfreeze because depth is overridden per-pixel.
    * This means it's impossible for zcomploc to be emulated on a zfrozen polygon. */
   if (ztest == EMULATED_Z_EARLY && !zfreeze
         && (g_ActiveConfig.bFastDepthCalc || pretest == ALPHA_TEST_UNDETERMINED))
      ztest = EMULATED_Z_FORCED_EARLY;

   uid_data->Pretest = pretest;
   uid_data->ztest = ztest;
   uid_data->per_pixel_depth = (bpmem.ztex2.op != ZTEX_OP_DISABLED && ztest == EMULATED_Z_LATE)
         || (depth_test
               && (zfreeze
                     || (!g_ActiveConfig.bFastDepthCalc && ztest != EMULATED_Z_FORCED_EARLY)));

   if (g_ActiveConfig.bEnablePixelLighting)
   {
      uid_data->numColorChans = xfmem.numChan.numColorChans;
      lighting_uid_get(&uid_data->lighting);
   }

   /* optional perspective divides */
   for (i = 0; i < numTexGens; ++i)
      projection |= (u32)xfmem.texMtxInfo[i].projection << i;
   uid_data->texMtxInfo_n_projection = projection;

   /* indirect texture map lookup */
   for (i = 0; i < numStages; ++i)
   {
      if (tev_indirect_is_active(bpmem.tevind[i]))
         nIndirectStagesUsed |= 1u << bpmem.tevind[i].bt;
   }

   uid_data->nIndirectStagesUsed = nIndirectStagesUsed;
   for (i = 0; i < numIndStages; ++i)
   {
      if (nIndirectStagesUsed & (1u << i))
         pixel_uid_set_tevindref(
               uid_data, i, iref_texcoord(bpmem.tevindref, i), iref_texmap(bpmem.tevindref, i));
   }

   for (n = 0; n < numStages; n++)
   {
      const ColorCombiner cc = bpmem.combiners[n].colorC;
      const AlphaCombiner ac = bpmem.combiners[n].alphaC;
      const TwoTevStageOrders order = bpmem.tevorders[n / 2];
      /* what the stage reads, a bit for each value an argument has */
      const u32 color_args = (1u << cc.a) | (1u << cc.b) | (1u << cc.c) | (1u << cc.d);
      const u32 alpha_args = (1u << ac.a) | (1u << ac.b) | (1u << ac.c) | (1u << ac.d);
      /* put together here and stored whole: its bit-fields would each be read back from memory */
      struct pixel_shader_stage stage;
      ColorChannel swap[4];

      memset(&stage, 0, sizeof(stage));
      stage.tevorders_texcoord = tev_order_texcoord(order, n & 1);
      stage.tevind = bpmem.tevind[n].hex;
      stage.cc = cc.hex & 0xFFFFFF;
      stage.ac = ac.hex & 0xFFFFF0; /* Storing rswap and tswap later */

      if ((color_args & ((1u << TEV_COLOR_ARG_RAS_ALPHA) | (1u << TEV_COLOR_ARG_RAS_COLOR)))
            || (alpha_args & (1u << TEV_ALPHA_ARG_RAS_ALPHA)))
      {
         tev_swap_table(&bpmem.tevksel, ac.rswap, swap);
         stage.ras_swap_r = swap[0];
         stage.ras_swap_g = swap[1];
         stage.ras_swap_b = swap[2];
         stage.ras_swap_a = swap[3];
         stage.tevorders_colorchan = tev_order_colorchan(order, n & 1);
      }

      if (tev_order_enable(order, n & 1))
      {
         tev_swap_table(&bpmem.tevksel, ac.tswap, swap);
         stage.tevorders_enable = 1;
         stage.tex_swap_r = swap[0];
         stage.tex_swap_g = swap[1];
         stage.tex_swap_b = swap[2];
         stage.tex_swap_a = swap[3];
         stage.tevorders_texmap = tev_order_texmap(order, n & 1);
      }

      if ((color_args & (1u << TEV_COLOR_ARG_KONST)) || (alpha_args & (1u << TEV_ALPHA_ARG_KONST)))
      {
         stage.tevksel_kc = tev_konst_color(&bpmem.tevksel, n);
         stage.tevksel_ka = tev_konst_alpha(&bpmem.tevksel, n);
      }
      uid_data->stagehash[n] = stage;
   }

   uid_data->num_values = g_ActiveConfig.bEnablePixelLighting ?
         (u32)sizeof(*uid_data) :
         (u32)((const u8 *)&uid_data->stagehash[numStages] - (const u8 *)uid_data);

   /* NOTE: Fragment may not be discarded if alpha test always fails and early depth test is enabled
    * (in this case we need to write a depth value if depth test passes regardless of the alpha
    * testing result) */
   if (pretest == ALPHA_TEST_UNDETERMINED
         || (pretest == ALPHA_TEST_FAIL && ztest == EMULATED_Z_LATE))
   {
      uid_data->alpha_test_comp0 = bpmem.alpha_test.comp0;
      uid_data->alpha_test_comp1 = bpmem.alpha_test.comp1;
      uid_data->alpha_test_logic = bpmem.alpha_test.logic;
   }

   uid_data->zfreeze = zfreeze;
   uid_data->ztex_op = bpmem.ztex2.op;

   uid_data->fog_fsel = bpmem.fog.c_proj_fsel.fsel;
   uid_data->fog_proj = bpmem.fog.c_proj_fsel.proj;
   uid_data->fog_RangeBaseEnabled = bpmem.fogRange.Base.Enabled;
}

void pixel_shader_uid_clear_unused(struct pixel_shader_uid_data *uid_data, api_type_t api_type,
      const ShaderHostConfig *host_config)
{
   /* OpenGL and Vulkan convert implicitly normalized color outputs to their uint representation.
    * Therefore, it is not necessary to use a uint output on these backends. We also disable the
    * uint output when logic op is not supported (i.e. driver/device does not support D3D11.1). */
   if (api_type != API_TYPE_D3D || !host_config->backend_logic_op)
      uid_data->uint_output = 0;

   /* If bounding box is enabled when a UID cache is created, then later disabled, we shouldn't
    * emit the bounding box portion of the shader. */
   uid_data->bounding_box &= host_config->bounding_box && host_config->backend_bbox;
}

/* ---- built by calls ---- */

/* e as a statement: if (cond) stmt; */
static uint32_t pc_if(
      const struct shader_build *sb, uint32_t cond, uint32_t then_s, uint32_t else_s)
{
   return rslc_b_if(sb->b, cond, then_s, else_s);
}

static uint32_t pc_set_stmt(const struct shader_build *sb, uint32_t l, uint32_t r)
{
   return rslc_b_expr(sb->b, rslc_b_assign(sb->b, RSLC_B_SET, l, r));
}

static void pc_return(const struct shader_build *sb, uint32_t e)
{
   rslc_b_stmt(sb->b, rslc_b_return(sb->b, e));
}

static uint32_t pc_call(const struct shader_build *sb, const struct rslc_func *f, unsigned n, ...)
{
   uint32_t a[8];
   unsigned k;
   va_list ap;
   va_start(ap, n);
   for (k = 0; k < n && k < 8; k++)
      a[k] = va_arg(ap, uint32_t);
   va_end(ap);
   return rslc_b_call(sb->b, f, a, n);
}

/* int idot(intN x, intN y) */
static struct rslc_func *pc_idot(const struct shader_build *sb, unsigned n)
{
   static const char *const names[2] = {"x", "y"};
   static const unsigned dirs[2] = {RSLC_B_IN, RSLC_B_IN};
   const struct rslc_type *types[2];
   struct rslc_func *f;
   struct rslc_var *tmp;
   uint32_t e;
   types[0] = types[1] = sb->i[n];
   f = rslc_b_func(sb->b, "idot", sb->i[1], 2, types, dirs, names);
   rslc_b_func_begin(sb->b, f);
   tmp = rslc_b_local(sb->b, "tmp", sb->i[n],
         sb_bin(sb, RSLC_B_MUL, sb_ref(sb, rslc_b_param(f, 0)), sb_ref(sb, rslc_b_param(f, 1))),
         false);
   e = sb_bin(sb, RSLC_B_ADD,
         sb_bin(sb, RSLC_B_ADD, sb_swz(sb, sb_ref(sb, tmp), "x"), sb_swz(sb, sb_ref(sb, tmp), "y")),
         sb_swz(sb, sb_ref(sb, tmp), "z"));
   if (n == 4)
      e = sb_bin(sb, RSLC_B_ADD, e, sb_swz(sb, sb_ref(sb, tmp), "w"));
   pc_return(sb, e);
   rslc_b_func_end(sb->b);
   return f;
}

/* intN iround(floatN x) { return intN(round(x)); } */
static struct rslc_func *pc_iround(const struct shader_build *sb, unsigned n)
{
   static const char *const names[1] = {"x"};
   static const unsigned dirs[1] = {RSLC_B_IN};
   const struct rslc_type *types[1];
   struct rslc_func *f;
   types[0] = sb->f[n];
   f = rslc_b_func(sb->b, "iround", sb->i[n], 1, types, dirs, names);
   rslc_b_func_begin(sb->b, f);
   pc_return(sb, sb_con(sb, sb->i[n], 1, sb_call(sb, "round", 1, sb_ref(sb, rslc_b_param(f, 0)))));
   rslc_b_func_end(sb->b);
   return f;
}

static u32 pc_uniforms(
      const struct shader_build *sb, const struct rslc_type **types, const char **names)
{
   static const char *const ps_names[PSU_COUNT] = {I_COLORS, I_KCOLORS, I_ALPHA, I_TEXDIMS, I_ZBIAS,
         I_INDTEXSCALE, I_INDTEXMTX, I_FOGCOLOR, I_FOGI, I_FOGF, I_FOGRANGE, I_ZSLOPE, I_EFBSCALE,
         "bpmem_genmode", "bpmem_alphaTest", "bpmem_fogParam3", "bpmem_fogRangeBase",
         "bpmem_dstalpha", "bpmem_ztex_op", "bpmem_late_ztest", "bpmem_rgba6_format",
         "bpmem_dither", "bpmem_bounding_box", "bpmem_pack1", "bpmem_pack2", "konstLookup",
         "blend_enable", "blend_src_factor", "blend_src_factor_alpha", "blend_dst_factor",
         "blend_dst_factor_alpha", "blend_subtract", "blend_subtract_alpha", "logic_op_enable",
         "logic_op_mode", "time_ms", "xfmem_numTexGen"};
   u32 k;
   for (k = 0; k < PSU_COUNT; k++)
      names[k] = ps_names[k];
   types[PSU_COLORS] = rslc_b_array(sb->b, sb->i[4], 4);
   types[PSU_KCOLORS] = rslc_b_array(sb->b, sb->i[4], 4);
   types[PSU_ALPHA] = sb->i[4];
   types[PSU_TEXDIMS] = rslc_b_array(sb->b, sb->i[4], 8);
   types[PSU_ZBIAS] = rslc_b_array(sb->b, sb->i[4], 2);
   types[PSU_INDTEXSCALE] = rslc_b_array(sb->b, sb->i[4], 2);
   types[PSU_INDTEXMTX] = rslc_b_array(sb->b, sb->i[4], 6);
   types[PSU_FOGCOLOR] = sb->i[4];
   types[PSU_FOGI] = sb->i[4];
   types[PSU_FOGF] = sb->f[4];
   types[PSU_FOGRANGE] = rslc_b_array(sb->b, sb->f[4], 3);
   types[PSU_ZSLOPE] = sb->f[4];
   types[PSU_EFBSCALE] = sb->f[2];
   for (k = PSU_GENMODE; k <= PSU_ZTEX_OP; k++)
      types[k] = sb->u[1];
   for (k = PSU_LATE_ZTEST; k <= PSU_BOUNDING_BOX; k++)
      types[k] = sb->bl;
   types[PSU_PACK1] = rslc_b_array(sb->b, sb->u[4], 16);
   types[PSU_PACK2] = rslc_b_array(sb->b, sb->u[4], 8);
   types[PSU_KONSTLOOKUP] = rslc_b_array(sb->b, sb->i[4], 32);
   types[PSU_BLEND_ENABLE] = sb->bl;
   for (k = PSU_BLEND_SRC_FACTOR; k <= PSU_BLEND_DST_FACTOR_ALPHA; k++)
      types[k] = sb->u[1];
   types[PSU_BLEND_SUBTRACT] = sb->bl;
   types[PSU_BLEND_SUBTRACT_ALPHA] = sb->bl;
   types[PSU_LOGIC_OP_ENABLE] = sb->bl;
   types[PSU_LOGIC_OP_MODE] = sb->u[1];
   types[PSU_TIME_MS] = sb->u[1];
   types[PSU_NUMTEXGEN] = sb->u[1];
   return PSU_COUNT;
}

/* if (bbox_data[k] cmp v) atomicOp(bbox_data[k], v); */
static void pc_bbox_update(const struct shader_build *sb, struct rslc_var *bbox_data, int k,
      enum rslc_b_binop cmp, const char *atomic, struct rslc_var *pos, const char *c)
{
#define BB() sb_idx(sb, sb_ref(sb, bbox_data), sb_i(sb, k))
   rslc_b_stmt(sb->b,
         pc_if(sb, sb_bin(sb, cmp, BB(), sb_swz(sb, sb_ref(sb, pos), c)),
               rslc_b_expr(sb->b, sb_call(sb, atomic, 2, BB(), sb_swz(sb, sb_ref(sb, pos), c))),
               0));
#undef BB
}

static void pc_bounding_box(const struct shader_build *sb, struct ps_common *c)
{
   static const char *const buf_names[2] = {"min_pos", "max_pos"};
   static const char *const box_names[1] = {"rawpos"};
   static const unsigned dirs[2] = {RSLC_B_IN, RSLC_B_IN};
   const struct rslc_type *types[2];
   const char *names[1];
   struct rslc_b_quals q;
   struct rslc_var *bbox_data, *rawpos, *scale, *pos, *pos_tl, *pos_br;
   struct rslc_func *update;
   uint32_t then_s, e;

   types[0] = rslc_b_array(sb->b, sb->i[1], 4);
   names[0] = "bbox_data";
   rslc_b_quals_init(&q);
   sb_ssbo(sb, &q, 0);
   q.access = RSLC_B_COHERENT;
   rslc_b_block_q(sb->b, &q, "BBox", NULL, types, names, 1, &bbox_data);

   types[0] = types[1] = sb->i[2];
   update = rslc_b_func(sb->b, "UpdateBoundingBoxBuffer", sb->v, 2, types, dirs, buf_names);
   rslc_b_func_begin(sb->b, update);
   pc_bbox_update(sb, bbox_data, 0, RSLC_B_GT, "atomicMin", rslc_b_param(update, 0), "x");
   pc_bbox_update(sb, bbox_data, 1, RSLC_B_LT, "atomicMax", rslc_b_param(update, 1), "x");
   pc_bbox_update(sb, bbox_data, 2, RSLC_B_GT, "atomicMin", rslc_b_param(update, 0), "y");
   pc_bbox_update(sb, bbox_data, 3, RSLC_B_LT, "atomicMax", rslc_b_param(update, 1), "y");
   rslc_b_func_end(sb->b);

   types[0] = sb->f[2];
   c->update_bounding_box = rslc_b_func(
         sb->b, "UpdateBoundingBox", sb->v, 1, types, dirs, box_names);
   rslc_b_func_begin(sb->b, c->update_bounding_box);
   rawpos = rslc_b_param(c->update_bounding_box, 0);
   /* We only want to include coordinates for pixels aligned with the native resolution pixel
    * centers. This makes bounding box sizes more accurate (though not perfect) at higher
    * resolutions, avoiding EFB copy buffer overflow in affected games.
    *
    * For a more detailed explanation, see https://dolp.in/pr9801 */
   scale = rslc_b_local(sb->b, "int_efb_scale", sb->i[2],
         pc_call(sb, c->iround[2], 1,
               sb_bin(sb, RSLC_B_DIV, sb_f(sb, 1.0),
                     sb_swz(sb, sb_ref(sb, c->ps[PSU_EFBSCALE]), "xy"))),
         false);
#define PC_OFF_CENTER(axis)                                                                        \
   sb_bin(sb, RSLC_B_NE,                                                                           \
         sb_bin(sb, RSLC_B_MOD, sb_con(sb, sb->i[1], 1, sb_swz(sb, sb_ref(sb, rawpos), axis)),     \
               sb_swz(sb, sb_ref(sb, scale), axis)),                                               \
         sb_bin(sb, RSLC_B_SHR, sb_swz(sb, sb_ref(sb, scale), axis), sb_i(sb, 1)))
   rslc_b_begin_block(sb->b);
   rslc_b_stmt(sb->b, rslc_b_return(sb->b, 0));
   then_s = rslc_b_end_block(sb->b);
   rslc_b_stmt(sb->b,
         pc_if(sb, sb_bin(sb, RSLC_B_OR, PC_OFF_CENTER("x"), PC_OFF_CENTER("y")), then_s, 0));
#undef PC_OFF_CENTER

   /* The rightmost shaded pixel is not included in the right bounding box register,
    * such that width = right - left + 1. This has been verified on hardware. */
   pos = rslc_b_local(sb->b, "pos", sb->i[2],
         sb_con(sb, sb->i[2], 1,
               sb_bin(sb, RSLC_B_MUL, sb_ref(sb, rawpos),
                     sb_swz(sb, sb_ref(sb, c->ps[PSU_EFBSCALE]), "xy"))),
         false);
   /* We need to invert the Y coordinate due to OpenGL's lower-left origin */
   if (sb->api == SHADER_BUILD_OPENGL)
      sb_set(sb, sb_swz(sb, sb_ref(sb, pos), "y"),
            sb_bin(sb, RSLC_B_SUB,
                  sb_bin(sb, RSLC_B_SUB, sb_i(sb, GFX_NATIVE_EFB_HEIGHT),
                        sb_swz(sb, sb_ref(sb, pos), "y")),
                  sb_i(sb, 1)));

   /* The GC/Wii GPU rasterizes in 2x2 pixel groups, so bounding box values will be rounded to the
    * extents of these groups, rather than the exact pixel. */
   pos_tl = rslc_b_local(sb->b, "pos_tl", sb->i[2],
         sb_bin(sb, RSLC_B_BAND, sb_ref(sb, pos), sb_un(sb, RSLC_B_BITNOT, sb_i(sb, 1))),
         false); /* round down to even */
   pos_br = rslc_b_local(sb->b, "pos_br", sb->i[2],
         sb_bin(sb, RSLC_B_BOR, sb_ref(sb, pos), sb_i(sb, 1)), false); /* round up to odd */

   if ((sb->flags & SHADER_BUILD_SUBGROUP) && !(sb->flags & SHADER_BUILD_SUBGROUP_BROKEN_DISCARD))
   {
      e = sb_bi(sb, "gl_HelperInvocation");
      if (sb->flags & SHADER_BUILD_INVERTED_HELPER)
         e = sb_un(sb, RSLC_B_NOT, e);
      rslc_b_begin_block(sb->b);
      sb_set(sb, sb_ref(sb, pos_tl), sb_call(sb, "subgroupMin", 1, sb_ref(sb, pos_tl)));
      sb_set(sb, sb_ref(sb, pos_br), sb_call(sb, "subgroupMax", 1, sb_ref(sb, pos_br)));
      rslc_b_stmt(sb->b,
            pc_if(sb, sb_call(sb, "subgroupElect", 0),
                  rslc_b_expr(
                        sb->b, pc_call(sb, update, 2, sb_ref(sb, pos_tl), sb_ref(sb, pos_br))),
                  0));
      then_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, pc_if(sb, sb_un(sb, RSLC_B_NOT, e), then_s, 0));
   }
   else
   {
      sb_do(sb, pc_call(sb, update, 2, sb_ref(sb, pos_tl), sb_ref(sb, pos_br)));
   }
   rslc_b_func_end(sb->b);
}

/* int(BFE) or BFE != 0u locals of a manual sample */
struct pc_sample
{
   const struct shader_build *sb;
   struct ps_common *c;
   struct rslc_var *texmap, *tex, *uv, *layer;
   struct rslc_var *wrap_s, *wrap_t, *size_s, *size_t_;
};

/* WrapCoord(e, wrap, size >> shift) */
static uint32_t pc_wrap(const struct pc_sample *s, uint32_t e, struct rslc_var *wrap,
      struct rslc_var *size, uint32_t shift)
{
   const struct shader_build *sb = s->sb;
   return pc_call(sb, s->c->wrap_coord, 3, e, sb_ref(sb, wrap),
         sb_bin(sb, RSLC_B_SHR, sb_ref(sb, size), shift));
}

/* base_lod or (base_lod + 1) */
static uint32_t pc_lod(const struct shader_build *sb, struct rslc_var *base_lod, bool next)
{
   return next ? sb_bin(sb, RSLC_B_ADD, sb_ref(sb, base_lod), sb_i(sb, 1)) : sb_ref(sb, base_lod);
}

/* uint2(WrapCoord(((uv.x >> lod) + d) >> 7, ...), WrapCoord(((uv.y >> lod) + d) >> 7, ...)) */
static uint32_t pc_linear_uv(const struct pc_sample *s, struct rslc_var *base_lod, bool next, int d)
{
   const struct shader_build *sb = s->sb;
   uint32_t e[2];
   int k;
   for (k = 0; k < 2; k++)
   {
      uint32_t c = sb_bin(sb, RSLC_B_SHR, sb_swz(sb, sb_ref(sb, s->uv), k ? "y" : "x"),
            pc_lod(sb, base_lod, next));
      c = d < 0 ? sb_bin(sb, RSLC_B_SUB, c, sb_i(sb, -d)) : sb_bin(sb, RSLC_B_ADD, c, sb_i(sb, d));
      e[k] = pc_wrap(s, sb_bin(sb, RSLC_B_SHR, c, sb_i(sb, 7)), k ? s->wrap_t : s->wrap_s,
            k ? s->size_t_ : s->size_s, pc_lod(sb, base_lod, next));
   }
   return sb_con(sb, sb->u[2], 2, e[0], e[1]);
}

/* int2(((uv.x >> lod) - 64) & 0x7f, ((uv.y >> lod) - 64) & 0x7f) */
static uint32_t pc_frac_uv(const struct pc_sample *s, struct rslc_var *base_lod, bool next)
{
   const struct shader_build *sb = s->sb;
   uint32_t e[2];
   int k;
   for (k = 0; k < 2; k++)
      e[k] = sb_bin(sb, RSLC_B_BAND,
            sb_bin(sb, RSLC_B_SUB,
                  sb_bin(sb, RSLC_B_SHR, sb_swz(sb, sb_ref(sb, s->uv), k ? "y" : "x"),
                        pc_lod(sb, base_lod, next)),
                  sb_i(sb, 64)),
            sb_i(sb, 0x7f));
   return sb_con(sb, sb->i[2], 2, e[0], e[1]);
}

/* uint2(WrapCoord(uv.x >> (7 + base_lod [+ 1]), ...), ...) */
static uint32_t pc_point_uv(const struct pc_sample *s, struct rslc_var *base_lod, bool next)
{
   const struct shader_build *sb = s->sb;
   uint32_t e[2];
   int k;
   for (k = 0; k < 2; k++)
   {
      uint32_t sh = sb_bin(sb, RSLC_B_ADD, sb_i(sb, 7), sb_ref(sb, base_lod));
      if (next)
         sh = sb_bin(sb, RSLC_B_ADD, sh, sb_i(sb, 1));
      e[k] = pc_wrap(s, sb_bin(sb, RSLC_B_SHR, sb_swz(sb, sb_ref(sb, s->uv), k ? "y" : "x"), sh),
            k ? s->wrap_t : s->wrap_s, k ? s->size_t_ : s->size_s, pc_lod(sb, base_lod, next));
   }
   return sb_con(sb, sb->u[2], 2, e[0], e[1]);
}

/* the manual sampling half of sampleTexture */
static void pc_sample_manual(const struct shader_build *sb, const ShaderHostConfig *host_config,
      const struct sb_bitfield *bf, struct pc_sample *s)
{
   struct ps_common *c = s->c;
   struct rslc_var *texmode0, *texmode1, *mag_linear, *mipmap_linear, *min_linear, *diag_lod,
         *lod_bias, *min_lod, *max_lod, *uv_delta_x, *uv_delta_y, *uv_delta, *max_delta, *lod,
         *is_linear, *base_lod, *frac_lod;
   uint32_t then_s, else_s, inner;

#define TM0(field)                                                                                 \
   sb_bitfield_extract(sb, bf, false, sb_ref(sb, texmode0), SamplerTM0_##field##_BITS)
#define TM1(field)                                                                                 \
   sb_bitfield_extract(sb, bf, false, sb_ref(sb, texmode1), SamplerTM1_##field##_BITS)
#define NZ(e) sb_bin(sb, RSLC_B_NE, e, sb_u(sb, 0u))
#define PACK2(c_) sb_swz(sb, sb_idx(sb, sb_ref(sb, s->c->ps[PSU_PACK2]), sb_ref(sb, s->texmap)), c_)
   texmode0 = rslc_b_local(sb->b, "texmode0", sb->u[1], PACK2("z"), false);
   texmode1 = rslc_b_local(sb->b, "texmode1", sb->u[1], PACK2("w"), false);
   s->wrap_s = rslc_b_local(sb->b, "wrap_s", sb->u[1], TM0(wrap_u), false);
   s->wrap_t = rslc_b_local(sb->b, "wrap_t", sb->u[1], TM0(wrap_v), false);
   mag_linear = rslc_b_local(sb->b, "mag_linear", sb->bl, NZ(TM0(mag_filter)), false);
   mipmap_linear = rslc_b_local(sb->b, "mipmap_linear", sb->bl, NZ(TM0(mipmap_filter)), false);
   min_linear = rslc_b_local(sb->b, "min_linear", sb->bl, NZ(TM0(min_filter)), false);
   diag_lod = rslc_b_local(sb->b, "diag_lod", sb->bl, NZ(TM0(diag_lod)), false);
   lod_bias = rslc_b_local(sb->b, "lod_bias", sb->i[1],
         sb_bitfield_extract(sb, bf, true, sb_ref(sb, texmode0), SamplerTM0_lod_bias_BITS), false);
   /* uint max_aniso = TODO; */
   rslc_b_local(sb->b, "lod_clamp", sb->bl, NZ(TM0(lod_clamp)), false);
   min_lod = rslc_b_local(sb->b, "min_lod", sb->i[1], sb_con(sb, sb->i[1], 1, TM1(min_lod)), false);
   max_lod = rslc_b_local(sb->b, "max_lod", sb->i[1], sb_con(sb, sb->i[1], 1, TM1(max_lod)), false);
#undef PACK2
#undef NZ
#undef TM1
#undef TM0

#define TEXDIM(c_)                                                                                 \
   sb_swz(sb, sb_idx(sb, sb_ref(sb, s->c->ps[PSU_TEXDIMS]), sb_ref(sb, s->texmap)), c_)
   if (host_config->manual_texture_sampling_custom_texture_sizes)
   {
      struct rslc_var *native_s, *native_t, *size, *num_layers, *levels;
      native_s = rslc_b_local(sb->b, "native_size_s", sb->i[1], TEXDIM("x"), false);
      native_t = rslc_b_local(sb->b, "native_size_t", sb->i[1], TEXDIM("y"), false);
      size = rslc_b_local(sb->b, "size", sb->i[3],
            sb_call(sb, "textureSize", 2, sb_ref(sb, s->tex), sb_i(sb, 0)), false);
      s->size_s = rslc_b_local(sb->b, "size_s", sb->i[1], sb_swz(sb, sb_ref(sb, size), "x"), false);
      s->size_t_ = rslc_b_local(
            sb->b, "size_t", sb->i[1], sb_swz(sb, sb_ref(sb, size), "y"), false);
      num_layers = rslc_b_local(
            sb->b, "num_layers", sb->i[1], sb_swz(sb, sb_ref(sb, size), "z"), false);
      if (g_backend_info.bSupportsTextureQueryLevels)
      {
         levels = rslc_b_local(sb->b, "number_of_levels", sb->i[1],
               sb_call(sb, "textureQueryLevels", 1, sb_ref(sb, s->tex)), false);
      }
      else
      {
         levels = rslc_b_local(sb->b, "number_of_levels", sb->i[1], sb_i(sb, 256), false);
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "textureQueryLevels is not supported!  Odd graphical results may "
               "occur if custom textures are in use!");
      }
      /* Prevent out-of-bounds LOD values when using custom textures */
      sb_set(sb, sb_ref(sb, max_lod),
            sb_call(sb, "min", 2, sb_ref(sb, max_lod),
                  sb_bin(sb, RSLC_B_SHL, sb_bin(sb, RSLC_B_SUB, sb_ref(sb, levels), sb_i(sb, 1)),
                        sb_i(sb, 4))));
      /* Rescale uv to account for the new texture size */
      sb_set(sb, sb_swz(sb, sb_ref(sb, s->uv), "x"),
            sb_bin(sb, RSLC_B_DIV,
                  sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, s->uv), "x"), sb_ref(sb, s->size_s)),
                  sb_ref(sb, native_s)));
      sb_set(sb, sb_swz(sb, sb_ref(sb, s->uv), "y"),
            sb_bin(sb, RSLC_B_DIV,
                  sb_bin(
                        sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, s->uv), "y"), sb_ref(sb, s->size_t_)),
                  sb_ref(sb, native_t)));
      /* Clamp layer as well (texture() automatically clamps, but texelFetch() doesn't) */
      sb_set(sb, sb_ref(sb, s->layer),
            sb_call(sb, "clamp", 3, sb_ref(sb, s->layer), sb_i(sb, 0),
                  sb_bin(sb, RSLC_B_SUB, sb_ref(sb, num_layers), sb_i(sb, 1))));
   }
   else
   {
      s->size_s = rslc_b_local(sb->b, "size_s", sb->i[1], TEXDIM("x"), false);
      s->size_t_ = rslc_b_local(sb->b, "size_t", sb->i[1], TEXDIM("y"), false);
   }
#undef TEXDIM

   {
      /* The software renderer uses the equivalent of coarse derivatives, so use them here for
       * consistency.  This hasn't been hardware tested.
       * Note that bSupportsCoarseDerivatives being false only means dFdxCoarse and dFdxFine don't
       * exist.  The GPU may still implement dFdx using coarse derivatives; we just don't have the
       * ability to specifically require it. */
      const bool coarse = g_backend_info.bSupportsCoarseDerivatives;
      uv_delta_x = rslc_b_local(sb->b, "uv_delta_x", sb->f[2],
            sb_call(sb, "abs", 1,
                  sb_call(sb, coarse ? "dFdxCoarse" : "dFdx", 1,
                        sb_con(sb, sb->f[2], 1, sb_ref(sb, s->uv)))),
            false);
      uv_delta_y = rslc_b_local(sb->b, "uv_delta_y", sb->f[2],
            sb_call(sb, "abs", 1,
                  sb_call(sb, coarse ? "dFdyCoarse" : "dFdy", 1,
                        sb_con(sb, sb->f[2], 1, sb_ref(sb, s->uv)))),
            false);
   }

   /* TODO: LOD bias is normally S2.5 (Dolphin uses S7.8 for arbitrary mipmap detection and higher
    * IRs), but (at least per the software renderer) actual LOD is S28.4.  How does this work?
    * Also, note that we can make some assumptions due to use of a SamplerState version of the BP
    * configuration, which tidies things compared to whatever nonsense games can put in. */
   uv_delta = rslc_b_local(sb->b, "uv_delta", sb->f[2],
         rslc_b_select(sb->b, sb_ref(sb, diag_lod),
               sb_bin(sb, RSLC_B_ADD, sb_ref(sb, uv_delta_x), sb_ref(sb, uv_delta_y)),
               sb_call(sb, "max", 2, sb_ref(sb, uv_delta_x), sb_ref(sb, uv_delta_y))),
         false);
   max_delta = rslc_b_local(sb->b, "max_delta", sb->f[1],
         sb_call(sb, "max", 2,
               sb_bin(sb, RSLC_B_DIV, sb_swz(sb, sb_ref(sb, uv_delta), "x"), sb_f(sb, 128.0)),
               sb_bin(sb, RSLC_B_DIV, sb_swz(sb, sb_ref(sb, uv_delta), "y"), sb_f(sb, 128.0))),
         false);
   /* log2(x) is undefined if x <= 0, but in practice it seems log2(0) is -infinity, which becomes
    * INT_MIN. If lod_bias is negative, adding it to INT_MIN causes an underflow, resulting in a
    * large positive value. Hardware testing indicates that min_lod should be used when the
    * derivative is 0. */
   lod = rslc_b_local(sb->b, "lod", sb->i[1],
         rslc_b_select(sb->b, sb_bin(sb, RSLC_B_EQ, sb_ref(sb, max_delta), sb_f(sb, 0.0)),
               sb_ref(sb, min_lod),
               sb_bin(sb, RSLC_B_ADD,
                     sb_con(sb, sb->i[1], 1,
                           sb_call(sb, "floor", 1,
                                 sb_bin(sb, RSLC_B_MUL,
                                       sb_call(sb, "log2", 1, sb_ref(sb, max_delta)),
                                       sb_f(sb, 16.0)))),
                     sb_bin(sb, RSLC_B_SHR, sb_ref(sb, lod_bias), sb_i(sb, 4)))),
         false);

   is_linear = rslc_b_local(sb->b, "is_linear", sb->bl,
         rslc_b_select(sb->b, sb_bin(sb, RSLC_B_GT, sb_ref(sb, lod), sb_i(sb, 0)),
               sb_ref(sb, min_linear), sb_ref(sb, mag_linear)),
         false);
   sb_set(sb, sb_ref(sb, lod),
         sb_call(sb, "clamp", 3, sb_ref(sb, lod), sb_ref(sb, min_lod), sb_ref(sb, max_lod)));
   base_lod = rslc_b_local(
         sb->b, "base_lod", sb->i[1], sb_bin(sb, RSLC_B_SHR, sb_ref(sb, lod), sb_i(sb, 4)), false);
   frac_lod = rslc_b_local(sb->b, "frac_lod", sb->i[1],
         sb_bin(sb, RSLC_B_BAND, sb_ref(sb, lod), sb_i(sb, 15)), false);
   rslc_b_begin_block(sb->b);
   /* Round to nearest LOD in point mode */
   sb_do(sb, sb_un(sb, RSLC_B_POSTINC, sb_ref(sb, base_lod)));
   then_s = rslc_b_end_block(sb->b);
   rslc_b_stmt(sb->b,
         pc_if(sb,
               sb_bin(sb, RSLC_B_AND, sb_un(sb, RSLC_B_NOT, sb_ref(sb, mipmap_linear)),
                     sb_bin(sb, RSLC_B_GE, sb_ref(sb, frac_lod), sb_i(sb, 8))),
               then_s, 0));

#define PC_NEXT_LOD_COND()                                                                         \
   sb_bin(sb, RSLC_B_AND, sb_bin(sb, RSLC_B_NE, sb_ref(sb, frac_lod), sb_i(sb, 0)),                \
         sb_ref(sb, mipmap_linear))
   /* linear */
   rslc_b_begin_block(sb->b);
   {
      struct rslc_var *texuv1, *texuv2, *frac_uv, *result;
      texuv1 = rslc_b_local(
            sb->b, "texuv1", sb->u[2], pc_linear_uv(s, base_lod, false, -64), false);
      texuv2 = rslc_b_local(sb->b, "texuv2", sb->u[2], pc_linear_uv(s, base_lod, false, 64), false);
      frac_uv = rslc_b_local(sb->b, "frac_uv", sb->i[2], pc_frac_uv(s, base_lod, false), false);
      result = rslc_b_local(sb->b, "result", sb->i[4],
            pc_call(sb, c->read_texture_linear, 6, sb_ref(sb, s->tex), sb_ref(sb, texuv1),
                  sb_ref(sb, texuv2), sb_ref(sb, s->layer), sb_ref(sb, base_lod),
                  sb_ref(sb, frac_uv)),
            false);
      rslc_b_begin_block(sb->b);
      sb_set(sb, sb_ref(sb, texuv1), pc_linear_uv(s, base_lod, true, -64));
      sb_set(sb, sb_ref(sb, texuv2), pc_linear_uv(s, base_lod, true, 64));
      sb_set(sb, sb_ref(sb, frac_uv), pc_frac_uv(s, base_lod, true));
      sb_op_set(sb, RSLC_B_MUL, sb_ref(sb, result),
            sb_bin(sb, RSLC_B_SUB, sb_i(sb, 16), sb_ref(sb, frac_lod)));
      sb_op_set(sb, RSLC_B_ADD, sb_ref(sb, result),
            sb_bin(sb, RSLC_B_MUL,
                  pc_call(sb, c->read_texture_linear, 6, sb_ref(sb, s->tex), sb_ref(sb, texuv1),
                        sb_ref(sb, texuv2), sb_ref(sb, s->layer), pc_lod(sb, base_lod, true),
                        sb_ref(sb, frac_uv)),
                  sb_ref(sb, frac_lod)));
      sb_op_set(sb, RSLC_B_SHR, sb_ref(sb, result), sb_i(sb, 4));
      inner = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, pc_if(sb, PC_NEXT_LOD_COND(), inner, 0));
      pc_return(sb, sb_ref(sb, result));
   }
   then_s = rslc_b_end_block(sb->b);

   /* point */
   rslc_b_begin_block(sb->b);
   {
      struct rslc_var *texuv, *result;
      texuv = rslc_b_local(sb->b, "texuv", sb->u[2], pc_point_uv(s, base_lod, false), false);
      result = rslc_b_local(sb->b, "result", sb->i[4],
            pc_call(sb, c->read_texture, 5, sb_ref(sb, s->tex), sb_swz(sb, sb_ref(sb, texuv), "x"),
                  sb_swz(sb, sb_ref(sb, texuv), "y"), sb_ref(sb, s->layer), sb_ref(sb, base_lod)),
            false);
      rslc_b_begin_block(sb->b);
      sb_set(sb, sb_ref(sb, texuv), pc_point_uv(s, base_lod, true));
      sb_op_set(sb, RSLC_B_MUL, sb_ref(sb, result),
            sb_bin(sb, RSLC_B_SUB, sb_i(sb, 16), sb_ref(sb, frac_lod)));
      sb_op_set(sb, RSLC_B_ADD, sb_ref(sb, result),
            sb_bin(sb, RSLC_B_MUL,
                  pc_call(sb, c->read_texture, 5, sb_ref(sb, s->tex),
                        sb_swz(sb, sb_ref(sb, texuv), "x"), sb_swz(sb, sb_ref(sb, texuv), "y"),
                        sb_ref(sb, s->layer), pc_lod(sb, base_lod, true)),
                  sb_ref(sb, frac_lod)));
      sb_op_set(sb, RSLC_B_SHR, sb_ref(sb, result), sb_i(sb, 4));
      inner = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, pc_if(sb, PC_NEXT_LOD_COND(), inner, 0));
      pc_return(sb, sb_ref(sb, result));
   }
   else_s = rslc_b_end_block(sb->b);
#undef PC_NEXT_LOD_COND
   rslc_b_stmt(sb->b, pc_if(sb, sb_ref(sb, is_linear), then_s, else_s));
}

/* readTexture, readTextureLinear, SafeModulo and WrapCoord */
static void pc_manual_functions(
      const struct shader_build *sb, const ShaderHostConfig *host_config, struct ps_common *c)
{
   static const char *const rt_names[5] = {"tex", "u", "v", "layer", "lod"};
   static const char *const rtl_names[6] = {"tex", "uv1", "uv2", "layer", "lod", "frac_uv"};
   static const char *const sm_names[2] = {"dividend", "divisor"};
   static const char *const wc_names[3] = {"coord", "wrap", "size"};
   static const unsigned dirs[6] = {
         RSLC_B_IN, RSLC_B_IN, RSLC_B_IN, RSLC_B_IN, RSLC_B_IN, RSLC_B_IN};
   const struct rslc_type *sampler = rslc_b_sampler_type(
         sb->b, RSLC_B_SAMPLER_2D_ARRAY, RSLC_BASE_FLOAT);
   const struct rslc_type *types[6];
   struct rslc_func *f;
   struct rslc_var *coord, *wrap, *size;
   uint32_t body, then_s, else_s, terms[4];
   int k;

   types[0] = sampler;
   types[1] = types[2] = sb->u[1];
   types[3] = types[4] = sb->i[1];
   f = c->read_texture = rslc_b_func(sb->b, "readTexture", sb->i[4], 5, types, dirs, rt_names);
   rslc_b_func_begin(sb->b, f);
   pc_return(sb,
         pc_call(sb, c->iround[4], 1,
               sb_bin(sb, RSLC_B_MUL,
                     sb_call(sb, "texelFetch", 3, sb_ref(sb, rslc_b_param(f, 0)),
                           sb_con(sb, sb->i[3], 3, sb_ref(sb, rslc_b_param(f, 1)),
                                 sb_ref(sb, rslc_b_param(f, 2)), sb_ref(sb, rslc_b_param(f, 3))),
                           sb_ref(sb, rslc_b_param(f, 4))),
                     sb_f(sb, 255.0))));
   rslc_b_func_end(sb->b);

   types[1] = types[2] = sb->u[2];
   types[3] = types[4] = sb->i[1];
   types[5] = sb->i[2];
   f = c->read_texture_linear = rslc_b_func(
         sb->b, "readTextureLinear", sb->i[4], 6, types, dirs, rtl_names);
   rslc_b_func_begin(sb->b, f);
   for (k = 0; k < 4; k++)
   {
      /* readTexture(tex, uvA.x, uvB.y, layer, lod) * (128 - frac_uv.x or frac_uv.x) * (...) */
      struct rslc_var *uv_x = rslc_b_param(f, (k & 1) ? 2 : 1);
      struct rslc_var *uv_y = rslc_b_param(f, (k & 2) ? 2 : 1);
      uint32_t fx = sb_swz(sb, sb_ref(sb, rslc_b_param(f, 5)), "x");
      uint32_t fy = sb_swz(sb, sb_ref(sb, rslc_b_param(f, 5)), "y");
      if (!(k & 1))
         fx = sb_bin(sb, RSLC_B_SUB, sb_i(sb, 128), fx);
      if (!(k & 2))
         fy = sb_bin(sb, RSLC_B_SUB, sb_i(sb, 128), fy);
      terms[k] = sb_bin(sb, RSLC_B_MUL,
            sb_bin(sb, RSLC_B_MUL,
                  pc_call(sb, c->read_texture, 5, sb_ref(sb, rslc_b_param(f, 0)),
                        sb_swz(sb, sb_ref(sb, uv_x), "x"), sb_swz(sb, sb_ref(sb, uv_y), "y"),
                        sb_ref(sb, rslc_b_param(f, 3)), sb_ref(sb, rslc_b_param(f, 4))),
                  fx),
            fy);
   }
   {
      struct rslc_var *result = rslc_b_local(sb->b, "result", sb->i[4],
            sb_bin(sb, RSLC_B_ADD,
                  sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_ADD, terms[0], terms[1]), terms[2]),
                  terms[3]),
            false);
      pc_return(sb, sb_bin(sb, RSLC_B_SHR, sb_ref(sb, result), sb_i(sb, 14)));
   }
   rslc_b_func_end(sb->b);

   if (host_config->manual_texture_sampling_custom_texture_sizes)
   {
      /* This is slower, and doesn't result in the same odd behavior that happens on console when
       * wrapping with non-power-of-2 sizes, but it's fine for custom textures to have non-console
       * behavior.
       * Both GLSL and HLSL produce undefined values when the modulo operator (%) is used with a
       * negative dividend and a positive divisor.  We want a positive value such that
       * SafeModulo(-1, 3) is 2. */
      struct rslc_var *dividend, *divisor;
      types[0] = types[1] = sb->i[1];
      f = c->safe_modulo = rslc_b_func(sb->b, "SafeModulo", sb->i[1], 2, types, dirs, sm_names);
      rslc_b_func_begin(sb->b, f);
      dividend = rslc_b_param(f, 0);
      divisor = rslc_b_param(f, 1);
      rslc_b_begin_block(sb->b);
      pc_return(sb, sb_bin(sb, RSLC_B_MOD, sb_ref(sb, dividend), sb_ref(sb, divisor)));
      then_s = rslc_b_end_block(sb->b);
      rslc_b_begin_block(sb->b);
      /* This works because ~x is the same as -x - 1.
       * `~x % 5` over -5 to -1 gives 4, 3, 2, 1, 0.  `4 - (~x % 5)` gives 0, 1, 2, 3, 4. */
      pc_return(sb,
            sb_bin(sb, RSLC_B_SUB, sb_bin(sb, RSLC_B_SUB, sb_ref(sb, divisor), sb_i(sb, 1)),
                  sb_bin(sb, RSLC_B_MOD, sb_un(sb, RSLC_B_BITNOT, sb_ref(sb, dividend)),
                        sb_ref(sb, divisor))));
      else_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b,
            pc_if(sb, sb_bin(sb, RSLC_B_GE, sb_ref(sb, dividend), sb_i(sb, 0)), then_s, else_s));
      rslc_b_func_end(sb->b);
   }

   types[0] = sb->i[1];
   types[1] = sb->u[1];
   types[2] = sb->i[1];
   f = c->wrap_coord = rslc_b_func(sb->b, "WrapCoord", sb->u[1], 3, types, dirs, wc_names);
   rslc_b_func_begin(sb->b, f);
   coord = rslc_b_param(f, 0);
   wrap = rslc_b_param(f, 1);
   size = rslc_b_param(f, 2);
   rslc_b_begin_block(sb->b);
   rslc_b_stmt(sb->b, rslc_b_case(sb->b, (int32_t)WRAP_MODE_CLAMP));
   /* confirmed that clamp is used for invalid (3) via hardware test */
   rslc_b_stmt(sb->b, rslc_b_default(sb->b));
   pc_return(sb,
         sb_con(sb, sb->u[1], 1,
               sb_call(sb, "clamp", 3, sb_ref(sb, coord), sb_i(sb, 0),
                     sb_bin(sb, RSLC_B_SUB, sb_ref(sb, size), sb_i(sb, 1)))));
   rslc_b_stmt(sb->b, rslc_b_case(sb->b, (int32_t)WRAP_MODE_REPEAT));
   if (c->safe_modulo)
   {
      pc_return(sb,
            sb_con(sb, sb->u[1], 1,
                  pc_call(sb, c->safe_modulo, 2, sb_ref(sb, coord), sb_ref(sb, size))));
   }
   else
   {
      pc_return(sb,
            sb_con(sb, sb->u[1], 1,
                  sb_bin(sb, RSLC_B_BAND, sb_ref(sb, coord),
                        sb_bin(sb, RSLC_B_SUB, sb_ref(sb, size), sb_i(sb, 1)))));
   }
   rslc_b_stmt(sb->b, rslc_b_case(sb->b, (int32_t)WRAP_MODE_MIRROR));
   rslc_b_begin_block(sb->b);
   sb_set(sb, sb_ref(sb, coord), sb_un(sb, RSLC_B_BITNOT, sb_ref(sb, coord)));
   then_s = rslc_b_end_block(sb->b);
   if (c->safe_modulo)
   {
      rslc_b_stmt(sb->b,
            pc_if(sb,
                  sb_bin(sb, RSLC_B_GE,
                        pc_call(sb, c->safe_modulo, 2, sb_ref(sb, coord),
                              sb_bin(sb, RSLC_B_MUL, sb_i(sb, 2), sb_ref(sb, size))),
                        sb_ref(sb, size)),
                  then_s, 0));
      pc_return(sb,
            sb_con(sb, sb->u[1], 1,
                  pc_call(sb, c->safe_modulo, 2, sb_ref(sb, coord), sb_ref(sb, size))));
   }
   else
   {
      rslc_b_stmt(sb->b,
            pc_if(sb,
                  sb_bin(sb, RSLC_B_NE,
                        sb_bin(sb, RSLC_B_BAND, sb_ref(sb, coord), sb_ref(sb, size)), sb_i(sb, 0)),
                  then_s, 0));
      pc_return(sb,
            sb_con(sb, sb->u[1], 1,
                  sb_bin(sb, RSLC_B_BAND, sb_ref(sb, coord),
                        sb_bin(sb, RSLC_B_SUB, sb_ref(sb, size), sb_i(sb, 1)))));
   }
   body = rslc_b_end_block(sb->b);
   rslc_b_stmt(sb->b, rslc_b_switch(sb->b, sb_ref(sb, wrap), body));
   rslc_b_func_end(sb->b);
}

void pixel_common_functions_build(const struct shader_build *sb,
      const ShaderHostConfig *host_config, bool bounding_box, const struct sb_bitfield *bitfield,
      struct ps_common *c)
{
   static const char *const st_names[4] = {"texmap", "tex", "uv", "layer"};
   static const unsigned dirs[4] = {RSLC_B_IN, RSLC_B_IN, RSLC_B_IN, RSLC_B_IN};
   const struct rslc_type *types[SU_COUNT + PSU_COUNT];
   const char *names[SU_COUNT + PSU_COUNT];
   const struct rslc_type *sampler;
   struct rslc_b_quals q;
   struct pc_sample s;
   unsigned k;

   memset(c, 0, sizeof(*c));
   /* dot product for integer vectors */
   c->idot3 = pc_idot(sb, 3);
   c->idot4 = pc_idot(sb, 4);
   /* rounding + casting to integer at once in a single function */
   for (k = 1; k <= 4; k++)
      c->iround[k] = pc_iround(sb, k);

   sampler = rslc_b_sampler_type(sb->b, RSLC_B_SAMPLER_2D_ARRAY, RSLC_BASE_FLOAT);
   rslc_b_quals_init(&q);
   sb_sampler(sb, &q, 0);
   c->samp = rslc_b_declare(sb->b, &q, "samp", rslc_b_array(sb->b, sampler, 8), 0);

   rslc_b_quals_init(&q);
   sb_ubo(sb, &q, 1);
   rslc_b_block_q(sb->b, &q, "PSBlock", NULL, types, names, pc_uniforms(sb, types, names), c->ps);

   if (host_config->per_pixel_lighting)
   {
      const struct rslc_type *light = sb_light_struct(sb);
      rslc_b_quals_init(&q);
      sb_ubo(sb, &q, 2);
      rslc_b_block_q(sb->b, &q, "VSBlock", NULL, types, names,
            sb_vertex_uniforms(sb, light, types, names, 0), c->vs);
   }

   if (bounding_box)
      pc_bounding_box(sb, c);

   if (host_config->manual_texture_sampling)
      pc_manual_functions(sb, host_config, c);

   types[0] = sb->u[1];
   types[1] = sampler;
   types[2] = sb->i[2];
   types[3] = sb->i[1];
   c->sample_texture = rslc_b_func(sb->b, "sampleTexture", sb->i[4], 4, types, dirs, st_names);
   rslc_b_func_begin(sb->b, c->sample_texture);
   memset(&s, 0, sizeof(s));
   s.sb = sb;
   s.c = c;
   s.texmap = rslc_b_param(c->sample_texture, 0);
   s.tex = rslc_b_param(c->sample_texture, 1);
   s.uv = rslc_b_param(c->sample_texture, 2);
   s.layer = rslc_b_param(c->sample_texture, 3);
   if (!host_config->manual_texture_sampling)
   {
      struct rslc_var *size_s, *size_t_, *coords;
      uint32_t e;
#define TEXDIM(c_) sb_swz(sb, sb_idx(sb, sb_ref(sb, c->ps[PSU_TEXDIMS]), sb_ref(sb, s.texmap)), c_)
      size_s = rslc_b_local(sb->b, "size_s", sb->f[1],
            sb_con(sb, sb->f[1], 1, sb_bin(sb, RSLC_B_MUL, TEXDIM("x"), sb_i(sb, 128))), false);
      size_t_ = rslc_b_local(sb->b, "size_t", sb->f[1],
            sb_con(sb, sb->f[1], 1, sb_bin(sb, RSLC_B_MUL, TEXDIM("y"), sb_i(sb, 128))), false);
#undef TEXDIM
      coords = rslc_b_local(sb->b, "coords", sb->f[3],
            sb_con(sb, sb->f[3], 3,
                  sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[1], 1, sb_swz(sb, sb_ref(sb, s.uv), "x")),
                        sb_ref(sb, size_s)),
                  sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[1], 1, sb_swz(sb, sb_ref(sb, s.uv), "y")),
                        sb_ref(sb, size_t_)),
                  sb_ref(sb, s.layer)),
            false);
      if (!host_config->backend_sampler_lod_bias)
      {
         struct rslc_var *texmode0, *lod_bias;
         texmode0 = rslc_b_local(sb->b, "texmode0", sb->u[1],
               sb_swz(sb, sb_idx(sb, sb_ref(sb, c->ps[PSU_PACK2]), sb_ref(sb, s.texmap)), "z"),
               false);
         lod_bias = rslc_b_local(sb->b, "lod_bias", sb->f[1],
               sb_bin(sb, RSLC_B_DIV,
                     sb_con(sb, sb->f[1], 1,
                           sb_bitfield_extract(sb, bitfield, true, sb_ref(sb, texmode0),
                                 SamplerTM0_lod_bias_BITS)),
                     sb_f(sb, 256.0)),
               false);
         e = sb_call(sb, "texture", 3, sb_ref(sb, s.tex), sb_ref(sb, coords), sb_ref(sb, lod_bias));
      }
      else
      {
         e = sb_call(sb, "texture", 2, sb_ref(sb, s.tex), sb_ref(sb, coords));
      }
      pc_return(sb, pc_call(sb, c->iround[4], 1, sb_bin(sb, RSLC_B_MUL, sb_f(sb, 255.0), e)));
   }
   else
   {
      pc_sample_manual(sb, host_config, bitfield, &s);
   }
   rslc_b_func_end(sb->b);
}

/* DolphinFragmentInput's members */
enum
{
   FIN_COLOR_0,
   FIN_COLOR_1,
   FIN_LAYER,
   FIN_NORMAL,
   FIN_POSITION,
   FIN_TEX0
};
enum
{
   FOUT_MAIN,
   FOUT_LAST_TEXTURE
};

struct ps_build
{
   const struct shader_build *sb;
   const struct pixel_shader_uid_data *uid_data;
   const ShaderHostConfig *host_config;
   api_type_t api_type;
   struct sb_bitfield bitfield;
   struct ps_common c;
   /* the fragment body's locals */
   struct rslc_var *col0, *col1, *layer, *c0, *c1, *c2, *prev, *rastemp, *rawtextemp, *textemp,
         *konsttemp, *comp16, *comp24, *alphabump, *tevcoord, *wrappedcoord, *tempcoord, *tevin[4];
   struct rslc_var *fixpoint_uv[8], *iindtex[4];
};

static uint32_t pb_r(const struct ps_build *p, struct rslc_var *v)
{
   return sb_ref(p->sb, v);
}

static uint32_t pb_swz(const struct ps_build *p, struct rslc_var *v, const char *s)
{
   return sb_swz(p->sb, sb_ref(p->sb, v), s);
}

/* intN(v, v, ...) of an int literal, negative ones as the text writes them */
static uint32_t pb_ivec(const struct shader_build *sb, unsigned n, int v)
{
   uint32_t a[4];
   unsigned k;
   for (k = 0; k < n; k++)
      a[k] = v < 0 ? sb_un(sb, RSLC_B_NEG, sb_i(sb, -v)) : sb_i(sb, v);
   if (n == 1)
      return a[0];
   return rslc_b_construct(sb->b, sb->i[n], a, n);
}

/* a literal int as the text writes it */
static uint32_t pb_int(const struct shader_build *sb, int v)
{
   return v < 0 ? sb_un(sb, RSLC_B_NEG, sb_i(sb, -v)) : sb_i(sb, v);
}

/* sampleTextureWrapper(texmap, uv, layer) */
static uint32_t pb_sample(const struct ps_build *p, u32 texmap, uint32_t uv)
{
   const struct shader_build *sb = p->sb;
   uint32_t a[4];
   a[0] = sb_u(sb, texmap);
   a[1] = sb_idx(sb, pb_r(p, p->c.samp), sb_u(sb, texmap));
   a[2] = uv;
   a[3] = pb_r(p, p->layer);
   return rslc_b_call(sb->b, p->c.sample_texture, a, 4);
}

/* tev_c_input_table */
static uint32_t pb_c_input(const struct ps_build *p, TevColorArg arg)
{
   const struct shader_build *sb = p->sb;
   switch (arg)
   {
      case TEV_COLOR_ARG_PREV_COLOR:
         return pb_swz(p, p->prev, "rgb");
      case TEV_COLOR_ARG_PREV_ALPHA:
         return pb_swz(p, p->prev, "aaa");
      case TEV_COLOR_ARG_COLOR0:
         return pb_swz(p, p->c0, "rgb");
      case TEV_COLOR_ARG_ALPHA0:
         return pb_swz(p, p->c0, "aaa");
      case TEV_COLOR_ARG_COLOR1:
         return pb_swz(p, p->c1, "rgb");
      case TEV_COLOR_ARG_ALPHA1:
         return pb_swz(p, p->c1, "aaa");
      case TEV_COLOR_ARG_COLOR2:
         return pb_swz(p, p->c2, "rgb");
      case TEV_COLOR_ARG_ALPHA2:
         return pb_swz(p, p->c2, "aaa");
      case TEV_COLOR_ARG_TEX_COLOR:
         return pb_swz(p, p->textemp, "rgb");
      case TEV_COLOR_ARG_TEX_ALPHA:
         return pb_swz(p, p->textemp, "aaa");
      case TEV_COLOR_ARG_RAS_COLOR:
         return pb_swz(p, p->rastemp, "rgb");
      case TEV_COLOR_ARG_RAS_ALPHA:
         return pb_swz(p, p->rastemp, "aaa");
      case TEV_COLOR_ARG_ONE:
         return pb_ivec(sb, 3, 255);
      case TEV_COLOR_ARG_HALF:
         return pb_ivec(sb, 3, 128);
      case TEV_COLOR_ARG_KONST:
         return pb_swz(p, p->konsttemp, "rgb");
      case TEV_COLOR_ARG_ZERO:
      default:
         return pb_ivec(sb, 3, 0);
   }
}

/* tev_a_input_table */
static uint32_t pb_a_input(const struct ps_build *p, TevAlphaArg arg)
{
   switch (arg)
   {
      case TEV_ALPHA_ARG_PREV_ALPHA:
         return pb_swz(p, p->prev, "a");
      case TEV_ALPHA_ARG_ALPHA0:
         return pb_swz(p, p->c0, "a");
      case TEV_ALPHA_ARG_ALPHA1:
         return pb_swz(p, p->c1, "a");
      case TEV_ALPHA_ARG_ALPHA2:
         return pb_swz(p, p->c2, "a");
      case TEV_ALPHA_ARG_TEX_ALPHA:
         return pb_swz(p, p->textemp, "a");
      case TEV_ALPHA_ARG_RAS_ALPHA:
         return pb_swz(p, p->rastemp, "a");
      case TEV_ALPHA_ARG_KONST:
         return pb_swz(p, p->konsttemp, "a");
      case TEV_ALPHA_ARG_ZERO:
      default:
         return sb_i(p->sb, 0);
   }
}

/* tev_c_output_table / tev_a_output_table */
static struct rslc_var *pb_output(const struct ps_build *p, TevOutput dest)
{
   switch (dest)
   {
      case TEV_OUTPUT_COLOR0:
         return p->c0;
      case TEV_OUTPUT_COLOR1:
         return p->c1;
      case TEV_OUTPUT_COLOR2:
         return p->c2;
      case TEV_OUTPUT_PREV:
      default:
         return p->prev;
   }
}

/* WriteTevRegular: (d + bias + lerp(a,b,c)) * scale over components */
static uint32_t pb_tev_regular(
      const struct ps_build *p, const char *s, TevBias bias, TevOp op, TevScale scale)
{
   const struct shader_build *sb = p->sb;
   uint32_t d, a, l;
   /* Regular TEV stage: (d + bias + lerp(a,b,c)) * scale
    * The GameCube/Wii GPU uses a very sophisticated algorithm for scale-lerping:
    * - c is scaled from 0..255 to 0..256, which allows dividing the result by 256 instead of 255
    * - if scale is bigger than one, it is moved inside the lerp calculation for increased accuracy
    * - a rounding bias is added before dividing by 256
    * TODO: Is the rounding bias still added when the scale is divide by 2?  Currently we do not
    * apply it. */
#define TI(k) pb_swz(p, p->tevin[k], s)
   d = TI(3);
   if (bias == TEV_BIAS_ADD_HALF)
      d = sb_bin(sb, RSLC_B_ADD, d, sb_i(sb, 128));
   else if (bias == TEV_BIAS_SUB_HALF)
      d = sb_bin(sb, RSLC_B_SUB, d, sb_i(sb, 128));
   if (scale == TEV_SCALE_2)
      d = sb_bin(sb, RSLC_B_SHL, d, sb_i(sb, 1));
   else if (scale == TEV_SCALE_4)
      d = sb_bin(sb, RSLC_B_SHL, d, sb_i(sb, 2));

   a = sb_bin(sb, RSLC_B_ADD, sb_bin(sb, RSLC_B_SHL, TI(0), sb_i(sb, 8)),
         sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_SUB, TI(1), TI(0)),
               sb_bin(sb, RSLC_B_ADD, TI(2), sb_bin(sb, RSLC_B_SHR, TI(2), sb_i(sb, 7)))));
#undef TI
   if (scale == TEV_SCALE_2)
      a = sb_bin(sb, RSLC_B_SHL, a, sb_i(sb, 1));
   else if (scale == TEV_SCALE_4)
      a = sb_bin(sb, RSLC_B_SHL, a, sb_i(sb, 2));
   if (scale != TEV_SCALE_DIVIDE2)
      a = sb_bin(sb, RSLC_B_ADD, a, sb_i(sb, op == TEV_OP_SUB ? 127 : 128));
   l = sb_bin(sb, RSLC_B_SHR, a, sb_i(sb, 8));
   d = sb_bin(sb, op == TEV_OP_SUB ? RSLC_B_SUB : RSLC_B_ADD, d, l);
   if (scale == TEV_SCALE_DIVIDE2)
      d = sb_bin(sb, RSLC_B_SHR, d, sb_i(sb, 1));
   return d;
}

/* idot(tevin_x.rgb, compN) */
static uint32_t pb_comp(const struct ps_build *p, int k, struct rslc_var *comp)
{
   const struct shader_build *sb = p->sb;
   uint32_t a[2];
   a[0] = pb_swz(p, p->tevin[k], "rgb");
   a[1] = sb_ref(sb, comp);
   return rslc_b_call(sb->b, p->c.idot3, a, 2);
}

/* the compare of a stage: (cmp ? tevin_c.s : zero) */
static uint32_t pb_compare(const struct ps_build *p, TevCompareMode mode, bool eq, bool alpha)
{
   const struct shader_build *sb = p->sb;
   const enum rslc_b_binop op = eq ? RSLC_B_EQ : RSLC_B_GT;
   const char *s = alpha ? "a" : "rgb";
   uint32_t cond;
   switch (mode)
   {
      case TEV_COMPARE_MODE_R8:
         cond = sb_bin(sb, op, pb_swz(p, p->tevin[0], "r"), pb_swz(p, p->tevin[1], "r"));
         break;
      case TEV_COMPARE_MODE_GR16:
         cond = sb_bin(sb, op, pb_comp(p, 0, p->comp16), pb_comp(p, 1, p->comp16));
         break;
      case TEV_COMPARE_MODE_BGR24:
         cond = sb_bin(sb, op, pb_comp(p, 0, p->comp24), pb_comp(p, 1, p->comp24));
         break;
      case TEV_COMPARE_MODE_RGB8:
      default:
         if (alpha)
         {
            cond = sb_bin(sb, op, pb_swz(p, p->tevin[0], "a"), pb_swz(p, p->tevin[1], "a"));
            break;
         }
         if (eq)
            return sb_bin(sb, RSLC_B_MUL,
                  sb_bin(sb, RSLC_B_SUB, pb_ivec(sb, 3, 1),
                        sb_call(sb, "sign", 1,
                              sb_call(sb, "abs", 1,
                                    sb_bin(sb, RSLC_B_SUB, pb_swz(p, p->tevin[0], "rgb"),
                                          pb_swz(p, p->tevin[1], "rgb"))))),
                  pb_swz(p, p->tevin[2], "rgb"));
         return sb_bin(sb, RSLC_B_MUL,
               sb_call(sb, "max", 2,
                     sb_call(sb, "sign", 1,
                           sb_bin(sb, RSLC_B_SUB, pb_swz(p, p->tevin[0], "rgb"),
                                 pb_swz(p, p->tevin[1], "rgb"))),
                     pb_ivec(sb, 3, 0)),
               pb_swz(p, p->tevin[2], "rgb"));
   }
   return rslc_b_select(
         sb->b, cond, pb_swz(p, p->tevin[2], s), alpha ? sb_i(sb, 0) : pb_ivec(sb, 3, 0));
}

/* one of the konst selections, as int4(color, alpha)'s arguments */
static unsigned pb_konst(const struct ps_build *p, KonstSel kc, KonstSel ka, uint32_t *args)
{
   static const int ratio[8] = {255, 223, 191, 159, 128, 96, 64, 32};
   static const char *const rgb_swz[5] = {"rgb", "rrr", "ggg", "bbb", "aaa"};
   static const char *const a_swz[4] = {"r", "g", "b", "a"};
   const struct shader_build *sb = p->sb;
   const u32 c = (u32)kc, a = (u32)ka;
   unsigned n = 0;
   if (c < 0xC)
   {
      const int v = c < 8 ? ratio[c] : 0;
      args[n++] = sb_i(sb, v);
      args[n++] = sb_i(sb, v);
      args[n++] = sb_i(sb, v);
   }
   else
   {
      args[n++] = sb_swz(sb, sb_idx(sb, pb_r(p, p->c.ps[PSU_KCOLORS]), sb_i(sb, (c - 0xC) % 4)),
            rgb_swz[(c - 0xC) / 4]);
   }
   if (a < 0x10)
      args[n++] = sb_i(sb, a < 8 ? ratio[a] : 0);
   else
      args[n++] = sb_swz(sb, sb_idx(sb, pb_r(p, p->c.ps[PSU_KCOLORS]), sb_i(sb, (a - 0x10) % 4)),
            a_swz[(a - 0x10) / 4]);
   return n;
}

/* if (cindmtx[m].w >= 0) t >>= cindmtx[m].w; else t <<= (-cindmtx[m].w); */
static void pb_ind_scale(const struct ps_build *p, struct rslc_var *trans, u32 mtxidx, int n)
{
   const struct shader_build *sb = p->sb;
   uint32_t else_s;
#define MW() sb_swz(sb, sb_idx(sb, pb_r(p, p->c.ps[PSU_INDTEXMTX]), sb_i(sb, (int)mtxidx)), "w")
   /* TODO: should use a shader uid branch for this for better performance */
   if (driver_has_bug(DRIVER_BUG_BROKEN_BITWISE_OP_NEGATION))
   {
      static const char *const names[16] = {"indtexmtx_w_inverse_0", "indtexmtx_w_inverse_1",
            "indtexmtx_w_inverse_2", "indtexmtx_w_inverse_3", "indtexmtx_w_inverse_4",
            "indtexmtx_w_inverse_5", "indtexmtx_w_inverse_6", "indtexmtx_w_inverse_7",
            "indtexmtx_w_inverse_8", "indtexmtx_w_inverse_9", "indtexmtx_w_inverse_10",
            "indtexmtx_w_inverse_11", "indtexmtx_w_inverse_12", "indtexmtx_w_inverse_13",
            "indtexmtx_w_inverse_14", "indtexmtx_w_inverse_15"};
      struct rslc_var *inverse = rslc_b_local(
            sb->b, names[n], sb->i[1], sb_un(sb, RSLC_B_NEG, MW()), false);
      else_s = rslc_b_expr(
            sb->b, rslc_b_assign(sb->b, RSLC_B_SHL, pb_r(p, trans), pb_r(p, inverse)));
   }
   else
   {
      else_s = rslc_b_expr(
            sb->b, rslc_b_assign(sb->b, RSLC_B_SHL, pb_r(p, trans), sb_un(sb, RSLC_B_NEG, MW())));
   }
   rslc_b_stmt(sb->b,
         rslc_b_if(sb->b, sb_bin(sb, RSLC_B_GE, MW(), sb_i(sb, 0)),
               rslc_b_expr(sb->b, rslc_b_assign(sb->b, RSLC_B_SHR, pb_r(p, trans), MW())), else_s));
#undef MW
}

/* WriteStage */
static bool pb_stage(struct ps_build *p, int n)
{
   static const char *const names_iindtevcrd[16] = {"iindtevcrd0", "iindtevcrd1", "iindtevcrd2",
         "iindtevcrd3", "iindtevcrd4", "iindtevcrd5", "iindtevcrd6", "iindtevcrd7", "iindtevcrd8",
         "iindtevcrd9", "iindtevcrd10", "iindtevcrd11", "iindtevcrd12", "iindtevcrd13",
         "iindtevcrd14", "iindtevcrd15"};
   static const char *const names_indtevtrans[16] = {"indtevtrans0", "indtevtrans1", "indtevtrans2",
         "indtevtrans3", "indtevtrans4", "indtevtrans5", "indtevtrans6", "indtevtrans7",
         "indtevtrans8", "indtevtrans9", "indtevtrans10", "indtevtrans11", "indtevtrans12",
         "indtevtrans13", "indtevtrans14", "indtevtrans15"};
   static const char rgba[4] = {'r', 'g', 'b', 'a'};
   const struct shader_build *sb = p->sb;
   const struct pixel_shader_uid_data *uid_data = p->uid_data;
   const struct pixel_shader_stage *const stage = &uid_data->stagehash[n];
   u32 texcoord = stage->tevorders_texcoord;
   const bool has_tex_coord = texcoord < uid_data->genMode_numtexgens;
   struct rslc_var *indtevtrans;
   struct rslc_var *fixpoint;
   ColorCombiner cc;
   AlphaCombiner ac;
   TevStageIndirect tevind;

   cc.hex = stage->cc;
   ac.hex = stage->ac;
   tevind.hex = stage->tevind;

   /* Quirk: when the tex coord is not less than the number of tex gens (i.e. the tex coord does not
    * exist), then tex coord 0 is used (though sometimes glitchy effects happen on console). */
   if (!has_tex_coord)
      texcoord = 0;
   fixpoint = p->fixpoint_uv[texcoord];

   {
      /* Quirk: Referencing a stage above the number of ind stages is undefined behavior,
       * and on console produces a noise pattern (details unknown).
       * Instead, just skip applying the indirect operation, which is close enough.
       * We need to do *something*, as there won't be an iindtex variable otherwise.
       * Viewtiful Joe hits this case (bug 12525).
       * Wrapping and add to previous still apply in this case (and when the stage is disabled). */
      const bool has_ind_stage = tevind.bt < uid_data->genMode_numindstages;
      struct rslc_var *iindtex = has_ind_stage ? p->iindtex[tevind.bt] : NULL;

      /* Perform the indirect op on the incoming regular coordinates
       * using iindtex{} as the offset coords */
      if (has_ind_stage && tevind.bs != IND_TEX_BUMP_ALPHA_OFF)
      {
         static const char *const sel[4] = {"", "x", "y", "z"};
         /* According to libogc, the bump alpha value is 5 bits, and comes from the bottom bits of
          * the component byte, except in the case of ITF_8, which presumably uses the top bits with
          * a mask.
          * https://github.com/devkitPro/libogc/blob/bd24a9b/gc/ogc/gx.h, lines 790 and 3038 */
         static const int shift[4] = {0, 5, 4, 3};
         if (!iindtex)
            return false;
         sb_set(sb, pb_r(p, p->alphabump),
               sb_bin(sb, RSLC_B_BAND,
                     sb_bin(sb, RSLC_B_SHL, pb_swz(p, iindtex, sel[tevind.bs]),
                           sb_i(sb, shift[tevind.fmt])),
                     sb_i(sb, 248)));
      }

      if (has_ind_stage && tevind.matrix_index != IND_MTX_INDEX_OFF)
      {
         /* format */
         static const int fmt_shift[4] = {0, 3, 4, 5};
         /* bias - TODO: Check if this needs to be this complicated... */
         static const char *const bias_field[8] = {"", "x", "y", "xy", "z", "xz", "yz", "xyz"};
         static const unsigned bias_n[8] = {0, 1, 1, 2, 1, 2, 2, 3};
         struct rslc_var *crd;
         u32 mtxidx;
         if (!iindtex)
            return false;
         crd = rslc_b_local(sb->b, names_iindtevcrd[n], sb->i[3],
               sb_bin(sb, RSLC_B_SHR, pb_r(p, iindtex), sb_i(sb, fmt_shift[tevind.fmt])), false);
         if (tevind.bias != IND_TEX_BIAS_NONE)
         {
            const unsigned bn = bias_n[tevind.bias];
            const int add = tevind.fmt == IND_TEX_FORMAT_8 ? -128 : 1;
            uint32_t e;
            if (bn == 1)
               e = sb_con(sb, sb->i[1], 1, pb_int(sb, add));
            else
               e = pb_ivec(sb, bn, add);
            sb_op_set(sb, RSLC_B_ADD, pb_swz(p, crd, bias_field[tevind.bias]), e);
         }

         /* Multiplied by 2 because each matrix has two rows.
          * Note also that the 4th column of the matrix contains the scale factor. */
         mtxidx = 2 * (tevind.matrix_index - 1);

         /* multiply by offset matrix and scale - calculations are likely to overflow badly,
          * yet it works out since we only care about the lower 23 bits (+1 sign bit) of the result
          */
         if (tevind.matrix_id == IND_MTX_ID_INDIRECT)
         {
            uint32_t a[2], b[2];
            a[0] = sb_swz(
                  sb, sb_idx(sb, pb_r(p, p->c.ps[PSU_INDTEXMTX]), sb_i(sb, (int)mtxidx)), "xyz");
            a[1] = pb_r(p, crd);
            b[0] = sb_swz(sb,
                  sb_idx(sb, pb_r(p, p->c.ps[PSU_INDTEXMTX]), sb_i(sb, (int)(mtxidx + 1))), "xyz");
            b[1] = pb_r(p, crd);
            indtevtrans = rslc_b_local(sb->b, names_indtevtrans[n], sb->i[2],
                  sb_bin(sb, RSLC_B_SHR,
                        sb_con(sb, sb->i[2], 2, rslc_b_call(sb->b, p->c.idot3, a, 2),
                              rslc_b_call(sb->b, p->c.idot3, b, 2)),
                        sb_i(sb, 3)),
                  false);
            pb_ind_scale(p, indtevtrans, mtxidx, n);
         }
         else if (tevind.matrix_id == IND_MTX_ID_S || tevind.matrix_id == IND_MTX_ID_T)
         {
            SHADER_GEN_CHECK(has_tex_coord);
            indtevtrans = rslc_b_local(sb->b, names_indtevtrans[n], sb->i[2],
                  sb_bin(sb, RSLC_B_SHR,
                        sb_con(sb, sb->i[2], 1,
                              sb_bin(sb, RSLC_B_MUL, pb_r(p, fixpoint),
                                    pb_swz(
                                          p, crd, tevind.matrix_id == IND_MTX_ID_S ? "xx" : "yy"))),
                        sb_i(sb, 8)),
                  false);
            pb_ind_scale(p, indtevtrans, mtxidx, n);
         }
         else
         {
            indtevtrans = rslc_b_local(
                  sb->b, names_indtevtrans[n], sb->i[2], pb_ivec(sb, 2, 0), false);
            SHADER_GEN_CHECK(tevind.matrix_id <= IND_MTX_ID_T);
         }
      }
      else
      {
         indtevtrans = rslc_b_local(
               sb->b, names_indtevtrans[n], sb->i[2], pb_ivec(sb, 2, 0), false);
         if (tevind.matrix_index == IND_MTX_INDEX_OFF)
         {
            /* If matrix_index is Off (0), matrix_id should be Indirect (0) */
            SHADER_GEN_CHECK(tevind.matrix_id == IND_MTX_ID_INDIRECT);
         }
      }

      /* ---------
       * Wrapping
       * --------- */
      {
         static const int wrap_start[5] = {256, 128, 64, 32, 16};
         IndTexWrap wraps[2];
         int k;
         wraps[0] = tevind.sw;
         wraps[1] = tevind.tw;
         for (k = 0; k < 2; k++)
         {
            const char *c = k ? "y" : "x";
            uint32_t e;
            if (wraps[k] == IND_TEX_WRAP_OFF)
               e = pb_swz(p, fixpoint, c);
            else if (wraps[k] >= IND_TEX_WRAP_0) /* 7 (Invalid) appears to behave as 6 (ITW_0) */
               e = sb_i(sb, 0);
            else
               e = sb_bin(sb, RSLC_B_BAND, pb_swz(p, fixpoint, c),
                     sb_bin(sb, RSLC_B_SUB,
                           sb_bin(sb, RSLC_B_SHL, sb_i(sb, wrap_start[wraps[k] - IND_TEX_WRAP_256]),
                                 sb_i(sb, 7)),
                           sb_i(sb, 1)));
            sb_set(sb, pb_swz(p, p->wrappedcoord, c), e);
         }
      }

      sb_op_set(sb, tevind.fb_addprev ? RSLC_B_ADD : RSLC_B_SET, pb_swz(p, p->tevcoord, "xy"),
            sb_bin(sb, RSLC_B_ADD, pb_r(p, p->wrappedcoord), pb_r(p, indtevtrans)));

      /* Emulate s24 overflows */
      sb_set(sb, pb_swz(p, p->tevcoord, "xy"),
            sb_bin(sb, RSLC_B_SHR,
                  sb_bin(sb, RSLC_B_SHL, pb_swz(p, p->tevcoord, "xy"), sb_i(sb, 8)), sb_i(sb, 8)));
   }

   if (cc.a == TEV_COLOR_ARG_RAS_ALPHA || cc.a == TEV_COLOR_ARG_RAS_COLOR
         || cc.b == TEV_COLOR_ARG_RAS_ALPHA || cc.b == TEV_COLOR_ARG_RAS_COLOR
         || cc.c == TEV_COLOR_ARG_RAS_ALPHA || cc.c == TEV_COLOR_ARG_RAS_COLOR
         || cc.d == TEV_COLOR_ARG_RAS_ALPHA || cc.d == TEV_COLOR_ARG_RAS_COLOR
         || ac.a == TEV_ALPHA_ARG_RAS_ALPHA || ac.b == TEV_ALPHA_ARG_RAS_ALPHA
         || ac.c == TEV_ALPHA_ARG_RAS_ALPHA || ac.d == TEV_ALPHA_ARG_RAS_ALPHA)
   {
      /* Generate swizzle string to represent the Ras color channel swapping */
      char swz[5];
      uint32_t e;
      swz[0] = rgba[stage->ras_swap_r];
      swz[1] = rgba[stage->ras_swap_g];
      swz[2] = rgba[stage->ras_swap_b];
      swz[3] = rgba[stage->ras_swap_a];
      swz[4] = '\0';
      switch (stage->tevorders_colorchan)
      {
         case RAS_COLOR_CHAN_COLOR0:
         case RAS_COLOR_CHAN_COLOR1:
         {
            uint32_t x = sb_bin(sb, RSLC_B_MUL,
                  pb_r(p, stage->tevorders_colorchan == RAS_COLOR_CHAN_COLOR0 ? p->col0 : p->col1),
                  sb_f(sb, 255.0));
            e = rslc_b_call(sb->b, p->c.iround[4], &x, 1);
            break;
         }
         case RAS_COLOR_CHAN_ALPHA_BUMP:
            e = sb_bin(sb, RSLC_B_MUL, pb_ivec(sb, 4, 1), pb_r(p, p->alphabump));
            break;
         case RAS_COLOR_CHAN_NORMALIZED_ALPHA_BUMP:
            e = sb_bin(sb, RSLC_B_MUL, pb_ivec(sb, 4, 1),
                  sb_bin(sb, RSLC_B_BOR, pb_r(p, p->alphabump),
                        sb_bin(sb, RSLC_B_SHR, pb_r(p, p->alphabump), sb_i(sb, 5))));
            break;
         case RAS_COLOR_CHAN_ZERO:
            e = pb_ivec(sb, 4, 0);
            break;
         default:
            /* the text names no such channel */
            return false;
      }
      sb_set(sb, pb_r(p, p->rastemp), sb_swz(sb, e, swz));
   }

   if (stage->tevorders_enable && uid_data->genMode_numtexgens > 0)
   {
      /* Generate swizzle string to represent the texture color channel swapping */
      char swz[5];
      swz[0] = rgba[stage->tex_swap_r];
      swz[1] = rgba[stage->tex_swap_g];
      swz[2] = rgba[stage->tex_swap_b];
      swz[3] = rgba[stage->tex_swap_a];
      swz[4] = '\0';
      sb_set(sb, pb_r(p, p->rawtextemp),
            pb_sample(p, stage->tevorders_texmap, pb_swz(p, p->tevcoord, "xy")));
      sb_set(sb, pb_r(p, p->textemp), pb_swz(p, p->rawtextemp, swz));
   }
   else if (uid_data->genMode_numtexgens == 0)
   {
      /* It seems like the result is always black when no tex coords are enabled, but further
       * testing is needed. */
      sb_set(sb, pb_r(p, p->textemp), pb_ivec(sb, 4, 0));
   }
   else
   {
      sb_set(sb, pb_r(p, p->textemp), pb_ivec(sb, 4, 255));
   }

   if (cc.a == TEV_COLOR_ARG_KONST || cc.b == TEV_COLOR_ARG_KONST || cc.c == TEV_COLOR_ARG_KONST
         || cc.d == TEV_COLOR_ARG_KONST || ac.a == TEV_ALPHA_ARG_KONST
         || ac.b == TEV_ALPHA_ARG_KONST || ac.c == TEV_ALPHA_ARG_KONST
         || ac.d == TEV_ALPHA_ARG_KONST)
   {
      uint32_t args[4];
      const unsigned na = pb_konst(p, stage->tevksel_kc, stage->tevksel_ka, args);
      sb_set(sb, pb_r(p, p->konsttemp), rslc_b_construct(sb->b, sb->i[4], args, na));
   }

   {
      TevColorArg ca[3];
      TevAlphaArg aa[3];
      int k;
      ca[0] = cc.a;
      ca[1] = cc.b;
      ca[2] = cc.c;
      aa[0] = ac.a;
      aa[1] = ac.b;
      aa[2] = ac.c;
      for (k = 0; k < 3; k++)
      {
         if (driver_has_bug(DRIVER_BUG_BROKEN_VECTOR_BITWISE_AND))
            sb_set(sb, pb_r(p, p->tevin[k]),
                  sb_con(sb, sb->i[4], 2,
                        sb_bin(sb, RSLC_B_BAND, pb_c_input(p, ca[k]), sb_i(sb, 255)),
                        sb_bin(sb, RSLC_B_BAND, pb_a_input(p, aa[k]), sb_i(sb, 255))));
         else
            sb_set(sb, pb_r(p, p->tevin[k]),
                  sb_bin(sb, RSLC_B_BAND,
                        sb_con(sb, sb->i[4], 2, pb_c_input(p, ca[k]), pb_a_input(p, aa[k])),
                        pb_ivec(sb, 4, 255)));
      }
      sb_set(sb, pb_r(p, p->tevin[3]),
            sb_con(sb, sb->i[4], 2, pb_c_input(p, cc.d), pb_a_input(p, ac.d)));
   }

   /* color combine */
   {
      uint32_t e;
      if (cc.bias != TEV_BIAS_COMPARE)
         e = pb_tev_regular(p, "rgb", cc.bias, cc.op, cc.scale);
      else
         e = sb_bin(sb, RSLC_B_ADD, pb_swz(p, p->tevin[3], "rgb"),
               pb_compare(p, cc.compare_mode, cc.comparison == TEV_COMPARISON_EQ, false));
      sb_set(sb, pb_swz(p, pb_output(p, cc.dest), "rgb"),
            sb_call(sb, "clamp", 3, e, pb_ivec(sb, 3, cc.clamp ? 0 : -1024),
                  pb_ivec(sb, 3, cc.clamp ? 255 : 1023)));
   }

   /* alpha combine */
   {
      uint32_t e;
      if (ac.bias != TEV_BIAS_COMPARE)
         e = pb_tev_regular(p, "a", ac.bias, ac.op, ac.scale);
      else
         e = sb_bin(sb, RSLC_B_ADD, pb_swz(p, p->tevin[3], "a"),
               pb_compare(p, ac.compare_mode, ac.comparison == TEV_COMPARISON_EQ, true));
      sb_set(sb, pb_swz(p, pb_output(p, ac.dest), "a"),
            sb_call(sb, "clamp", 3, e, pb_int(sb, ac.clamp ? 0 : -1024),
                  pb_int(sb, ac.clamp ? 255 : 1023)));
   }
   return true;
}

/* the body of dolphin_process_emulated_fragment */
static bool pb_fragment_body(struct ps_build *p, struct rslc_var *fin, struct rslc_var *fout,
      struct rslc_func *const *lighting)
{
   static const char *const fixpoint_names[8] = {"fixpoint_uv0", "fixpoint_uv1", "fixpoint_uv2",
         "fixpoint_uv3", "fixpoint_uv4", "fixpoint_uv5", "fixpoint_uv6", "fixpoint_uv7"};
   static const char *const iindtex_names[4] = {"iindtex0", "iindtex1", "iindtex2", "iindtex3"};
   static const char *const ind_shift_names[4] = {
         "ind_shift0", "ind_shift1", "ind_shift2", "ind_shift3"};
   const struct shader_build *sb = p->sb;
   const struct pixel_shader_uid_data *uid_data = p->uid_data;
   const u32 num_stages = uid_data->genMode_numtevstages + 1;
   u32 i;

#define FIN(k) sb_mem(sb, pb_r(p, fin), (uint32_t)k)
#define COLORS(k) sb_idx(sb, pb_r(p, p->c.ps[PSU_COLORS]), sb_i(sb, k))
   p->col0 = rslc_b_local(sb->b, "col0", sb->f[4], FIN(FIN_COLOR_0), false);
   p->col1 = rslc_b_local(sb->b, "col1", sb->f[4], FIN(FIN_COLOR_1), false);
   p->layer = rslc_b_local(sb->b, "layer", sb->i[1], FIN(FIN_LAYER), false);
   p->c0 = rslc_b_local(sb->b, "c0", sb->i[4], COLORS(1), false);
   p->c1 = rslc_b_local(sb->b, "c1", sb->i[4], COLORS(2), false);
   p->c2 = rslc_b_local(sb->b, "c2", sb->i[4], COLORS(3), false);
   p->prev = rslc_b_local(sb->b, "prev", sb->i[4], COLORS(0), false);
#undef COLORS
   p->rastemp = rslc_b_local(sb->b, "rastemp", sb->i[4], pb_ivec(sb, 4, 0), false);
   p->rawtextemp = rslc_b_local(sb->b, "rawtextemp", sb->i[4], pb_ivec(sb, 4, 0), false);
   p->textemp = rslc_b_local(sb->b, "textemp", sb->i[4], pb_ivec(sb, 4, 0), false);
   p->konsttemp = rslc_b_local(sb->b, "konsttemp", sb->i[4], pb_ivec(sb, 4, 0), false);
   p->comp16 = rslc_b_local(sb->b, "comp16", sb->i[3],
         sb_con(sb, sb->i[3], 3, sb_i(sb, 1), sb_i(sb, 256), sb_i(sb, 0)), false);
   p->comp24 = rslc_b_local(sb->b, "comp24", sb->i[3],
         sb_con(sb, sb->i[3], 3, sb_i(sb, 1), sb_i(sb, 256),
               sb_bin(sb, RSLC_B_MUL, sb_i(sb, 256), sb_i(sb, 256))),
         false);
   p->alphabump = rslc_b_local(sb->b, "alphabump", sb->i[1], sb_i(sb, 0), false);
   p->tevcoord = rslc_b_local(sb->b, "tevcoord", sb->i[3], pb_ivec(sb, 3, 0), false);
   p->wrappedcoord = rslc_b_local(sb->b, "wrappedcoord", sb->i[2], pb_ivec(sb, 2, 0), false);
   p->tempcoord = rslc_b_local(sb->b, "tempcoord", sb->i[2], pb_ivec(sb, 2, 0), false);
   {
      static const char *const names[4] = {"tevin_a", "tevin_b", "tevin_c", "tevin_d"};
      int k;
      for (k = 0; k < 4; k++)
         p->tevin[k] = rslc_b_local(sb->b, names[k], sb->i[4], pb_ivec(sb, 4, 0), false);
   }

   if (p->host_config->per_pixel_lighting)
   {
      uint32_t a[3];
      if (uid_data->numColorChans > 0)
      {
         a[0] = pb_r(p, p->col0);
         a[1] = FIN(FIN_POSITION);
         a[2] = FIN(FIN_NORMAL);
         sb_set(sb, pb_r(p, p->col0), rslc_b_call(sb->b, lighting[0], a, 3));
      }
      else
      {
         /* The number of colors available to TEV is determined by numColorChans.
          * We have to provide the fields to match the interface, so set to zero if it's not
          * enabled. */
         sb_set(sb, pb_r(p, p->col0),
               sb_con(sb, sb->f[4], 4, sb_f(sb, 0.0), sb_f(sb, 0.0), sb_f(sb, 0.0), sb_f(sb, 0.0)));
      }
      if (uid_data->numColorChans == 2)
      {
         a[0] = pb_r(p, p->col1);
         a[1] = FIN(FIN_POSITION);
         a[2] = FIN(FIN_NORMAL);
         sb_set(sb, pb_r(p, p->col1), rslc_b_call(sb->b, lighting[1], a, 3));
      }
      else
      {
         sb_set(sb, pb_r(p, p->col1),
               sb_con(sb, sb->f[4], 4, sb_f(sb, 0.0), sb_f(sb, 0.0), sb_f(sb, 0.0), sb_f(sb, 0.0)));
      }
   }

   if (uid_data->genMode_numtexgens == 0)
   {
      /* TODO: This is a hack to ensure that shaders still compile when setting out of bounds tex
       * coord indices to 0.  Ideally, it shouldn't exist at all, but the exact behavior hasn't been
       * tested. */
      p->fixpoint_uv[0] = rslc_b_local(sb->b, "fixpoint_uv0", sb->i[2], pb_ivec(sb, 2, 0), false);
   }
   else
   {
      for (i = 0; i < uid_data->genMode_numtexgens; ++i)
      {
#define TEX(c_) sb_swz(sb, FIN(FIN_TEX0 + (int)i), c_)
         uint32_t uv = rslc_b_select(sb->b, sb_bin(sb, RSLC_B_EQ, TEX("z"), sb_f(sb, 0.0)),
               TEX("xy"), sb_bin(sb, RSLC_B_DIV, TEX("xy"), TEX("z")));
#undef TEX
         p->fixpoint_uv[i] = rslc_b_local(sb->b, fixpoint_names[i], sb->i[2],
               sb_con(sb, sb->i[2], 1,
                     sb_bin(sb, RSLC_B_MUL, uv,
                           sb_con(sb, sb->f[2], 1,
                                 sb_bin(sb, RSLC_B_MUL,
                                       sb_swz(sb,
                                             sb_idx(sb, pb_r(p, p->c.ps[PSU_TEXDIMS]),
                                                   sb_i(sb, (int)i)),
                                             "zw"),
                                       sb_i(sb, 128))))),
               false);
         /* TODO: S24 overflows here? */
      }
   }

   for (i = 0; i < uid_data->genMode_numindstages; ++i)
   {
      if ((uid_data->nIndirectStagesUsed & (1U << i)) != 0)
      {
         u32 texcoord, texmap;
         /* offsets with a bias on all three hold the lie of a surface, a model's bump map: a
          * pattern of the model's, not of the console's pixels */
         bool surface = true;
         u32 n;
         pixel_uid_tevindref(uid_data, i, &texcoord, &texmap);
         /* Quirk: when the tex coord is not less than the number of tex gens (i.e. the tex coord
          * does not exist), then tex coord 0 is used (though sometimes glitchy effects happen on
          * console). This affects the Mario portrait in Luigi's Mansion, where the developers
          * forgot to set the number of tex gens to 2 (bug 11462). */
         if (texcoord >= uid_data->genMode_numtexgens)
            texcoord = 0;
         for (n = 0; n < num_stages; n++)
         {
            TevStageIndirect ti;
            ti.hex = uid_data->stagehash[n].tevind;
            if (tev_indirect_is_active(ti) && ti.bt == i && ti.bias != IND_TEX_BIAS_STU)
               surface = false;
         }
         if (p->host_config->above_native && !surface)
         {
            struct rslc_var *shift = rslc_b_local(sb->b, ind_shift_names[i], sb->i[2],
                  sb_swz(sb, sb_idx(sb, pb_r(p, p->c.ps[PSU_INDTEXSCALE]), sb_i(sb, (int)(i / 2))),
                        (i & 1) ? "zw" : "xy"),
                  false);
            sb_set(sb, pb_r(p, p->tempcoord),
                  sb_bin(sb, RSLC_B_SHR,
                        sb_ind_coord(
                              sb, p->fixpoint_uv[texcoord], shift, p->c.ps[PSU_EFBSCALE], 0, i),
                        pb_r(p, shift)));
         }
         else
         {
            sb_set(sb, pb_r(p, p->tempcoord),
                  sb_bin(sb, RSLC_B_SHR, pb_r(p, p->fixpoint_uv[texcoord]),
                        sb_swz(sb,
                              sb_idx(sb, pb_r(p, p->c.ps[PSU_INDTEXSCALE]), sb_i(sb, (int)(i / 2))),
                              (i & 1) ? "zw" : "xy")));
         }
         p->iindtex[i] = rslc_b_local(sb->b, iindtex_names[i], sb->i[3],
               sb_swz(sb, pb_sample(p, texmap, pb_r(p, p->tempcoord)), "abg"), false);
      }
   }

   for (i = 0; i < num_stages; i++)
   {
      /* Build the equation for this stage */
      if (!pb_stage(p, (int)i))
         return false;
   }

   {
      /* The results of the last texenv stage are put onto the screen,
       * regardless of the used destination register */
      ColorCombiner last_cc;
      AlphaCombiner last_ac;
      last_cc.hex = uid_data->stagehash[uid_data->genMode_numtevstages].cc;
      last_ac.hex = uid_data->stagehash[uid_data->genMode_numtevstages].ac;
      if (last_cc.dest != TEV_OUTPUT_PREV)
         sb_set(sb, pb_swz(p, p->prev, "rgb"), pb_swz(p, pb_output(p, last_cc.dest), "rgb"));
      if (last_ac.dest != TEV_OUTPUT_PREV)
         sb_set(sb, pb_swz(p, p->prev, "a"), pb_swz(p, pb_output(p, last_ac.dest), "a"));
   }

   sb_set(sb, sb_mem(sb, pb_r(p, fout), FOUT_LAST_TEXTURE), pb_r(p, p->rawtextemp));
   sb_set(sb, sb_mem(sb, pb_r(p, fout), FOUT_MAIN), pb_r(p, p->prev));
#undef FIN
   return true;
}

/* (prev.a cmp alphaRef.r or .g), (false) or (true) */
static uint32_t pb_alpha_func(const struct ps_build *p, CompareMode mode, const char *ref)
{
   const struct shader_build *sb = p->sb;
   enum rslc_b_binop op;
   switch (mode)
   {
      case COMPARE_MODE_NEVER:
         return rslc_b_bool(sb->b, false);
      case COMPARE_MODE_LESS:
         op = RSLC_B_LT;
         break;
      case COMPARE_MODE_EQUAL:
         op = RSLC_B_EQ;
         break;
      case COMPARE_MODE_LEQUAL:
         op = RSLC_B_LE;
         break;
      case COMPARE_MODE_GREATER:
         op = RSLC_B_GT;
         break;
      case COMPARE_MODE_NEQUAL:
         op = RSLC_B_NE;
         break;
      case COMPARE_MODE_GEQUAL:
         op = RSLC_B_GE;
         break;
      case COMPARE_MODE_ALWAYS:
      default:
         return rslc_b_bool(sb->b, true);
   }
   return sb_bin(sb, op, pb_swz(p, p->prev, "a"), pb_swz(p, p->c.ps[PSU_ALPHA], ref));
}

/* the stage's inputs: a member of the unnamed block, or a varying */
/* intN(v...) as the text writes float literals: float4(0.0, 0.0, 0.0, 0.0) */
static uint32_t pb_fvec(const struct shader_build *sb, unsigned n, double v)
{
   uint32_t a[4];
   unsigned k;
   for (k = 0; k < n; k++)
      a[k] = sb_f(sb, v);
   return rslc_b_construct(sb->b, sb->f[n], a, n);
}

/* WriteFog */
static void pb_fog(const struct ps_build *p, struct rslc_var *rawpos, struct rslc_var *zcoord)
{
   const struct shader_build *sb = p->sb;
   const struct pixel_shader_uid_data *uid_data = p->uid_data;
   struct rslc_var *ze, *fog, *ifog;
   uint32_t e;
   if (uid_data->fog_fsel == FOG_TYPE_OFF)
      return; /* no Fog */

#define FOGF(c_) sb_swz(sb, pb_r(p, p->c.ps[PSU_FOGF]), c_)
#define FOGI(c_) sb_swz(sb, pb_r(p, p->c.ps[PSU_FOGI]), c_)
   if (uid_data->fog_proj == FOG_PROJECTION_PERSPECTIVE)
   {
      /* perspective
       * ze = A/(B - (Zs >> B_SHF)
       * TODO: Verify that we want to drop lower bits here! (currently taken over from software
       * renderer)
       *       Maybe we want to use "ze = (A << B_SHF)/((B << B_SHF) - Zs)" instead?
       *       That's equivalent, but keeps the lower bits of Zs. */
      e = sb_bin(sb, RSLC_B_DIV, sb_bin(sb, RSLC_B_MUL, FOGF("x"), sb_f(sb, 16777216.0)),
            sb_con(sb, sb->f[1], 1,
                  sb_bin(sb, RSLC_B_SUB, FOGI("y"),
                        sb_bin(sb, RSLC_B_SHR, pb_r(p, zcoord), FOGI("w")))));
   }
   else
   {
      /* orthographic
       * ze = a*Zs    (here, no B_SHF) */
      e = sb_bin(sb, RSLC_B_DIV,
            sb_bin(sb, RSLC_B_MUL, FOGF("x"), sb_con(sb, sb->f[1], 1, pb_r(p, zcoord))),
            sb_f(sb, 16777216.0));
   }
   ze = rslc_b_local(sb->b, "ze", sb->f[1], e, false);

   /* x_adjust = sqrt((x-center)^2 + k^2)/k
    * ze *= x_adjust */
   if (uid_data->fog_RangeBaseEnabled)
   {
      struct rslc_var *offset, *floatindex, *lower, *upper, *klower, *kupper, *k, *x_adjust;
      offset = rslc_b_local(sb->b, "offset", sb->f[1],
            sb_bin(sb, RSLC_B_SUB,
                  sb_bin(sb, RSLC_B_SUB,
                        sb_bin(sb, RSLC_B_MUL, sb_f(sb, 2.0),
                              sb_bin(sb, RSLC_B_DIV, pb_swz(p, rawpos, "x"), FOGF("w"))),
                        sb_f(sb, 1.0)),
                  FOGF("z")),
            false);
      floatindex = rslc_b_local(sb->b, "floatindex", sb->f[1],
            sb_call(sb, "clamp", 3,
                  sb_bin(sb, RSLC_B_SUB, sb_f(sb, 9.0),
                        sb_bin(sb, RSLC_B_MUL, sb_call(sb, "abs", 1, pb_r(p, offset)),
                              sb_f(sb, 9.0))),
                  sb_f(sb, 0.0), sb_f(sb, 9.0)),
            false);
      lower = rslc_b_local(
            sb->b, "indexlower", sb->u[1], sb_con(sb, sb->u[1], 1, pb_r(p, floatindex)), false);
      upper = rslc_b_local(sb->b, "indexupper", sb->u[1],
            sb_bin(sb, RSLC_B_ADD, pb_r(p, lower), sb_u(sb, 1u)), false);
#define FOGRANGE(v)                                                                                \
   sb_idx(sb,                                                                                      \
         sb_idx(sb, pb_r(p, p->c.ps[PSU_FOGRANGE]),                                                \
               sb_bin(sb, RSLC_B_SHR, pb_r(p, v), sb_u(sb, 2u))),                                  \
         sb_bin(sb, RSLC_B_BAND, pb_r(p, v), sb_u(sb, 3u)))
      klower = rslc_b_local(sb->b, "klower", sb->f[1], FOGRANGE(lower), false);
      kupper = rslc_b_local(sb->b, "kupper", sb->f[1], FOGRANGE(upper), false);
#undef FOGRANGE
      k = rslc_b_local(sb->b, "k", sb->f[1],
            sb_call(sb, "mix", 3, pb_r(p, klower), pb_r(p, kupper),
                  sb_call(sb, "fract", 1, pb_r(p, floatindex))),
            false);
      x_adjust = rslc_b_local(sb->b, "x_adjust", sb->f[1],
            sb_bin(sb, RSLC_B_DIV,
                  sb_call(sb, "sqrt", 1,
                        sb_bin(sb, RSLC_B_ADD,
                              sb_bin(sb, RSLC_B_MUL, pb_r(p, offset), pb_r(p, offset)),
                              sb_bin(sb, RSLC_B_MUL, pb_r(p, k), pb_r(p, k)))),
                  pb_r(p, k)),
            false);
      sb_op_set(sb, RSLC_B_MUL, pb_r(p, ze), pb_r(p, x_adjust));
   }

   fog = rslc_b_local(sb->b, "fog", sb->f[1],
         sb_call(sb, "clamp", 3, sb_bin(sb, RSLC_B_SUB, pb_r(p, ze), FOGF("y")), sb_f(sb, 0.0),
               sb_f(sb, 1.0)),
         false);
#undef FOGI
#undef FOGF

#define NEG8() sb_un(sb, RSLC_B_NEG, sb_f(sb, 8.0))
   switch (uid_data->fog_fsel)
   {
      case FOG_TYPE_EXP:
         sb_set(sb, pb_r(p, fog),
               sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0),
                     sb_call(sb, "exp2", 1, sb_bin(sb, RSLC_B_MUL, NEG8(), pb_r(p, fog)))));
         break;
      case FOG_TYPE_EXP_SQ:
         sb_set(sb, pb_r(p, fog),
               sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0),
                     sb_call(sb, "exp2", 1,
                           sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_MUL, NEG8(), pb_r(p, fog)),
                                 pb_r(p, fog)))));
         break;
      case FOG_TYPE_BACKWARDS_EXP:
         sb_set(sb, pb_r(p, fog),
               sb_call(sb, "exp2", 1,
                     sb_bin(sb, RSLC_B_MUL, NEG8(),
                           sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), pb_r(p, fog)))));
         break;
      case FOG_TYPE_BACKWARDS_EXP_SQ:
         sb_set(sb, pb_r(p, fog), sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), pb_r(p, fog)));
         sb_set(sb, pb_r(p, fog),
               sb_call(sb, "exp2", 1,
                     sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_MUL, NEG8(), pb_r(p, fog)),
                           pb_r(p, fog))));
         break;
      default:
         if (uid_data->fog_fsel != FOG_TYPE_LINEAR)
            common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Unknown Fog Type! %u", (unsigned)uid_data->fog_fsel);
         break;
   }
#undef NEG8

   {
      uint32_t x = sb_bin(sb, RSLC_B_MUL, pb_r(p, fog), sb_f(sb, 256.0));
      ifog = rslc_b_local(
            sb->b, "ifog", sb->i[1], rslc_b_call(sb->b, p->c.iround[1], &x, 1), false);
   }
   sb_set(sb, pb_swz(p, p->prev, "rgb"),
         sb_bin(sb, RSLC_B_SHR,
               sb_bin(sb, RSLC_B_ADD,
                     sb_bin(sb, RSLC_B_MUL, pb_swz(p, p->prev, "rgb"),
                           sb_bin(sb, RSLC_B_SUB, sb_i(sb, 256), pb_r(p, ifog))),
                     sb_bin(
                           sb, RSLC_B_MUL, pb_swz(p, p->c.ps[PSU_FOGCOLOR], "rgb"), pb_r(p, ifog))),
               sb_i(sb, 8)));
}

/* WriteLogicOp's modes over prev and fb_value */
static uint32_t pb_logic_op(const struct ps_build *p, u32 mode, struct rslc_var *fb)
{
   const struct shader_build *sb = p->sb;
#define PREV() pb_r(p, p->prev)
#define FB() pb_r(p, fb)
#define NOT(e) sb_un(sb, RSLC_B_BITNOT, e)
   switch (mode)
   {
      case 0: /* CLEAR */
         return pb_ivec(sb, 4, 0);
      case 1: /* AND */
         return sb_bin(sb, RSLC_B_BAND, PREV(), FB());
      case 2: /* AND_REVERSE */
         return sb_bin(sb, RSLC_B_BAND, PREV(), NOT(FB()));
      case 3: /* COPY */
         return PREV();
      case 4: /* AND_INVERTED */
         return sb_bin(sb, RSLC_B_BAND, NOT(PREV()), FB());
      case 5: /* NOOP */
         return FB();
      case 6: /* XOR */
         return sb_bin(sb, RSLC_B_BXOR, PREV(), FB());
      case 7: /* OR */
         return sb_bin(sb, RSLC_B_BOR, PREV(), FB());
      case 8: /* NOR */
         return NOT(sb_bin(sb, RSLC_B_BOR, PREV(), FB()));
      case 9: /* EQUIV */
         return NOT(sb_bin(sb, RSLC_B_BXOR, PREV(), FB()));
      case 10: /* INVERT */
         return NOT(FB());
      case 11: /* OR_REVERSE */
         return sb_bin(sb, RSLC_B_BOR, PREV(), NOT(FB()));
      case 12: /* COPY_INVERTED */
         return NOT(PREV());
      case 13: /* OR_INVERTED */
         return sb_bin(sb, RSLC_B_BOR, NOT(PREV()), FB());
      case 14: /* NAND */
         return NOT(sb_bin(sb, RSLC_B_BAND, PREV(), FB()));
      case 15: /* SET */
      default:
         return pb_ivec(sb, 4, 255);
   }
#undef NOT
#undef FB
#undef PREV
}

/* WriteBlend's factors: (rgb, alpha) of a src or dst factor */
static uint32_t pb_blend_factor(const struct ps_build *p, u32 factor, bool dst, bool alpha,
      struct rslc_var *initial, struct rslc_var *ocol0, struct rslc_var *src_color)
{
   const struct shader_build *sb = p->sb;
   const char *s3 = alpha ? "a" : "rgb";
   const char *aaa = alpha ? "a" : "aaa";
   switch (factor)
   {
      case 0: /* ZERO */
         return alpha ? sb_f(sb, 0.0) :
                        sb_con(sb, sb->f[3], 3, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0));
      case 1: /* ONE */
         return alpha ? sb_f(sb, 1.0) :
                        sb_con(sb, sb->f[3], 3, sb_i(sb, 1), sb_i(sb, 1), sb_i(sb, 1));
      case 2: /* DSTCLR / SRCCLR */
         return pb_swz(p, dst ? ocol0 : initial, s3);
      case 3: /* INVDSTCLR / INVSRCCLR */
         return sb_bin(sb, RSLC_B_SUB,
               alpha ? sb_f(sb, 1.0) :
                       sb_con(sb, sb->f[3], 3, sb_i(sb, 1), sb_i(sb, 1), sb_i(sb, 1)),
               pb_swz(p, dst ? ocol0 : initial, s3));
      case 4: /* SRCALPHA */
         return pb_swz(p, src_color, aaa);
      case 5: /* INVSRCALPHA */
         return sb_bin(sb, RSLC_B_SUB,
               alpha ? sb_f(sb, 1.0) :
                       sb_con(sb, sb->f[3], 3, sb_i(sb, 1), sb_i(sb, 1), sb_i(sb, 1)),
               pb_swz(p, src_color, aaa));
      case 6: /* DSTALPHA */
         return pb_swz(p, initial, aaa);
      case 7: /* INVDSTALPHA */
      default:
         return sb_bin(sb, RSLC_B_SUB,
               alpha ? sb_f(sb, 1.0) :
                       sb_con(sb, sb->f[3], 3, sb_i(sb, 1), sb_i(sb, 1), sb_i(sb, 1)),
               pb_swz(p, initial, aaa));
   }
}

uint32_t pi_ref(const struct ps_inputs *in, int idx)
{
   if (in->block)
      return sb_mem(in->sb, sb_ref(in->sb, in->block), (uint32_t)idx);
   return sb_ref(in->sb, in->var[idx]);
}

void pixel_inputs_build(const struct shader_build *sb, const ShaderHostConfig *host_config,
      u32 numtexgens, struct ps_inputs *in, struct vs_output_layout *plain,
      struct rslc_var **layer_in)
{
   static const char *const tex_names[8] = {
         "tex0", "tex1", "tex2", "tex3", "tex4", "tex5", "tex6", "tex7"};
   struct rslc_b_quals q;
   u32 i;

   memset(in, 0, sizeof(*in));
   in->sb = sb;
   *layer_in = NULL;
   sb_vs_output_layout(sb, numtexgens, host_config, 0, plain);
   if (host_config->backend_geometry_shaders)
   {
      struct vs_output_layout in_l;
      sb_vs_output_layout(sb, numtexgens, host_config,
            sb_interpolation_quals(host_config->msaa, host_config->ssaa), &in_l);
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_IN;
      q.location = sb_varying_location(sb, 0);
      in->block = rslc_b_io_block(
            sb->b, &q, "VertexData", NULL, in_l.types, in_l.names, NULL, in_l.quals, in_l.n, -1);
      if (host_config->stereo && !host_config->backend_gl_layer_in_fs)
      {
         rslc_b_quals_init(&q);
         q.storage = RSLC_B_ST_IN;
         q.interp = RSLC_B_INTERP_FLAT;
         *layer_in = rslc_b_declare(sb->b, &q, "layer", sb->i[1], 0);
      }
      return;
   }
   /* Let's set up attributes */
   {
      u32 counter = 0;
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_IN;
      q.quals = sb_interpolation_quals(host_config->msaa, host_config->ssaa);
#define PS_VARYING(idx, name, type)                                                                \
   do                                                                                              \
   {                                                                                               \
      q.location = sb_varying_location(sb, counter++);                                             \
      in->var[idx] = rslc_b_declare(sb->b, &q, name, type, 0);                                     \
   } while (0)
      PS_VARYING(plain->colors_0, "colors_0", sb->f[4]);
      PS_VARYING(plain->colors_1, "colors_1", sb->f[4]);
      for (i = 0; i < numtexgens; ++i)
         PS_VARYING(plain->tex0 + (int)i, tex_names[i], sb->f[3]);
      if (!host_config->fast_depth_calc)
         PS_VARYING(plain->clipPos, "clipPos", sb->f[4]);
      if (host_config->per_pixel_lighting)
      {
         PS_VARYING(plain->Normal, "Normal", sb->f[3]);
         PS_VARYING(plain->WorldPos, "WorldPos", sb->f[3]);
      }
#undef PS_VARYING
   }
}

bool pixel_shader_build(struct shader_build *sb, const void *arg)
{
   const struct pixel_shader_args *a = (const struct pixel_shader_args *)arg;
   const ShaderHostConfig *const host_config = a->host_config;
   const struct pixel_shader_uid_data *uid_data = a->uid_data;
   const bool per_pixel_lighting = host_config->per_pixel_lighting;
   const bool stereo = host_config->stereo;
   struct ps_build p;
   struct ps_inputs in;
   struct vs_output_layout plain;
   struct rslc_b_quals q;
   struct rslc_func *lighting[NUM_XF_COLOR_CHANNELS] = {NULL, NULL};
   const struct rslc_type *fin_t, *fout_t, *out_t;
   struct rslc_func *emulated, *process, *fmain;
   struct rslc_var *ocol0 = NULL, *ocol1 = NULL, *real_ocol0 = NULL, *in_ocol0 = NULL;
   struct rslc_var *layer_in = NULL, *rawpos, *initial = NULL, *fin, *fout, *zcoord;
   struct rslc_var *omv = NULL;
   bool use_framebuffer_fetch, use_dual_source, skip_ztexture, early_ztest;
   uint32_t args[2];
   u32 i;

   memset(&p, 0, sizeof(p));
   p.sb = sb;
   p.uid_data = uid_data;
   p.host_config = host_config;
   p.api_type = a->api_type;

   /* Stuff that is shared between ubershaders and pixelgen. */
   sb_bitfield_functions(sb, host_config, &p.bitfield);
   pixel_common_functions_build(sb, host_config, uid_data->bounding_box, &p.bitfield, &p.c);

   if (uid_data->ztest == EMULATED_Z_FORCED_EARLY)
   {
      /* Zcomploc (aka early_ztest) is a way to control whether depth test is done before or after
       * texturing and alpha test. early_fragment_tests forces the driver to do z and stencil tests
       * early, with discard causing the shader to exit with only the depth buffer updated; OpenGL
       * contexts without it say so with conservative depth's depth_unchanged instead. */
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_IN;
      q.early_fragment_tests = true;
      rslc_b_layout(sb->b, &q);
   }

   use_framebuffer_fetch = uid_data->blend_enable || uid_data->logic_op_enable
         || uid_data->ztest == EMULATED_Z_EARLY_WITH_FB_FETCH;
   out_t = uid_data->uint_output ? sb->u[4] : sb->f[4];
   rslc_b_quals_init(&q);
   q.storage = RSLC_B_ST_OUT;
   q.location = sb_output_location(sb, 0);
#ifdef __APPLE__
   /* Framebuffer fetch is only supported by Metal, so ensure that we're running Vulkan (MoltenVK)
    * if we want to use it. */
   if (a->api_type == API_TYPE_VULKAN || a->api_type == API_TYPE_METAL)
   {
      out_t = sb->f[4];
      if (!uid_data->no_dual_src)
      {
         q.index = 0;
         if (use_framebuffer_fetch)
            real_ocol0 = rslc_b_declare(sb->b, &q, "real_ocol0", out_t, 0);
         else
            ocol0 = rslc_b_declare(sb->b, &q, "ocol0", out_t, 0);
         q.index = 1;
         ocol1 = rslc_b_declare(sb->b, &q, "ocol1", out_t, 0);
      }
      else if (use_framebuffer_fetch)
      {
         real_ocol0 = rslc_b_declare(sb->b, &q, "real_ocol0", out_t, 0);
      }
      else
      {
         ocol0 = rslc_b_declare(sb->b, &q, "ocol0", out_t, 0);
      }
   }
   else
#endif
   {
      if (use_framebuffer_fetch)
      {
         real_ocol0 = rslc_b_declare(sb->b, &q, "real_ocol0", sb->f[4], 0);
      }
      else
      {
         q.index = 0;
         ocol0 = rslc_b_declare(sb->b, &q, "ocol0", out_t, 0);
      }
      if (!uid_data->no_dual_src)
      {
         q.index = 1;
         ocol1 = rslc_b_declare(sb->b, &q, "ocol1", out_t, 0);
      }
   }
   if (use_framebuffer_fetch)
   {
      /* The colour attachment's value on entry: Metal's framebuffer fetch, or an OpenGL context's
       * framebuffer fetch extension */
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_UNIFORM;
      q.input_attachment = 0;
      if (sb->api != SHADER_BUILD_OPENGL)
      {
         q.set = 0;
         q.binding = 0;
      }
      in_ocol0 = rslc_b_declare(sb->b, &q, "in_ocol0",
            rslc_b_sampler_type(sb->b, RSLC_B_SUBPASS_INPUT, RSLC_BASE_FLOAT), 0);
   }

   pixel_inputs_build(sb, host_config, uid_data->genMode_numtexgens, &in, &plain, &layer_in);

   /* The motion vector, the second target's: not where the first blends with a second source,
    * which only writes the first (the pipeline does not write motion for blended draws anyway) */
   if (host_config->motion_vectors && uid_data->no_dual_src && sb->api != SHADER_BUILD_OPENGL)
   {
      rslc_b_quals_init(&q);
      q.storage = RSLC_B_ST_OUT;
      q.location = sb_output_location(sb, 1);
      q.index = 0;
      omv = rslc_b_declare(sb->b, &q, "omv", sb->f[2], 0);
   }

   if (per_pixel_lighting)
      lighting_functions_build(
            sb, &uid_data->lighting, p.c.vs[SU_MATERIALS], p.c.vs[SU_LIGHTS], lighting);

   {
      static const char *const fin_names[13] = {"color_0", "color_1", "layer", "normal", "position",
            "tex0", "tex1", "tex2", "tex3", "tex4", "tex5", "tex6", "tex7"};
      static const char *const fout_names[2] = {"main", "last_texture"};
      static const char *const param_names[2] = {"frag_input", "frag_output"};
      static const unsigned dirs[2] = {RSLC_B_IN, RSLC_B_OUT};
      const struct rslc_type *types[13];
      types[0] = types[1] = sb->f[4];
      types[2] = sb->i[1];
      for (i = 3; i < 13; i++)
         types[i] = sb->f[3];
      fin_t = rslc_b_struct(sb->b, "DolphinFragmentInput", types, fin_names, 13);
      types[0] = types[1] = sb->i[4];
      fout_t = rslc_b_struct(sb->b, "DolphinFragmentOutput", types, fout_names, 2);

      types[0] = fin_t;
      types[1] = fout_t;
      emulated = rslc_b_func(
            sb->b, "dolphin_process_emulated_fragment", sb->v, 2, types, dirs, param_names);
      rslc_b_func_begin(sb->b, emulated);
      if (!pb_fragment_body(&p, rslc_b_param(emulated, 0), rslc_b_param(emulated, 1), lighting))
         return false;
      rslc_b_func_end(sb->b);

      process = rslc_b_func(sb->b, "process_fragment", sb->v, 2, types, dirs, param_names);
      rslc_b_func_begin(sb->b, process);
      args[0] = sb_ref(sb, rslc_b_param(process, 0));
      args[1] = sb_ref(sb, rslc_b_param(process, 1));
      sb_do(sb, rslc_b_call(sb->b, emulated, args, 2));
      rslc_b_func_end(sb->b);
   }

   fmain = rslc_b_func(sb->b, "main", sb->v, 0, NULL, NULL, NULL);
   rslc_b_func_begin(sb->b, fmain);
   rawpos = rslc_b_local(sb->b, "rawpos", sb->f[4], sb_bi(sb, "gl_FragCoord"), false);

   if (omv)
   {
      /* where the surface was, less where it is, in pixels (the vertex shader scaled both) */
#define MVPOS(m, c) sb_swz(sb, pi_ref(&in, plain.m), c)
      sb_set(sb, sb_ref(sb, omv),
            sb_bin(sb, RSLC_B_SUB, sb_bin(sb, RSLC_B_DIV, MVPOS(mvPrev, "xy"), MVPOS(mvPrev, "w")),
                  sb_bin(sb, RSLC_B_DIV, MVPOS(mvCur, "xy"), MVPOS(mvCur, "w"))));
#undef MVPOS
   }

   if (use_framebuffer_fetch)
   {
      /* Store off a copy of the initial framebuffer value. */
      initial = rslc_b_local(sb->b, "initial_ocol0", sb->f[4],
            sb_call(sb, "subpassLoad", 1, sb_ref(sb, in_ocol0)), false);
      /* QComm's Adreno driver doesn't seem to like using the framebuffer_fetch value as an
       * intermediate value with multiple reads & modifications, so we pull out the "real" output
       * value above and use a temporary for calculations, then set the output value once at the
       * end of the shader. */
      ocol0 = rslc_b_local(sb->b, "ocol0", sb->f[4], 0, false);
   }
   if (uid_data->blend_enable)
      ocol1 = rslc_b_local(sb->b, "ocol1", sb->f[4], 0, false);

   if (host_config->backend_geometry_shaders && stereo)
   {
      if (host_config->backend_gl_layer_in_fs)
         layer_in = rslc_b_local(sb->b, "layer", sb->i[1], sb_bi(sb, "gl_Layer"), false);
   }
   else
   {
      layer_in = rslc_b_local(sb->b, "layer", sb->i[1], sb_i(sb, 0), false);
   }

   fin = rslc_b_local(sb->b, "frag_input", fin_t, 0, false);
#define FI(k) sb_mem(sb, sb_ref(sb, fin), (uint32_t)k)
   sb_set(sb, FI(FIN_COLOR_0), pi_ref(&in, plain.colors_0));
   sb_set(sb, FI(FIN_COLOR_1), pi_ref(&in, plain.colors_1));
   sb_set(sb, FI(FIN_LAYER), sb_ref(sb, layer_in));
   if (per_pixel_lighting)
   {
      sb_set(sb, FI(FIN_NORMAL), sb_call(sb, "normalize", 1, pi_ref(&in, plain.Normal)));
      sb_set(sb, FI(FIN_POSITION), pi_ref(&in, plain.WorldPos));
   }
   else
   {
      sb_set(sb, FI(FIN_NORMAL), sb_con(sb, sb->f[3], 3, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0)));
      sb_set(sb, FI(FIN_POSITION), sb_con(sb, sb->f[3], 3, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0)));
   }
   for (i = 0; i < uid_data->genMode_numtexgens; i++)
      sb_set(sb, FI(FIN_TEX0 + (int)i), pi_ref(&in, plain.tex0 + (int)i));
   /* Initialize other texture coordinates that are unused */
   for (i = uid_data->genMode_numtexgens; i < 8; i++)
      sb_set(sb, FI(FIN_TEX0 + (int)i),
            sb_con(sb, sb->f[3], 3, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0)));
#undef FI

   fout = rslc_b_local(sb->b, "frag_output", fout_t, 0, false);
   args[0] = sb_ref(sb, fin);
   args[1] = sb_ref(sb, fout);
   sb_do(sb, rslc_b_call(sb->b, process, args, 2));
   p.prev = rslc_b_local(sb->b, "prev", sb->i[4],
         sb_bin(sb, RSLC_B_BAND, sb_mem(sb, sb_ref(sb, fout), FOUT_MAIN), sb_i(sb, 255)), false);

   use_dual_source = !uid_data->no_dual_src || uid_data->blend_enable;
   /* NOTE: Fragment may not be discarded if alpha test always fails and early depth test is enabled
    * (in this case we need to write a depth value if depth test passes regardless of the alpha
    * testing result) */
   if (uid_data->Pretest == ALPHA_TEST_UNDETERMINED
         || (uid_data->Pretest == ALPHA_TEST_FAIL && uid_data->ztest == EMULATED_Z_LATE))
   {
      static const enum rslc_b_binop logic[4] = {RSLC_B_AND, RSLC_B_OR, RSLC_B_NE, RSLC_B_EQ};
      uint32_t cond, then_s;
      cond = sb_bin(sb, logic[uid_data->alpha_test_logic],
            pb_alpha_func(&p, uid_data->alpha_test_comp0, "r"),
            pb_alpha_func(&p, uid_data->alpha_test_comp1, "g"));
      if (driver_has_bug(DRIVER_BUG_BROKEN_NEGATED_BOOLEAN))
         cond = sb_bin(sb, RSLC_B_EQ, cond, rslc_b_bool(sb->b, false));
      else
         cond = sb_un(sb, RSLC_B_NOT, cond);
      rslc_b_begin_block(sb->b);
      if (uid_data->uint_output)
         sb_set(sb, sb_ref(sb, ocol0),
               sb_con(sb, sb->u[4], 4, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0)));
      else
         sb_set(sb, sb_ref(sb, ocol0), pb_fvec(sb, 4, 0.0));
      if (use_dual_source)
      {
         if (uid_data->uint_output)
            sb_set(sb, sb_ref(sb, ocol1),
                  sb_con(sb, sb->u[4], 4, sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0), sb_i(sb, 0)));
         else
            sb_set(sb, sb_ref(sb, ocol1), pb_fvec(sb, 4, 0.0));
      }
      if (uid_data->per_pixel_depth)
         sb_set(sb, sb_bi(sb, "gl_FragDepth"),
               sb_f(sb, !g_backend_info.bSupportsReversedDepthRange ? 0.0 : 1.0));

      /* ZCOMPLOC HACK: */
      if (uid_data->ztest != EMULATED_Z_EARLY_WITH_Z_COMPLOC_HACK)
      {
#ifdef __APPLE__
         if (uid_data->ztest == EMULATED_Z_EARLY_WITH_FB_FETCH)
         {
            /* Instead of using discard, fetch the framebuffer's color value and use it as the
             * output for this fragment. */
            sb_set(sb, sb_ref(sb, use_dual_source ? real_ocol0 : ocol0),
                  sb_con(sb, sb->f[4], 2, sb_swz(sb, sb_ref(sb, initial), "xyz"), sb_f(sb, 1.0)));
            rslc_b_stmt(sb->b, rslc_b_return(sb->b, 0));
         }
         else
#endif
         {
            rslc_b_stmt(sb->b, rslc_b_discard(sb->b));
            if (a->api_type == API_TYPE_D3D)
               rslc_b_stmt(sb->b, rslc_b_return(sb->b, 0));
         }
      }
      then_s = rslc_b_end_block(sb->b);
      rslc_b_stmt(sb->b, rslc_b_if(sb->b, cond, then_s, 0));
   }

   /* Hardware testing indicates that an alpha of 1 can pass an alpha test,
    * but doesn't do anything in blending */
   rslc_b_stmt(sb->b,
         rslc_b_if(sb->b, sb_bin(sb, RSLC_B_EQ, pb_swz(&p, p.prev, "a"), sb_i(sb, 1)),
               pc_set_stmt(sb, pb_swz(&p, p.prev, "a"), sb_i(sb, 0)), 0));

#define PSU(k) sb_ref(sb, p.c.ps[k])
   if (uid_data->zfreeze)
   {
      struct rslc_var *screenpos = rslc_b_local(sb->b, "screenpos", sb->f[2],
            sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, rawpos), "xy"),
                  sb_swz(sb, PSU(PSU_EFBSCALE), "xy")),
            false);
      /* Opengl has reversed vertical screenspace coordinates */
      if (a->api_type == API_TYPE_OPENGL)
         sb_set(sb, sb_swz(sb, sb_ref(sb, screenpos), "y"),
               sb_bin(sb, RSLC_B_SUB, sb_f(sb, GFX_NATIVE_EFB_HEIGHT),
                     sb_swz(sb, sb_ref(sb, screenpos), "y")));
      zcoord = rslc_b_local(sb->b, "zCoord", sb->i[1],
            sb_con(sb, sb->i[1], 1,
                  sb_bin(sb, RSLC_B_ADD,
                        sb_bin(sb, RSLC_B_ADD, sb_swz(sb, PSU(PSU_ZSLOPE), "z"),
                              sb_bin(sb, RSLC_B_MUL, sb_swz(sb, PSU(PSU_ZSLOPE), "x"),
                                    sb_swz(sb, sb_ref(sb, screenpos), "x"))),
                        sb_bin(sb, RSLC_B_MUL, sb_swz(sb, PSU(PSU_ZSLOPE), "y"),
                              sb_swz(sb, sb_ref(sb, screenpos), "y")))),
            false);
   }
   else if (!host_config->fast_depth_calc)
   {
      /* FastDepth means to trust the depth generated in perspective division.
       * It should be correct, but it seems not to be as accurate as required. TODO: Find out why!
       * For disabled FastDepth we just calculate the depth value again.
       * The performance impact of this additional calculation doesn't matter, but it prevents
       * the host GPU driver from performing any early depth test optimizations.
       * the screen space depth value = far z + (clip z / clip w) * z range */
#define ZBIAS1(c_) sb_swz(sb, sb_idx(sb, PSU(PSU_ZBIAS), sb_i(sb, 1)), c_)
      zcoord = rslc_b_local(sb->b, "zCoord", sb->i[1],
            sb_bin(sb, RSLC_B_ADD, ZBIAS1("x"),
                  sb_con(sb, sb->i[1], 1,
                        sb_bin(sb, RSLC_B_MUL,
                              sb_bin(sb, RSLC_B_DIV, sb_swz(sb, pi_ref(&in, plain.clipPos), "z"),
                                    sb_swz(sb, pi_ref(&in, plain.clipPos), "w")),
                              sb_con(sb, sb->f[1], 1, ZBIAS1("y"))))),
            false);
#undef ZBIAS1
   }
   else
   {
      uint32_t z = sb_swz(sb, sb_ref(sb, rawpos), "z");
      if (!host_config->backend_reversed_depth_range)
         z = sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), z);
      zcoord = rslc_b_local(sb->b, "zCoord", sb->i[1],
            sb_con(sb, sb->i[1], 1, sb_bin(sb, RSLC_B_MUL, z, sb_f(sb, 16777216.0))), false);
   }
   sb_set(sb, sb_ref(sb, zcoord),
         sb_call(sb, "clamp", 3, sb_ref(sb, zcoord), sb_i(sb, 0), sb_i(sb, 0xFFFFFF)));

   /* depth texture can safely be ignored if the result won't be written to the depth buffer
    * (early_ztest) and isn't used for fog either */
   skip_ztexture = !uid_data->per_pixel_depth && uid_data->fog_fsel == FOG_TYPE_OFF;

   /* depth = 1.0 - float(zCoord) / 16777216.0, or float(zCoord) / 16777216.0 */
#define PS_WRITE_DEPTH()                                                                           \
   do                                                                                              \
   {                                                                                               \
      uint32_t d = sb_bin(                                                                         \
            sb, RSLC_B_DIV, sb_con(sb, sb->f[1], 1, sb_ref(sb, zcoord)), sb_f(sb, 16777216.0));    \
      if (!host_config->backend_reversed_depth_range)                                              \
         d = sb_bin(sb, RSLC_B_SUB, sb_f(sb, 1.0), d);                                             \
      sb_set(sb, sb_bi(sb, "gl_FragDepth"), d);                                                    \
   } while (0)
   /* Note: z-textures are not written to depth buffer if early depth test is used */
   early_ztest = uid_data->ztest == EMULATED_Z_EARLY
         || uid_data->ztest == EMULATED_Z_EARLY_WITH_FB_FETCH
         || uid_data->ztest == EMULATED_Z_EARLY_WITH_Z_COMPLOC_HACK;
   if (uid_data->per_pixel_depth && early_ztest)
      PS_WRITE_DEPTH();

   /* Note: depth texture output is only written to depth buffer if late depth test is used
    * theoretical final depth value is used for fog calculation, though, so we have to emulate
    * ztextures anyway */
   if (uid_data->ztex_op != ZTEX_OP_DISABLED && !skip_ztexture)
   {
      /* use the texture input of the last texture stage, hopefully this has been read and
       * is in correct format... */
      uint32_t dot[2], e;
      dot[0] = sb_swz(sb, sb_idx(sb, PSU(PSU_ZBIAS), sb_i(sb, 0)), "xyzw");
      dot[1] = sb_swz(sb, sb_mem(sb, sb_ref(sb, fout), FOUT_LAST_TEXTURE), "xyzw");
      e = sb_bin(sb, RSLC_B_ADD, rslc_b_call(sb->b, p.c.idot4, dot, 2),
            sb_swz(sb, sb_idx(sb, PSU(PSU_ZBIAS), sb_i(sb, 1)), "w"));
      if (uid_data->ztex_op == ZTEX_OP_ADD)
         e = sb_bin(sb, RSLC_B_ADD, e, sb_ref(sb, zcoord));
      sb_set(sb, sb_ref(sb, zcoord), e);
      sb_set(sb, sb_ref(sb, zcoord),
            sb_bin(sb, RSLC_B_BAND, sb_ref(sb, zcoord), sb_i(sb, 0xFFFFFF)));
   }

   if (uid_data->per_pixel_depth && uid_data->ztest == EMULATED_Z_LATE)
      PS_WRITE_DEPTH();
#undef PS_WRITE_DEPTH

   /* No dithering for RGB8 mode */
   if (uid_data->dither)
   {
      /* Flipper uses a standard 2x2 Bayer Matrix for 6 bit dithering */
      struct rslc_var *dither = rslc_b_local(sb->b, "dither", sb->i[2],
            sb_bin(sb, RSLC_B_BAND, sb_con(sb, sb->i[2], 1, sb_swz(sb, sb_ref(sb, rawpos), "xy")),
                  sb_i(sb, 1)),
            false);
      sb_set(sb, pb_swz(&p, p.prev, "rgb"),
            sb_bin(sb, RSLC_B_ADD,
                  sb_bin(sb, RSLC_B_ADD,
                        sb_bin(sb, RSLC_B_SUB, pb_swz(&p, p.prev, "rgb"),
                              sb_bin(sb, RSLC_B_SHR, pb_swz(&p, p.prev, "rgb"), sb_i(sb, 6))),
                        sb_bin(sb, RSLC_B_MUL,
                              sb_bin(sb, RSLC_B_BXOR, sb_swz(sb, sb_ref(sb, dither), "x"),
                                    sb_swz(sb, sb_ref(sb, dither), "y")),
                              sb_i(sb, 2))),
                  sb_swz(sb, sb_ref(sb, dither), "y")));
   }

   pb_fog(&p, rawpos, zcoord);

   if (uid_data->logic_op_enable)
   {
      uint32_t x = sb_bin(sb, RSLC_B_MUL, sb_ref(sb, initial), sb_f(sb, 255.0));
      struct rslc_var *fb = rslc_b_local(
            sb->b, "fb_value", sb->i[4], rslc_b_call(sb->b, p.c.iround[4], &x, 1), false);
      sb_set(sb, sb_ref(sb, p.prev),
            sb_bin(sb, RSLC_B_BAND, pb_logic_op(&p, uid_data->logic_op_mode, fb), sb_i(sb, 0xff)));
   }
   else if (uid_data->emulate_logic_op_with_blend)
   {
      switch ((LogicOp)uid_data->logic_op_mode)
      {
         case LOGIC_OP_CLEAR:
         case LOGIC_OP_NOOP:
            sb_set(sb, sb_ref(sb, p.prev), pb_ivec(sb, 4, 0));
            break;
         case LOGIC_OP_COPY:
            /* Do nothing! */
            break;
         case LOGIC_OP_COPY_INVERTED:
            sb_op_set(sb, RSLC_B_BXOR, sb_ref(sb, p.prev), sb_i(sb, 255));
            break;
         case LOGIC_OP_SET:
         case LOGIC_OP_INVERT: /* In cooperation with blend */
            sb_set(sb, sb_ref(sb, p.prev), pb_ivec(sb, 4, 255));
            break;
         default:
            break;
      }
   }

   /* Write the color and alpha values to the framebuffer
    * If using shader blend, we still use the separate alpha
    * Some backends require the shader outputs be uint when writing to a uint render target for
    * logic op. */
   if (uid_data->uint_output)
   {
      uint32_t e = sb_ref(sb, p.prev);
      if (uid_data->rgba6_format)
         e = sb_bin(sb, RSLC_B_BAND, e, sb_i(sb, 0xFC));
      sb_set(sb, sb_ref(sb, ocol0), sb_con(sb, sb->u[4], 1, e));
   }
   else
   {
      if (uid_data->rgba6_format)
         sb_set(sb, sb_swz(sb, sb_ref(sb, ocol0), "rgb"),
               sb_bin(sb, RSLC_B_DIV,
                     sb_con(sb, sb->f[3], 1,
                           sb_bin(sb, RSLC_B_SHR, pb_swz(&p, p.prev, "rgb"), sb_i(sb, 2))),
                     sb_f(sb, 63.0)));
      else
         sb_set(sb, sb_swz(sb, sb_ref(sb, ocol0), "rgb"),
               sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[3], 1, pb_swz(&p, p.prev, "rgb")),
                     sb_f(sb, 255.0)));

      /* Colors will be blended against the 8-bit alpha from ocol1 and
       * the 6-bit alpha from ocol0 will be written to the framebuffer */
      {
         uint32_t al = uid_data->useDstAlpha ? sb_swz(sb, PSU(PSU_ALPHA), "a") :
                                               pb_swz(&p, p.prev, "a");
         sb_set(sb, sb_swz(sb, sb_ref(sb, ocol0), "a"),
               sb_bin(sb, RSLC_B_DIV,
                     sb_con(sb, sb->f[1], 1, sb_bin(sb, RSLC_B_SHR, al, sb_i(sb, 2))),
                     sb_f(sb, 63.0)));
      }
      /* Use dual-source color blending to perform dst alpha in a single pass */
      if (use_dual_source)
         sb_set(sb, sb_ref(sb, ocol1),
               sb_con(sb, sb->f[4], 4, sb_f(sb, 0.0), sb_f(sb, 0.0), sb_f(sb, 0.0),
                     sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[1], 1, pb_swz(&p, p.prev, "a")),
                           sb_f(sb, 255.0))));
   }
#undef PSU

   if (uid_data->blend_enable)
   {
      struct rslc_var *src_color, *blend_src, *blend_dst, *blend_result;
      const enum rslc_b_binop rgb_op = uid_data->blend_subtract ? RSLC_B_SUB : RSLC_B_ADD;
      const enum rslc_b_binop a_op = uid_data->blend_subtract_alpha ? RSLC_B_SUB : RSLC_B_ADD;
      src_color = rslc_b_local(
            sb->b, "src_color", sb->f[4], sb_ref(sb, uid_data->useDstAlpha ? ocol1 : ocol0), false);
      blend_src = rslc_b_local(sb->b, "blend_src", sb->f[4], 0, false);
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_src), "rgb"),
            pb_blend_factor(
                  &p, uid_data->blend_src_factor, false, false, initial, ocol0, src_color));
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_src), "a"),
            pb_blend_factor(
                  &p, uid_data->blend_src_factor_alpha, false, true, initial, ocol0, src_color));
      blend_dst = rslc_b_local(sb->b, "blend_dst", sb->f[4], 0, false);
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_dst), "rgb"),
            pb_blend_factor(
                  &p, uid_data->blend_dst_factor, true, false, initial, ocol0, src_color));
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_dst), "a"),
            pb_blend_factor(
                  &p, uid_data->blend_dst_factor_alpha, true, true, initial, ocol0, src_color));
      blend_result = rslc_b_local(sb->b, "blend_result", sb->f[4], 0, false);
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_result), "rgb"),
            sb_bin(sb, rgb_op,
                  sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, initial), "rgb"),
                        sb_swz(sb, sb_ref(sb, blend_dst), "rgb")),
                  sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, ocol0), "rgb"),
                        sb_swz(sb, sb_ref(sb, blend_src), "rgb"))));
      sb_set(sb, sb_swz(sb, sb_ref(sb, blend_result), "a"),
            sb_bin(sb, a_op,
                  sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, initial), "a"),
                        sb_swz(sb, sb_ref(sb, blend_dst), "a")),
                  sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_ref(sb, ocol0), "a"),
                        sb_swz(sb, sb_ref(sb, blend_src), "a"))));
      sb_set(sb, sb_ref(sb, real_ocol0), sb_ref(sb, blend_result));
   }
   else if (use_framebuffer_fetch)
   {
      sb_set(sb, sb_ref(sb, real_ocol0), sb_ref(sb, ocol0));
   }

   if (uid_data->bounding_box)
   {
      uint32_t x = sb_swz(sb, sb_ref(sb, rawpos), "xy");
      sb_do(sb, rslc_b_call(sb->b, p.c.update_bounding_box, &x, 1));
   }
   return rslc_b_func_end(sb->b);
}
