/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VertexLoader.h"

#include "Common/BitUtils.h"
#include "Common/CPUDetect.h"
#include "Common/JitRegister.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"
#include "VideoCommon/VertexLoaderManager.h"

#define SRC_REG  ABI_PARAM1
#define DST_REG  ABI_PARAM2
#define SCRATCH1 RAX
#define SCRATCH2 ABI_PARAM3
#define SCRATCH3 ABI_PARAM4
/* The vertices after this one: from count - 1 down to 0 */
#define REMAINING_REG R10
#define SKIPPED_REG   R11
/* vertex_loader_code_base, which all that is addressed is near */
#define BASE_REG RBX

#define LOADER_ALIGNED __attribute__((aligned(16)))

/* The loaders' code, one behind another in blocks made as the last fills up. Few games need a
 * second. */
#define CODE_BLOCK_SIZE (256 * 1024)
#define CODE_BLOCKS     16
/* more than any loader takes */
#define CODE_MAX 4096

typedef struct loader_gen
{
   x64_emitter_t *emit;
   vertex_loader_t *loader;
   u32 src_ofs;
   u32 dst_ofs;
   x64_fixup_branch_t skip_vertex;
} loader_gen_t;

const void *const vertex_loader_code_base = g_main_cp_state.array_strides;

static x64_code_block_t s_code[CODE_BLOCKS];
static u32 s_num_code;

/* pshufb's masks, by format, then by count less one: a value's bytes in turn at the top of each
 * 32 bits where it is signed, and zeros where there is none */
#define NONE 0xFF, 0xFF, 0xFF, 0xFF
#define U8(i)  (i), 0xFF, 0xFF, 0xFF
#define S8(i)  0xFF, 0xFF, 0xFF, (i)
#define U16(i) (i) * 2 + 1, (i) * 2, 0xFF, 0xFF
#define S16(i) 0xFF, 0xFF, (i) * 2 + 1, (i) * 2
#define F32(i) (i) * 4 + 3, (i) * 4 + 2, (i) * 4 + 1, (i) * 4
#define SHUFFLE(value) \
   { \
      {value(0), NONE, NONE, NONE}, {value(0), value(1), NONE, NONE}, \
      { \
         value(0), value(1), value(2), NONE \
      } \
   }
static const LOADER_ALIGNED u8 s_shuffle[5][3][16] = {
      SHUFFLE(U8), SHUFFLE(S8), SHUFFLE(U16), SHUFFLE(S16), SHUFFLE(F32)};

/* 1 / 2^n */
#define SCALE(n) {1.0f / (1u << (n)), 1.0f / (1u << (n)), 1.0f / (1u << (n)), 1.0f / (1u << (n))}
#define SCALE4(n) SCALE(n), SCALE((n) + 1), SCALE((n) + 2), SCALE((n) + 3)
static const LOADER_ALIGNED float s_scale[32][4] = {
      SCALE4(0), SCALE4(4), SCALE4(8), SCALE4(12), SCALE4(16), SCALE4(20), SCALE4(24), SCALE4(28)};

static x64_oparg_t near_mem(const void *ptr)
{
   return common_x64_mdisp(BASE_REG, common_x64_ptr_offset(ptr, vertex_loader_code_base));
}

static x64_oparg_t near_mem_scaled(const void *ptr, X64Reg scale_reg)
{
   return common_x64_mcomplex(BASE_REG, scale_reg, SCALE_4,
         common_x64_ptr_offset(ptr, vertex_loader_code_base));
}

/* Where a component is: next in the vertex, or in its array by the index next in the vertex */
static x64_oparg_t gen_address(loader_gen_t *gen, u32 array, VertexComponentFormat attribute)
{
   x64_emitter_t *const e = gen->emit;
   if (vertex_component_is_indexed(attribute))
   {
      const int bits = attribute == VERTEX_COMPONENT_FORMAT_INDEX8 ? 8 : 16;
      common_x64_load_and_swap(
            e, bits, SCRATCH1, common_x64_mdisp(SRC_REG, gen->src_ofs), false, NULL);
      gen->src_ofs += bits / 8;
      if (array == CP_ARRAY_POSITION)
      {
         common_x64_cmp(e, bits, common_x64_r(SCRATCH1), common_x64_imm8(-1));
         gen->skip_vertex = common_x64_j_cc(e, CC_E, X64_JUMP_NEAR);
      }
      common_x64_imul_r(e, 32, SCRATCH1, near_mem(&g_main_cp_state.array_strides[array]));
      common_x64_mov(e, 64, common_x64_r(SCRATCH2), near_mem(&vlm_cached_arraybases[array]));
      return common_x64_mreg_sum(SCRATCH1, SCRATCH2);
   }
   return common_x64_mdisp(SRC_REG, gen->src_ofs);
}

