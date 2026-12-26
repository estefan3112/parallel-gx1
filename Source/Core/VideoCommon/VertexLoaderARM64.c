/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VertexLoader.h"

#include "Common/Arm64Emitter.h"
#include "Common/JitRegister.h"
#include "Common/MemoryUtil.h"
#include "VideoCommon/VertexLoaderManager.h"

/* All registers but these three are the caller's to save: R9 to R17, and the vector ones but
 * v8 to v15. */
#define SRC_REG       ARM64_REG_X0
#define DST_REG       ARM64_REG_X1
/* The count, then the vertices after this one: from count - 1 down to 0 */
#define REMAINING_REG ARM64_REG_W2
#define SCALE_REG     ARM64_REG_X9
#define ARRAYBASE_REG ARM64_REG_X10
#define STRIDE_REG    ARM64_REG_X11
#define SAVED_COUNT   ARM64_REG_W12
#define SCRATCH3_REG  ARM64_REG_W14
#define SCRATCH2_REG  ARM64_REG_W15
#define SCRATCH1_REG  ARM64_REG_W16
#define SKIPPED_REG   ARM64_REG_W17

#define SCRATCH2_X common_arm64_encode_reg_to_64(SCRATCH2_REG)
#define SCRATCH1_X common_arm64_encode_reg_to_64(SCRATCH1_REG)

/* The loaders' code, one behind another in blocks made as the last fills up. Few games need a
 * second. */
#define CODE_BLOCK_SIZE (256 * 1024)
#define CODE_BLOCKS     16
/* more than any loader takes */
#define CODE_MAX 4096

typedef struct loader_gen
{
   arm64_emitter_t *emit;
   vertex_loader_t *loader;
   u32 src_ofs;
   u32 dst_ofs;
   arm64_fixup_branch_t skip_vertex;
} loader_gen_t;

/* The code has the addresses in it */
const void *const vertex_loader_code_base = NULL;

static arm64_code_block_t s_code[CODE_BLOCKS];
static u32 s_num_code;

/* 1 / 2^n */
#define SCALE(n) 1.0f / (1u << (n))
#define SCALE4(n) SCALE(n), SCALE((n) + 1), SCALE((n) + 2), SCALE((n) + 3)
static const float s_scale[32] = {
      SCALE4(0), SCALE4(4), SCALE4(8), SCALE4(12), SCALE4(16), SCALE4(20), SCALE4(24), SCALE4(28)};

/* Where a component is, as a register and an offset from it: next in the vertex, or in its array
 * by the index next in the vertex, then in SCRATCH1_REG */
static void gen_address(loader_gen_t *gen, u32 array, VertexComponentFormat attribute,
      ARM64Reg *reg, u32 *offset)
{
   arm64_emitter_t *const e = gen->emit;
   if (!vertex_component_is_indexed(attribute))
   {
      *reg    = SRC_REG;
      *offset = gen->src_ofs;
      return;
   }

   if (attribute == VERTEX_COMPONENT_FORMAT_INDEX8)
   {
      common_arm64_ldurb(e, SCRATCH1_REG, SRC_REG, gen->src_ofs);
      gen->src_ofs += 1;
   }
   else
   {
      common_arm64_ldurh(e, SCRATCH1_REG, SRC_REG, gen->src_ofs);
      gen->src_ofs += 2;
      common_arm64_rev16(e, SCRATCH1_REG, SCRATCH1_REG);
   }

   if (array == CP_ARRAY_POSITION)
   {
      const u32 all_ones = attribute == VERTEX_COMPONENT_FORMAT_INDEX8 ? 0xFF : 0xFFFF;
      common_arm64_eor_imm(
            e, SCRATCH2_REG, SCRATCH1_REG, common_arm64_logical_imm(all_ones, ARM64_GPR_B32));
      gen->skip_vertex = common_arm64_cbz(e, SCRATCH2_REG);
   }

   common_arm64_ldr(e, ARM64_INDEX_UNSIGNED, SCRATCH2_REG, STRIDE_REG, array * 4);
   common_arm64_mul(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG);
   common_arm64_ldr(e, ARM64_INDEX_UNSIGNED, SCRATCH2_X, ARRAYBASE_REG, array * 8);
   common_arm64_add(e, SCRATCH1_X, SCRATCH1_X, SCRATCH2_X);
   *reg    = SCRATCH1_X;
   *offset = 0;
}