/* The last vertices' positions, and the last one's vectors, are kept for what comes after the
 * draw. With 4 floats each, as they are stored. */
static void gen_cache(loader_gen_t *gen, const struct gfx_attribute *native, X64Reg coords)
{
   const struct gfx_vertex_decl *const decl = &gen->loader->native_vtx_decl;
   x64_emitter_t *const e                   = gen->emit;
   x64_fixup_branch_t dont_store;

   if (native == &decl->position)
   {
      common_x64_cmp(e, 32, common_x64_r(REMAINING_REG), common_x64_imm8(3));
      dont_store = common_x64_j_cc(e, CC_AE, X64_JUMP_SHORT);
      /* 16 bytes each: 4 here, and 4 in the address */
      common_x64_lea(e, 32, SCRATCH3, common_x64_mscaled(REMAINING_REG, SCALE_4, 0));
      common_x64_movups_mr(e, near_mem_scaled(vlm_position_cache, SCRATCH3), coords);
      common_x64_set_jump_target(e, dont_store);
   }
   else if (native >= &decl->normals[0] && native <= &decl->normals[2])
   {
      const float *const cache = native == &decl->normals[0] ? vlm_normal_cache :
                                 native == &decl->normals[1] ? vlm_tangent_cache :
                                                               vlm_binormal_cache;
      common_x64_test(e, 32, common_x64_r(REMAINING_REG), common_x64_r(REMAINING_REG));
      dont_store = common_x64_j_cc(e, CC_NZ, X64_JUMP_SHORT);
      common_x64_movups_mr(e, near_mem(cache), coords);
      common_x64_set_jump_target(e, dont_store);
   }
}

/* The values without pshufb: as 32-bit ones, floats done */
static void gen_unpack_sse2(
      loader_gen_t *gen, x64_oparg_t data, ComponentFormat format, int count, X64Reg coords)
{
   x64_emitter_t *const e = gen->emit;
   const X64Reg temp      = XMM1;

   switch (format)
   {
   case COMPONENT_FORMAT_UBYTE:
   case COMPONENT_FORMAT_BYTE:
      if (count == 1)
      {
         common_x64_movzx(e, 32, 8, SCRATCH3, data);
         common_x64_movd_xmm_rm(e, coords, common_x64_r(SCRATCH3));
      }
      else
         common_x64_movd_xmm_rm(e, coords, data);
      if (format == COMPONENT_FORMAT_UBYTE)
      {
         common_x64_pxor(e, temp, common_x64_r(temp));
         common_x64_punpcklbw(e, coords, common_x64_r(temp));
         common_x64_punpcklwd(e, coords, common_x64_r(temp));
      }
      else
      {
         common_x64_punpcklbw(e, coords, common_x64_r(coords));
         common_x64_punpcklwd(e, coords, common_x64_r(coords));
         common_x64_psrad(e, coords, 24);
      }
      break;
   case COMPONENT_FORMAT_USHORT:
   case COMPONENT_FORMAT_SHORT:
      /* the words, the first on the right, each to the top of its 32 bits */
      if (count == 3)
      {
         common_x64_load_and_swap(e, 64, SCRATCH3, data, false, NULL);
         common_x64_movq_xmm_rm(e, coords, common_x64_r(SCRATCH3)); /* ....XYZ. */
         common_x64_punpcklqdq(e, coords, common_x64_r(coords));    /* ..Z.XYZ. */
         common_x64_pshuflw(e, coords, common_x64_r(coords), 0xAC); /* ..Z.Y.X. */
      }
      else
      {
         common_x64_load_and_swap(e, 32, SCRATCH3, data, false, NULL);
         common_x64_movd_xmm_rm(e, coords, common_x64_r(SCRATCH3)); /* ......XY */
         if (count == 2)
            common_x64_pshuflw(e, coords, common_x64_r(coords), 0x24); /* ....Y.X. */
      }
      if (format == COMPONENT_FORMAT_SHORT)
         common_x64_psrad(e, coords, 16);
      else
         common_x64_psrld(e, coords, 16);
      break;
   default:
      if (count == 1)
      {
         common_x64_load_and_swap(e, 32, SCRATCH3, data, false, NULL);
         common_x64_movd_xmm_rm(e, coords, common_x64_r(SCRATCH3));
         break;
      }
      common_x64_load_and_swap(e, 64, SCRATCH3, data, false, NULL);
      common_x64_movq_xmm_rm(e, coords, common_x64_r(SCRATCH3)); /* ..XY */
      common_x64_shufps(e, coords, common_x64_r(coords), 0xE1);  /* ..YX */
      if (count == 3)
      {
         common_x64_oparg_add_mem_offset(&data, 2 * sizeof(float));
         common_x64_load_and_swap(e, 32, SCRATCH3, data, false, NULL);
         common_x64_movd_xmm_rm(e, temp, common_x64_r(SCRATCH3));
         common_x64_movlhps(e, coords, temp); /* .ZYX */
      }
      break;
   }
}

/* @count_in values at @data, scaled by 1 / 2^@exponent, to @count_out floats of @native */
static void gen_values(loader_gen_t *gen, x64_oparg_t data, VertexComponentFormat attribute,
      ComponentFormat format, int count_in, int count_out, u32 exponent,
      struct gfx_attribute *native)
{
   x64_emitter_t *const e = gen->emit;
   const X64Reg coords    = XMM0;
   const int load_bytes   = component_format_size(format) * count_in;
   const x64_oparg_t dest = common_x64_mdisp(DST_REG, gen->dst_ofs);

   native->components = count_out;
   native->enable     = true;
   native->offset     = gen->dst_ofs;
   native->type       = COMPONENT_FORMAT_FLOAT;
   native->integer    = false;

   gen->dst_ofs += sizeof(float) * count_out;
   if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
      gen->src_ofs += load_bytes;

   if (cpu_info.bSSSE3)
   {
      const u32 row = format < COMPONENT_FORMAT_FLOAT ? format : COMPONENT_FORMAT_FLOAT;
      if (load_bytes > 8)
         common_x64_movdqu_rm(e, coords, data);
      else if (load_bytes > 4)
         common_x64_movq_xmm_rm(e, coords, data);
      else
         common_x64_movd_xmm_rm(e, coords, data);
      common_x64_pshufb(e, coords, near_mem(s_shuffle[row][count_in - 1]));
      if (format == COMPONENT_FORMAT_BYTE)
         common_x64_psrad(e, coords, 24);
      else if (format == COMPONENT_FORMAT_SHORT)
         common_x64_psrad(e, coords, 16);
   }
   else
      gen_unpack_sse2(gen, data, format, count_in, coords);

   if (format < COMPONENT_FORMAT_FLOAT)
   {
      common_x64_cvtdq2ps(e, coords, common_x64_r(coords));
      if (exponent)
         common_x64_mulps(e, coords, near_mem(s_scale[exponent]));
   }

   if (count_out == 1)
      common_x64_movss_mr(e, dest, coords);
   else if (count_out == 2)
      common_x64_movlps_mr(e, dest, coords);
   else
      common_x64_movups_mr(e, dest, coords);

   gen_cache(gen, native, coords);
}