/* The last vertices' positions, and the last one's vectors, are kept for what comes after the
 * draw. With 4 floats each, as they are stored. */
static void gen_cache(loader_gen_t *gen, const struct gfx_attribute *native, ARM64Reg coords)
{
   const struct gfx_vertex_decl *const decl = &gen->loader->native_vtx_decl;
   arm64_emitter_t *const e                 = gen->emit;
   arm64_fixup_branch_t dont_store;

   if (native == &decl->position)
   {
      common_arm64_cmp_imm(e, REMAINING_REG, 3, false);
      dont_store = common_arm64_b_cc(e, CC_GE);
      common_arm64_movp2r(e, SCRATCH2_X, vlm_position_cache);
      common_arm64_fp_str_reg(
            e, 128, coords, SCRATCH2_X, common_arm64_arith_option(REMAINING_REG, true));
      common_arm64_set_jump_target(e, dont_store);
   }
   else if (native >= &decl->normals[0] && native <= &decl->normals[2])
   {
      const float *const cache = native == &decl->normals[0] ? vlm_normal_cache :
                                 native == &decl->normals[1] ? vlm_tangent_cache :
                                                               vlm_binormal_cache;
      dont_store = common_arm64_cbnz(e, REMAINING_REG);
      common_arm64_movp2r(e, SCRATCH2_X, cache);
      common_arm64_fp_str(e, 128, ARM64_INDEX_UNSIGNED, coords, SCRATCH2_X, 0);
      common_arm64_set_jump_target(e, dont_store);
   }
}

/* @count_in values at @offset from @reg, scaled by 1 / 2^@exponent, to @count_out floats of
 * @native */
static void gen_values(loader_gen_t *gen, VertexComponentFormat attribute, ComponentFormat format,
      int count_in, int count_out, u32 exponent, struct gfx_attribute *native, ARM64Reg reg,
      u32 offset)
{
   arm64_emitter_t *const e = gen->emit;
   const ARM64Reg coords    = count_in == 3 ? ARM64_REG_Q31 : ARM64_REG_D31;
   const ARM64Reg scale     = count_in == 3 ? ARM64_REG_Q30 : ARM64_REG_D30;
   const ARM64Reg low       = common_arm64_encode_reg_to_double(coords);
   const int load_bytes     = component_format_size(format) * count_in;
   int load_bits            = 8;

   while (load_bits < load_bytes * 8)
      load_bits *= 2;
   common_arm64_fp_ldur(e, load_bits, coords, reg, offset);

   switch (format)
   {
   case COMPONENT_FORMAT_UBYTE:
      common_arm64_fp_uxtl(e, 8, low, low);
      common_arm64_fp_uxtl(e, 16, low, low);
      break;
   case COMPONENT_FORMAT_BYTE:
      common_arm64_fp_sxtl(e, 8, low, low);
      common_arm64_fp_sxtl(e, 16, low, low);
      break;
   case COMPONENT_FORMAT_USHORT:
      common_arm64_fp_rev16(e, 8, low, low);
      common_arm64_fp_uxtl(e, 16, low, low);
      break;
   case COMPONENT_FORMAT_SHORT:
      common_arm64_fp_rev16(e, 8, low, low);
      common_arm64_fp_sxtl(e, 16, low, low);
      break;
   default:
      common_arm64_fp_rev32(e, 8, coords, coords);
      break;
   }
   if (format < COMPONENT_FORMAT_FLOAT)
   {
      common_arm64_fp_scvtf_v(e, 32, coords, coords);
      if (exponent)
      {
         common_arm64_fp_ldr(e, 32, ARM64_INDEX_UNSIGNED, scale, SCALE_REG, exponent * 4);
         common_arm64_fp_fmul_v_elem(e, 32, coords, coords, scale, 0);
      }
   }

   common_arm64_fp_stur(e, count_out == 3 ? 128 : count_out * 32, coords, DST_REG, gen->dst_ofs);
   gen_cache(gen, native, coords);

   native->components = count_out;
   native->enable     = true;
   native->offset     = gen->dst_ofs;
   native->type       = COMPONENT_FORMAT_FLOAT;
   native->integer    = false;
   gen->dst_ofs += sizeof(float) * count_out;
   if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
      gen->src_ofs += load_bytes;
}

static void gen_color(loader_gen_t *gen, VertexComponentFormat attribute, ColorFormat format,
      ARM64Reg reg, u32 offset)
{
   arm64_emitter_t *const e = gen->emit;
   int load_bytes = 0;
   switch (format)
   {
   case COLOR_FORMAT_RGB888:
   case COLOR_FORMAT_RGB888X:
   case COLOR_FORMAT_RGBA8888:
      common_arm64_ldur(e, SCRATCH2_REG, reg, offset);

      if (format != COLOR_FORMAT_RGBA8888)
         common_arm64_orr_imm(e, SCRATCH2_REG, SCRATCH2_REG,
               common_arm64_logical_imm(0xFF000000, ARM64_GPR_B32));
      common_arm64_str(e, ARM64_INDEX_UNSIGNED, SCRATCH2_REG, DST_REG, gen->dst_ofs);
      load_bytes = format == COLOR_FORMAT_RGB888 ? 3 : 4;
      break;

   case COLOR_FORMAT_RGB565:
      /*                   RRRRRGGG GGGBBBBB */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      common_arm64_ldurh(e, SCRATCH3_REG, reg, offset);

      common_arm64_rev16(e, SCRATCH3_REG, SCRATCH3_REG);

      /* B */
      common_arm64_and_imm(e, SCRATCH2_REG, SCRATCH3_REG,
            common_arm64_logical_imm(0x1F, ARM64_GPR_B32));
      common_arm64_orr_opt(e, SCRATCH2_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 3));
      common_arm64_orr_opt(e, SCRATCH2_REG, SCRATCH2_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 5));
      common_arm64_orr_opt(e, SCRATCH1_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 16));

      /* G */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 5, 10);
      common_arm64_orr_opt(e, SCRATCH2_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 2));
      common_arm64_orr_opt(e, SCRATCH2_REG, SCRATCH2_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 6));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 8));

      /* R */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 11, 15);
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 3));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 2));

      /* A */
      common_arm64_orr_imm(e, SCRATCH1_REG, SCRATCH1_REG,
            common_arm64_logical_imm(0xFF000000, ARM64_GPR_B32));

      common_arm64_str(e, ARM64_INDEX_UNSIGNED, SCRATCH1_REG, DST_REG, gen->dst_ofs);
      load_bytes = 2;
      break;

   case COLOR_FORMAT_RGBA4444:
      /*                   BBBBAAAA RRRRGGGG */
      /*           REV16 - RRRRGGGG BBBBAAAA */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      common_arm64_ldurh(e, SCRATCH3_REG, reg, offset);

      /* R */
      common_arm64_ubfm(e, SCRATCH1_REG, SCRATCH3_REG, 4, 7);

      /* G */
      common_arm64_and_imm(e, SCRATCH2_REG, SCRATCH3_REG,
            common_arm64_logical_imm(0xF, ARM64_GPR_B32));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 8));

      /* B */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 12, 15);
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 16));

      /* A */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 8, 11);
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 24));

      /* Final duplication */
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH1_REG,
            common_arm64_arith_option_shift(SCRATCH1_REG, ARM64_SHIFT_LSL, 4));

      common_arm64_str(e, ARM64_INDEX_UNSIGNED, SCRATCH1_REG, DST_REG, gen->dst_ofs);
      load_bytes = 2;
      break;

   case COLOR_FORMAT_RGBA6666:
      /*          RRRRRRGG GGGGBBBB BBAAAAAA */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      common_arm64_ldur(e, SCRATCH3_REG, reg, offset - 1);

      common_arm64_rev32(e, SCRATCH3_REG, SCRATCH3_REG);

      /* A */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 0, 5);
      common_arm64_orr_opt(e, SCRATCH2_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 2));
      common_arm64_orr_opt(e, SCRATCH2_REG, SCRATCH2_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 6));
      common_arm64_orr_opt(e, SCRATCH1_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 24));

      /* B */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 6, 11);
      common_arm64_orr_opt(e, SCRATCH2_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 2));
      common_arm64_orr_opt(e, SCRATCH2_REG, SCRATCH2_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 6));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 16));

      /* G */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 12, 17);
      common_arm64_orr_opt(e, SCRATCH2_REG, ARM64_REG_WSP, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 2));
      common_arm64_orr_opt(e, SCRATCH2_REG, SCRATCH2_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 6));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 8));

      /* R */
      common_arm64_ubfm(e, SCRATCH2_REG, SCRATCH3_REG, 18, 23);
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSL, 2));
      common_arm64_orr_opt(e, SCRATCH1_REG, SCRATCH1_REG, SCRATCH2_REG,
            common_arm64_arith_option_shift(SCRATCH2_REG, ARM64_SHIFT_LSR, 4));

      common_arm64_str(e, ARM64_INDEX_UNSIGNED, SCRATCH1_REG, DST_REG, gen->dst_ofs);

      load_bytes = 3;
      break;

   default:
      /* there is no such format */
      common_arm64_str(
            e, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, DST_REG, gen->dst_ofs);
      break;
   }
   if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
      gen->src_ofs += load_bytes;
}