static void gen_color(
      loader_gen_t *gen, x64_oparg_t data, VertexComponentFormat attribute, ColorFormat format)
{
   x64_emitter_t *const e = gen->emit;
   int load_bytes = 0;
   switch (format)
   {
   case COLOR_FORMAT_RGB888:
   case COLOR_FORMAT_RGB888X:
   case COLOR_FORMAT_RGBA8888:
      common_x64_mov(e, 32, common_x64_r(SCRATCH1), data);
      if (format != COLOR_FORMAT_RGBA8888)
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0xFF000000));
      common_x64_mov(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), common_x64_r(SCRATCH1));
      load_bytes = format == COLOR_FORMAT_RGB888 ? 3 : 4;
      break;

   case COLOR_FORMAT_RGB565:
      /*                   RRRRRGGG GGGBBBBB */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      common_x64_load_and_swap(e, 16, SCRATCH1, data, false, NULL);
      if (cpu_info.bBMI1 && cpu_info.bBMI2FastParallelBitOps)
      {
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0x07C3F7C0));
         common_x64_pdep(e, 32, SCRATCH3, SCRATCH1, common_x64_r(SCRATCH2));

         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0xF8FCF800));
         common_x64_pdep(e, 32, SCRATCH1, SCRATCH1, common_x64_r(SCRATCH2));
         common_x64_andn(e, 32, SCRATCH2, SCRATCH2, common_x64_r(SCRATCH3));

         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
      }
      else
      {
         common_x64_shl(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(11));
         common_x64_lea(e, 32, SCRATCH2, common_x64_mscaled(SCRATCH1, SCALE_4, 0));
         common_x64_lea(e, 32, SCRATCH3, common_x64_mscaled(SCRATCH2, SCALE_8, 0));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x0000F800));
         common_x64_and(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0x00FC0000));
         common_x64_and(e, 32, common_x64_r(SCRATCH3), common_x64_imm32(0xF8000000));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH3));

         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
         common_x64_shr(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(5));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x07000700));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));

         common_x64_shr(e, 32, common_x64_r(SCRATCH2), common_x64_imm8(6));
         common_x64_and(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0x00030000));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
      }
      common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x000000FF));
      common_x64_swap_and_store(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), SCRATCH1, NULL);
      load_bytes = 2;
      break;

   case COLOR_FORMAT_RGBA4444:
      /*                   RRRRGGGG BBBBAAAA */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      common_x64_load_and_swap(e, 16, SCRATCH1, data, false, NULL);
      if (cpu_info.bBMI2FastParallelBitOps)
      {
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0x0F0F0F0F));
         common_x64_pdep(e, 32, SCRATCH1, SCRATCH1, common_x64_r(SCRATCH2));
      }
      else
      {
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
         common_x64_shl(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(8));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x00FF00FF));

         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
         common_x64_shl(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(4));
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x0F0F0F0F));
      }
      common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
      common_x64_shl(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(4));
      common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
      common_x64_swap_and_store(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), SCRATCH1, NULL);
      load_bytes = 2;
      break;

   case COLOR_FORMAT_RGBA6666:
      /*          RRRRRRGG GGGGBBBB BBAAAAAA */
      /* AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR */
      /* from the byte before, for a load of 32 bits */
      common_x64_oparg_add_mem_offset(&data, -1);
      common_x64_load_and_swap(e, 32, SCRATCH1, data, false, NULL);
      if (cpu_info.bBMI2FastParallelBitOps)
      {
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0xFCFCFCFC));
         common_x64_pdep(e, 32, SCRATCH1, SCRATCH1, common_x64_r(SCRATCH2));
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
      }
      else
      {
         /* ______RR RRRRGGGG GGBBBBBB AAAAAA__, of which the lower half */
         common_x64_lea(e, 32, SCRATCH2, common_x64_mscaled(SCRATCH1, SCALE_4, 0));
         common_x64_and(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0x00003FFC));
         /* __RRRRRR GGGGGGBB BBBBAAAA AA______, of which the upper */
         common_x64_shl(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(6));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x3FFC0000));
         /* __RRRRRR GGGGGG__ __BBBBBB AAAAAA__ */
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));

         /* RRRRRRGG GGGG____ BBBBBBAA AAAA____, of which R and B; G and A stay */
         common_x64_lea(e, 32, SCRATCH2, common_x64_mscaled(SCRATCH1, SCALE_4, 0));
         common_x64_and(e, 32, common_x64_r(SCRATCH2), common_x64_imm32(0xFC00FC00));
         common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x00FC00FC));
         /* RRRRRR__ GGGGGG__ BBBBBB__ AAAAAA__ */
         common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
         common_x64_mov(e, 32, common_x64_r(SCRATCH2), common_x64_r(SCRATCH1));
      }
      common_x64_shr(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(6));
      common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm32(0x03030303));
      common_x64_or(e, 32, common_x64_r(SCRATCH1), common_x64_r(SCRATCH2));
      common_x64_swap_and_store(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), SCRATCH1, NULL);
      load_bytes = 3;
      break;

   default:
      /* there is no such format */
      common_x64_mov(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), common_x64_imm32(0));
      break;
   }
   if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
      gen->src_ofs += load_bytes;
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
   x64_emitter_t *const e              = gen->emit;
   x64_oparg_t data;
   u32 tex_mtx_ofs[VTX_DESC_TEX_COORDS];
   const u8 *loop_start;
   const u8 *next;
   u32 regs;
   u32 i;
   int count;

   regs = COMMON_BIT(SRC_REG) | COMMON_BIT(DST_REG) | COMMON_BIT(SCRATCH1) | COMMON_BIT(SCRATCH2) |
          COMMON_BIT(SCRATCH3) | COMMON_BIT(REMAINING_REG) | COMMON_BIT(SKIPPED_REG) |
          COMMON_BIT(BASE_REG);
   regs &= ABI_ALL_CALLEE_SAVED;
   regs |= COMMON_BIT(RBP); /* a stack frame */
   common_x64_abi_push_registers_and_adjust_stack(e, regs, 0, 0);

   /* the count, for the end */
   common_x64_push(e, 32, common_x64_r(ABI_PARAM3));
   /* and out of the parameters' registers, which are scratch ones from here */
   common_x64_lea(e, 32, REMAINING_REG, common_x64_mdisp(ABI_PARAM3, -1));
   common_x64_mov(e, 64, common_x64_r(BASE_REG), common_x64_r(ABI_PARAM4));
   if (can_skip)
      common_x64_xor(e, 32, common_x64_r(SKIPPED_REG), common_x64_r(SKIPPED_REG));

   loop_start = common_x64_get_code_ptr(e);

   if (desc.low.PosMatIdx)
   {
      x64_fixup_branch_t dont_store;
      common_x64_movzx(e, 32, 8, SCRATCH1, common_x64_mdisp(SRC_REG, gen->src_ofs));
      common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(0x3F));
      common_x64_mov(e, 32, common_x64_mdisp(DST_REG, gen->dst_ofs), common_x64_r(SCRATCH1));

      common_x64_cmp(e, 32, common_x64_r(REMAINING_REG), common_x64_imm8(3));
      dont_store = common_x64_j_cc(e, CC_AE, X64_JUMP_SHORT);
      common_x64_mov(e, 32, near_mem_scaled(vlm_position_matrix_index_cache, REMAINING_REG),
            common_x64_r(SCRATCH1));
      common_x64_set_jump_target(e, dont_store);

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

   data  = gen_address(gen, CP_ARRAY_POSITION, desc.low.Position);
   count = vat->g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;
   gen_values(gen, data, desc.low.Position, vat->g0.PosFormat, count, count,
         vat->g0.ByteDequant ? vat->g0.PosFrac : 0, &decl->position);

   if (desc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
   {
      const u32 vectors    = vat->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB ? 3 : 1;
      const int load_bytes = component_format_size(vat->g0.NormalFormat) * 3;
      for (i = 0; i < vectors; i++)
      {
         /* the tangent is behind the normal, and the binormal behind that, even when each has
          * an index of its own */
         if (i == 0 || desc.low.Normal == VERTEX_COMPONENT_FORMAT_DIRECT || vat->g0.NormalIndex3)
         {
            data = gen_address(gen, CP_ARRAY_NORMAL, desc.low.Normal);
            if (desc.low.Normal != VERTEX_COMPONENT_FORMAT_DIRECT)
               common_x64_oparg_add_mem_offset(&data, load_bytes * i);
         }
         else
            common_x64_oparg_add_mem_offset(&data, load_bytes);
         gen_values(gen, data, desc.low.Normal, vat->g0.NormalFormat, 3, 3,
               normal_exponents[vat->g0.NormalFormat], &decl->normals[i]);
      }
   }

   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      const VertexComponentFormat attribute = vtx_desc_color(desc, i);
      if (attribute == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
         continue;
      data = gen_address(gen, CP_ARRAY_COLOR0 + i, attribute);
      gen_color(gen, data, attribute, vat_color_format(vat, i));
      decl->colors[i].components = 4;
      decl->colors[i].enable     = true;
      decl->colors[i].offset     = gen->dst_ofs;
      decl->colors[i].type       = COMPONENT_FORMAT_UBYTE;
      decl->colors[i].integer    = false;
      gen->dst_ofs += 4;
   }

   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      const VertexComponentFormat attribute = vtx_desc_tex_coord(desc, i);
      struct gfx_attribute *const native    = &decl->texcoords[i];
      const bool matrix                     = vtx_desc_tex_matrix_index(desc, i);

      if (attribute != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         data  = gen_address(gen, CP_ARRAY_TEXCOORD0 + i, attribute);
         count = vat_tex_elements(vat, i) == TEX_COMPONENT_COUNT_ST ? 2 : 1;
         gen_values(gen, data, attribute, vat_tex_format(vat, i), count, matrix ? 2 : count,
               vat->g0.ByteDequant ? vat_tex_frac(vat, i) : 0, native);
      }
      if (!matrix)
         continue;

      common_x64_movzx(e, 32, 8, SCRATCH1, common_x64_mdisp(SRC_REG, tex_mtx_ofs[i]));
      common_x64_and(e, 32, common_x64_r(SCRATCH1), common_x64_imm8(0x3F));
      if (attribute != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         common_x64_cvtsi2ss(e, XMM0, common_x64_r(SCRATCH1));
         common_x64_movss_mr(e, common_x64_mdisp(DST_REG, gen->dst_ofs), XMM0);
         gen->dst_ofs += sizeof(float);
      }
      else
      {
         native->offset = gen->dst_ofs;
         common_x64_pxor(e, XMM0, common_x64_r(XMM0));
         common_x64_cvtsi2ss(e, XMM0, common_x64_r(SCRATCH1));
         common_x64_shufps(e, XMM0, common_x64_r(XMM0), 0x45); /* 000X -> 0X00 */
         common_x64_movups_mr(e, common_x64_mdisp(DST_REG, gen->dst_ofs), XMM0);
         gen->dst_ofs += sizeof(float) * 3;
      }
      native->components = 3;
      native->enable     = true;
      native->type       = COMPONENT_FORMAT_FLOAT;
      native->integer    = false;
   }

   common_x64_add(e, 64, common_x64_r(DST_REG), common_x64_imm32(gen->dst_ofs));
   next = common_x64_get_code_ptr(e);
   common_x64_add(e, 64, common_x64_r(SRC_REG), common_x64_imm32(gen->src_ofs));
   common_x64_sub(e, 32, common_x64_r(REMAINING_REG), common_x64_imm8(1));
   common_x64_j_cc_to(e, CC_AE, loop_start);

   common_x64_pop(e, 32, common_x64_r(ABI_RETURN));
   common_x64_abi_pop_registers_and_adjust_stack(e, regs, 0, 0);
   if (can_skip)
      common_x64_sub(e, 32, common_x64_r(ABI_RETURN), common_x64_r(SKIPPED_REG));
   common_x64_ret(e);

   if (can_skip)
   {
      common_x64_set_jump_target(e, gen->skip_vertex);
      common_x64_add(e, 32, common_x64_r(SKIPPED_REG), common_x64_imm8(1));
      common_x64_jmp(e, next, false);
   }

   decl->stride = gen->dst_ofs;
}

/* ---- The code's memory */

static x64_code_block_t *code_add_block(void)
{
   x64_code_block_t *const block = &s_code[s_num_code];
   if (s_num_code == CODE_BLOCKS)
      return NULL;
   common_x64_block_alloc_code_space(block, CODE_BLOCK_SIZE);
   if (!block->region)
      return NULL;
   common_x64_block_clear_code_space(block);
   common_x64_block_write_protect(block, true);
   s_num_code++;
   return block;
}

void vertex_loader_code_free(void)
{
   while (s_num_code)
      common_x64_block_free_code_space(&s_code[--s_num_code]);
}

void vertex_loader_code_generate(vertex_loader_t *loader)
{
   x64_code_block_t *block = s_num_code ? &s_code[s_num_code - 1] : NULL;
   const TVtxDesc desc     = loader->vtx_desc;
   const VAT *const vat    = &loader->vtx_attr;
   loader_gen_t gen;
   u8 *start;

   if (!block || common_x64_block_get_space_left(block) <= CODE_MAX)
      block = code_add_block();
   if (!block)
      return;

   gen.emit    = &block->emit;
   gen.loader  = loader;
   gen.src_ofs = 0;
   gen.dst_ofs = 0;

   /* nothing runs in the block meanwhile: the thread that draws is this one */
   common_x64_block_un_write_protect(block, true);
   common_x64_align_code16(&block->emit);
   start = (u8*)common_x64_get_code_ptr(&block->emit);
   gen_loader(&gen);
   common_x64_block_write_protect(block, true);

   loader->code = (vertex_loader_code_t)start;
   common_jit_register(start, common_x64_get_code_ptr(&block->emit),
         "VertexLoaderX64_%08x_%08x_%08x_%08x_%08x", desc.low.Hex, desc.high.Hex, vat->g0.Hex,
         vat->g1.Hex, vat->g2.Hex);
}