static bool needs_scale(TVtxDesc desc, const VAT *vat)
{
   u32 i;
   if (desc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      return true;
   if (!vat->g0.ByteDequant)
      return false;
   if (vat->g0.PosFrac)
      return true;
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      if (vtx_desc_tex_coord(desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT &&
            vat_tex_frac(vat, i))
         return true;
   }
   return false;
}

static void gen_loader(loader_gen_t *gen)
{
   /* by ComponentFormat */
   static const u8 normal_exponents[8] = {7, 6, 15, 14, 0, 0, 0, 0};
   vertex_loader_t *const loader       = gen->loader;
   struct gfx_vertex_decl *const decl  = &loader->native_vtx_decl;
   const TVtxDesc desc                 = loader->vtx_desc;
   const VAT *const vat                = &loader->vtx_attr;
   const bool can_skip                 = vertex_component_is_indexed(desc.low.Position);
   arm64_emitter_t *const e            = gen->emit;
   u32 tex_mtx_ofs[VTX_DESC_TEX_COORDS];
   const u8 *loop_start;
   const u8 *next;
   ARM64Reg reg;
   u32 offset;
   u32 i;
   int count;

   /* The largest vertex is of 129 bytes, and its native one of 156, so that every offset fits a
    * load or store with an unscaled one, of -256 to 255. */

   if (can_skip)
      common_arm64_mov(e, SKIPPED_REG, ARM64_REG_WZR);
   common_arm64_mov(e, SAVED_COUNT, REMAINING_REG);
   common_arm64_sub_imm(e, REMAINING_REG, REMAINING_REG, 1, false);
   common_arm64_movp2r(e, STRIDE_REG, g_main_cp_state.array_strides);
   common_arm64_movp2r(e, ARRAYBASE_REG, vlm_cached_arraybases);
   if (needs_scale(desc, vat))
      common_arm64_movp2r(e, SCALE_REG, s_scale);

   loop_start = common_arm64_get_code_ptr(e);

   if (desc.low.PosMatIdx)
   {
      arm64_fixup_branch_t dont_store;
      common_arm64_ldrb(e, ARM64_INDEX_UNSIGNED, SCRATCH1_REG, SRC_REG, gen->src_ofs);
      common_arm64_and_imm(
            e, SCRATCH1_REG, SCRATCH1_REG, common_arm64_logical_imm(0x3F, ARM64_GPR_B32));
      common_arm64_str(e, ARM64_INDEX_UNSIGNED, SCRATCH1_REG, DST_REG, gen->dst_ofs);

      common_arm64_cmp_imm(e, REMAINING_REG, 3, false);
      dont_store = common_arm64_b_cc(e, CC_GE);
      common_arm64_movp2r(e, SCRATCH2_X, vlm_position_matrix_index_cache);
      common_arm64_str_reg(
            e, SCRATCH1_REG, SCRATCH2_X, common_arm64_arith_option(REMAINING_REG, true));
      common_arm64_set_jump_target(e, dont_store);

      decl->posmtx.components = 4;
      decl->posmtx.enable     = true;
      decl->posmtx.offset     = gen->dst_ofs;
      decl->posmtx.type       = COMPONENT_FORMAT_UBYTE;
      decl->posmtx.integer    = true;
      gen->src_ofs += sizeof(u8);
      gen->dst_ofs += sizeof(u32);
   }

   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      if (vtx_desc_tex_matrix_index(desc, i))
         tex_mtx_ofs[i] = gen->src_ofs++;
   }

   gen_address(gen, CP_ARRAY_POSITION, desc.low.Position, &reg, &offset);
   count = vat->g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;
   gen_values(gen, desc.low.Position, vat->g0.PosFormat, count, count,
         vat->g0.ByteDequant ? vat->g0.PosFrac : 0, &decl->position, reg, offset);

   if (desc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
   {
      const bool direct    = desc.low.Normal == VERTEX_COMPONENT_FORMAT_DIRECT;
      const u32 vectors    = vat->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB ? 3 : 1;
      const u32 load_bytes = component_format_size(vat->g0.NormalFormat) * 3;
      for (i = 0; i < vectors; i++)
      {
         if (i == 0 || direct || vat->g0.NormalIndex3)
            gen_address(gen, CP_ARRAY_NORMAL, desc.low.Normal, &reg, &offset);
         /* the tangent is behind the normal, and the binormal behind that, even when each has
          * an index of its own */
         gen_values(gen, desc.low.Normal, vat->g0.NormalFormat, 3, 3,
               normal_exponents[vat->g0.NormalFormat], &decl->normals[i], reg,
               direct ? offset : offset + load_bytes * i);
      }
   }

   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      const VertexComponentFormat attribute = vtx_desc_color(desc, i);
      decl->colors[i].components            = 4;
      decl->colors[i].type                  = COMPONENT_FORMAT_UBYTE;
      decl->colors[i].integer               = false;
      if (attribute == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
         continue;
      gen_address(gen, CP_ARRAY_COLOR0 + i, attribute, &reg, &offset);
      gen_color(gen, attribute, vat_color_format(vat, i), reg, offset);
      decl->colors[i].enable = true;
      decl->colors[i].offset = gen->dst_ofs;
      gen->dst_ofs += 4;
   }

   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      const VertexComponentFormat attribute = vtx_desc_tex_coord(desc, i);
      struct gfx_attribute *const native    = &decl->texcoords[i];
      const bool matrix                     = vtx_desc_tex_matrix_index(desc, i);

      native->offset  = gen->dst_ofs;
      native->type    = COMPONENT_FORMAT_FLOAT;
      native->integer = false;

      if (attribute != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         gen_address(gen, CP_ARRAY_TEXCOORD0 + i, attribute, &reg, &offset);
         count = vat_tex_elements(vat, i) == TEX_COMPONENT_COUNT_ST ? 2 : 1;
         gen_values(gen, attribute, vat_tex_format(vat, i), count, matrix ? 2 : count,
               vat->g0.ByteDequant ? vat_tex_frac(vat, i) : 0, native, reg, offset);
      }
      if (!matrix)
         continue;

      native->components = 3;
      native->enable     = true;
      common_arm64_ldrb(e, ARM64_INDEX_UNSIGNED, SCRATCH2_REG, SRC_REG, tex_mtx_ofs[i]);
      common_arm64_and_imm(
            e, SCRATCH2_REG, SCRATCH2_REG, common_arm64_logical_imm(0x3F, ARM64_GPR_B32));
      common_arm64_fp_ucvtf(e, ARM64_REG_S31, SCRATCH2_REG);
      if (attribute == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         common_arm64_stur(e, ARM64_REG_ZR, DST_REG, gen->dst_ofs);
         gen->dst_ofs += sizeof(float) * 2;
      }
      common_arm64_fp_str(e, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D31, DST_REG, gen->dst_ofs);
      gen->dst_ofs += sizeof(float);
   }

   common_arm64_add_imm(e, DST_REG, DST_REG, gen->dst_ofs, false);
   next = common_arm64_get_code_ptr(e);
   common_arm64_add_imm(e, SRC_REG, SRC_REG, gen->src_ofs, false);
   common_arm64_subs_imm(e, REMAINING_REG, REMAINING_REG, 1, false);
   common_arm64_b_cc_to(e, CC_GE, loop_start);

   if (can_skip)
      common_arm64_sub(e, ARM64_REG_W0, SAVED_COUNT, SKIPPED_REG);
   else
      common_arm64_mov(e, ARM64_REG_W0, SAVED_COUNT);
   common_arm64_ret(e, ARM64_REG_X30);

   if (can_skip)
   {
      common_arm64_set_jump_target(e, gen->skip_vertex);
      common_arm64_add_imm(e, SKIPPED_REG, SKIPPED_REG, 1, false);
      common_arm64_b_to(e, next);
   }

   common_arm64_flush_icache(e);
   decl->stride = gen->dst_ofs;
}

/* ---- The code's memory */

/* The block to be written to, and then run: nothing runs in it meanwhile, as the thread that
 * draws is this one. */
static void code_begin(arm64_code_block_t *block)
{
#if !defined(IPHONEOS) && !defined(__SWITCH__)
   common_arm64_block_un_write_protect(block, true);
#endif
   common_jit_page_write_enable_execute_disable(block->region);
}

static void code_end(arm64_code_block_t *block)
{
   common_jit_page_write_disable_execute_enable(block->region);
#if !defined(IPHONEOS) && !defined(__SWITCH__)
   common_arm64_block_write_protect(block, true);
#endif
}

static arm64_code_block_t *code_add_block(void)
{
   arm64_code_block_t *const block = &s_code[s_num_code];
   if (s_num_code == CODE_BLOCKS)
      return NULL;
   common_arm64_block_alloc_code_space(block, CODE_BLOCK_SIZE);
   if (!block->region)
      return NULL;
   common_jit_page_write_enable_execute_disable(block->region);
   common_arm64_block_clear_code_space(block);
   code_end(block);
   s_num_code++;
   return block;
}

void vertex_loader_code_free(void)
{
   while (s_num_code)
      common_arm64_block_free_code_space(&s_code[--s_num_code]);
}

void vertex_loader_code_generate(vertex_loader_t *loader)
{
   arm64_code_block_t *block = s_num_code ? &s_code[s_num_code - 1] : NULL;
   const TVtxDesc desc       = loader->vtx_desc;
   const VAT *const vat      = &loader->vtx_attr;
   loader_gen_t gen;
   u8 *start;

   if (!block || common_arm64_block_get_space_left(block) <= CODE_MAX)
      block = code_add_block();
   if (!block)
      return;

   gen.emit    = &block->emit;
   gen.loader  = loader;
   gen.src_ofs = 0;
   gen.dst_ofs = 0;

   code_begin(block);
   common_arm64_align_code16(&block->emit);
   start = (u8*)common_arm64_get_code_ptr(&block->emit);
   gen_loader(&gen);
   code_end(block);

   loader->code = (vertex_loader_code_t)start;
   common_jit_register(start, common_arm64_get_code_ptr(&block->emit),
         "VertexLoaderARM64_%08x_%08x_%08x_%08x_%08x", desc.low.Hex, desc.high.Hex, vat->g0.Hex,
         vat->g1.Hex, vat->g2.Hex);
}
