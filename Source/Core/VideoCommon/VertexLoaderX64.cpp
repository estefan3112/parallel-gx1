// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexLoaderX64.h"

#include <cstring>

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/Intrinsics.h"
#include "Common/JitRegister.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoaderManager.h"


static const X64Reg src_reg = ABI_PARAM1;
static const X64Reg dst_reg = ABI_PARAM2;
static const X64Reg scratch1 = RAX;
static const X64Reg scratch2 = ABI_PARAM3;
static const X64Reg scratch3 = ABI_PARAM4;
// The remaining number of vertices to be processed.  Starts at count - 1, and the final loop has it
// at 0.
static const X64Reg remaining_reg = R10;
static const X64Reg skipped_reg = R11;
static const X64Reg base_reg = RBX;

static const u8* memory_base_ptr = (u8*)&g_main_cp_state.array_strides;

static x64_oparg_t MPIC(const void* ptr, X64Reg scale_reg, int scale = SCALE_1)
{
  return common_x64_mcomplex(base_reg, scale_reg, scale,
                             common_x64_ptr_offset(ptr, memory_base_ptr));
}

static x64_oparg_t MPIC(const void* ptr)
{
  return common_x64_mdisp(base_reg, common_x64_ptr_offset(ptr, memory_base_ptr));
}

OBJECT_POOL_DEFINE(VertexLoaderX64, 64)

VertexLoaderX64::VertexLoaderX64(const TVtxDesc& vtx_desc, const VAT& vtx_att)
    : VertexLoaderBase(vtx_desc, vtx_att, true)
{
  common_x64_block_alloc_code_space(&m_code, 4096);
  common_x64_block_clear_code_space(&m_code);
  GenerateVertexLoader();
  common_x64_block_write_protect(&m_code, true);

  common_jit_register(m_code.region, common_x64_get_code_ptr(&m_code.emit),
                      "VertexLoaderX64_%08x_%08x_%08x_%08x_%08x", vtx_desc.low.Hex,
                      vtx_desc.high.Hex, vtx_att.g0.Hex, vtx_att.g1.Hex, vtx_att.g2.Hex);
}

x64_oparg_t VertexLoaderX64::GetVertexAddr(CPArray array, VertexComponentFormat attribute)
{
  if (vertex_component_is_indexed(attribute))
  {
    int bits = attribute == VERTEX_COMPONENT_FORMAT_INDEX8 ? 8 : 16;
    common_x64_load_and_swap(&m_code.emit, bits, scratch1, common_x64_mdisp(src_reg, m_src_ofs),
                             false, nullptr);
    m_src_ofs += bits / 8;
    if (array == CP_ARRAY_POSITION)
    {
      common_x64_cmp(&m_code.emit, bits, common_x64_r(scratch1), common_x64_imm8(-1));
      m_skip_vertex = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_NEAR);
    }
    common_x64_imul_r(&m_code.emit, 32, scratch1, MPIC(&g_main_cp_state.array_strides[u8(array)]));
    common_x64_mov(&m_code.emit, 64, common_x64_r(scratch2),
                   MPIC(&VertexLoaderManager::cached_arraybases[u8(array)]));
    return common_x64_mreg_sum(scratch1, scratch2);
  }
  else
  {
    return common_x64_mdisp(src_reg, m_src_ofs);
  }
}

void VertexLoaderX64::ReadVertex(x64_oparg_t data, VertexComponentFormat attribute,
                                 ComponentFormat format, int count_in, int count_out,
                                 bool dequantize, u8 scaling_exponent,
                                 struct gfx_attribute* native_format)
{
  // by format, then by count
  static const __m128i shuffle_lut[8][3] = {
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFF00L),   // 1x u8
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFF01L, 0xFFFFFF00L),   // 2x u8
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFF02L, 0xFFFFFF01L, 0xFFFFFF00L)},  // 3x u8
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x00FFFFFFL),   // 1x s8
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x01FFFFFFL, 0x00FFFFFFL),   // 2x s8
                 _mm_set_epi32(0xFFFFFFFFL, 0x02FFFFFFL, 0x01FFFFFFL, 0x00FFFFFFL)},  // 3x s8
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFF0001L),   // 1x u16
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFF0203L, 0xFFFF0001L),   // 2x u16
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFF0405L, 0xFFFF0203L, 0xFFFF0001L)},  // 3x u16
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x0001FFFFL),   // 1x s16
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x0203FFFFL, 0x0001FFFFL),   // 2x s16
                 _mm_set_epi32(0xFFFFFFFFL, 0x0405FFFFL, 0x0203FFFFL, 0x0001FFFFL)},  // 3x s16
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x00010203L),   // 1x float
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x04050607L, 0x00010203L),   // 2x float
                 _mm_set_epi32(0xFFFFFFFFL, 0x08090A0BL, 0x04050607L, 0x00010203L)},  // 3x float
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x00010203L),   // 1x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x04050607L, 0x00010203L),   // 2x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0x08090A0BL, 0x04050607L, 0x00010203L)},  // 3x invalid
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x00010203L),   // 1x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x04050607L, 0x00010203L),   // 2x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0x08090A0BL, 0x04050607L, 0x00010203L)},  // 3x invalid
      {_mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0xFFFFFFFFL, 0x00010203L),   // 1x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0xFFFFFFFFL, 0x04050607L, 0x00010203L),   // 2x invalid
                 _mm_set_epi32(0xFFFFFFFFL, 0x08090A0BL, 0x04050607L, 0x00010203L)},  // 3x invalid
  };
  static const __m128 scale_factors[32] = {
      _mm_set_ps1(1. / (1u << 0)),  _mm_set_ps1(1. / (1u << 1)),  _mm_set_ps1(1. / (1u << 2)),
      _mm_set_ps1(1. / (1u << 3)),  _mm_set_ps1(1. / (1u << 4)),  _mm_set_ps1(1. / (1u << 5)),
      _mm_set_ps1(1. / (1u << 6)),  _mm_set_ps1(1. / (1u << 7)),  _mm_set_ps1(1. / (1u << 8)),
      _mm_set_ps1(1. / (1u << 9)),  _mm_set_ps1(1. / (1u << 10)), _mm_set_ps1(1. / (1u << 11)),
      _mm_set_ps1(1. / (1u << 12)), _mm_set_ps1(1. / (1u << 13)), _mm_set_ps1(1. / (1u << 14)),
      _mm_set_ps1(1. / (1u << 15)), _mm_set_ps1(1. / (1u << 16)), _mm_set_ps1(1. / (1u << 17)),
      _mm_set_ps1(1. / (1u << 18)), _mm_set_ps1(1. / (1u << 19)), _mm_set_ps1(1. / (1u << 20)),
      _mm_set_ps1(1. / (1u << 21)), _mm_set_ps1(1. / (1u << 22)), _mm_set_ps1(1. / (1u << 23)),
      _mm_set_ps1(1. / (1u << 24)), _mm_set_ps1(1. / (1u << 25)), _mm_set_ps1(1. / (1u << 26)),
      _mm_set_ps1(1. / (1u << 27)), _mm_set_ps1(1. / (1u << 28)), _mm_set_ps1(1. / (1u << 29)),
      _mm_set_ps1(1. / (1u << 30)), _mm_set_ps1(1. / (1u << 31)),
  };

  X64Reg coords = XMM0;

  const auto write_zfreeze = [&] {  // zfreeze
    if (native_format == &m_native_vtx_decl.position)
    {
      common_x64_cmp(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_imm8(3));
      x64_fixup_branch_t dont_store = common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_SHORT);
      // The position cache is composed of 3 rows of 4 floats each; since each float is 4 bytes,
      // we need to scale by 4 twice to cover the 4 floats.
      common_x64_lea(&m_code.emit, 32, scratch3, common_x64_mscaled(remaining_reg, SCALE_4, 0));
      common_x64_movups_mr(
          &m_code.emit, MPIC(&VertexLoaderManager::position_cache[0], scratch3, SCALE_4), coords);
      common_x64_set_jump_target(&m_code.emit, dont_store);
    }
    else if (native_format == &m_native_vtx_decl.normals[0])
    {
      common_x64_test(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_r(remaining_reg));
      x64_fixup_branch_t dont_store = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
      // For similar reasons, the cached normal is 4 floats each
      common_x64_movups_mr(&m_code.emit, MPIC(&VertexLoaderManager::normal_cache[0]), coords);
      common_x64_set_jump_target(&m_code.emit, dont_store);
    }
    else if (native_format == &m_native_vtx_decl.normals[1])
    {
      common_x64_test(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_r(remaining_reg));
      x64_fixup_branch_t dont_store = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
      // For similar reasons, the cached tangent and binormal are 4 floats each
      common_x64_movups_mr(&m_code.emit, MPIC(&VertexLoaderManager::tangent_cache[0]), coords);
      common_x64_set_jump_target(&m_code.emit, dont_store);
    }
    else if (native_format == &m_native_vtx_decl.normals[2])
    {
      common_x64_cmp(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_r(remaining_reg));
      x64_fixup_branch_t dont_store = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
      // For similar reasons, the cached tangent and binormal are 4 floats each
      common_x64_movups_mr(&m_code.emit, MPIC(&VertexLoaderManager::binormal_cache[0]), coords);
      common_x64_set_jump_target(&m_code.emit, dont_store);
    }
  };

  int elem_size = component_format_size(format);
  int load_bytes = elem_size * count_in;
  x64_oparg_t dest = common_x64_mdisp(dst_reg, m_dst_ofs);

  native_format->components = count_out;
  native_format->enable = true;
  native_format->offset = m_dst_ofs;
  native_format->type = COMPONENT_FORMAT_FLOAT;
  native_format->integer = false;

  m_dst_ofs += sizeof(float) * count_out;

  if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
    m_src_ofs += load_bytes;

  if (cpu_info.bSSSE3)
  {
    if (load_bytes > 8)
      common_x64_movdqu_rm(&m_code.emit, coords, data);
    else if (load_bytes > 4)
      common_x64_movq_xmm_rm(&m_code.emit, coords, data);
    else
      common_x64_movd_xmm_rm(&m_code.emit, coords, data);

    common_x64_pshufb(&m_code.emit, coords,
                      MPIC(&shuffle_lut[static_cast<int>(format)][count_in - 1]));

    // Sign-extend.
    if (format == COMPONENT_FORMAT_BYTE)
      common_x64_psrad(&m_code.emit, coords, 24);
    if (format == COMPONENT_FORMAT_SHORT)
      common_x64_psrad(&m_code.emit, coords, 16);
  }
  else
  {
    // SSE2
    X64Reg temp = XMM1;
    switch (format)
    {
    case COMPONENT_FORMAT_UBYTE:
      common_x64_movd_xmm_rm(&m_code.emit, coords, data);
      common_x64_pxor(&m_code.emit, temp, common_x64_r(temp));
      common_x64_punpcklbw(&m_code.emit, coords, common_x64_r(temp));
      common_x64_punpcklwd(&m_code.emit, coords, common_x64_r(temp));
      break;
    case COMPONENT_FORMAT_BYTE:
      common_x64_movd_xmm_rm(&m_code.emit, coords, data);
      common_x64_punpcklbw(&m_code.emit, coords, common_x64_r(coords));
      common_x64_punpcklwd(&m_code.emit, coords, common_x64_r(coords));
      common_x64_psrad(&m_code.emit, coords, 24);
      break;
    case COMPONENT_FORMAT_USHORT:
    case COMPONENT_FORMAT_SHORT:
      switch (count_in)
      {
      case 1:
        common_x64_load_and_swap(&m_code.emit, 32, scratch3, data, false, nullptr);
        common_x64_movd_xmm_rm(&m_code.emit, coords, common_x64_r(scratch3));  // ......X.
        break;
      case 2:
        common_x64_load_and_swap(&m_code.emit, 32, scratch3, data, false, nullptr);
        common_x64_movd_xmm_rm(&m_code.emit, coords, common_x64_r(scratch3));  // ......XY
        common_x64_pshuflw(&m_code.emit, coords, common_x64_r(coords), 0x24);  // ....Y.X.
        break;
      case 3:
        common_x64_load_and_swap(&m_code.emit, 64, scratch3, data, false, nullptr);
        common_x64_movq_xmm_rm(&m_code.emit, coords, common_x64_r(scratch3));  // ....XYZ.
        common_x64_punpcklqdq(&m_code.emit, coords, common_x64_r(coords));     // ..Z.XYZ.
        common_x64_pshuflw(&m_code.emit, coords, common_x64_r(coords), 0xAC);  // ..Z.Y.X.
        break;
      }
      if (format == COMPONENT_FORMAT_SHORT)
        common_x64_psrad(&m_code.emit, coords, 16);
      else
        common_x64_psrld(&m_code.emit, coords, 16);
      break;
    case COMPONENT_FORMAT_FLOAT:
    case COMPONENT_FORMAT_INVALID_FLOAT5:
    case COMPONENT_FORMAT_INVALID_FLOAT6:
    case COMPONENT_FORMAT_INVALID_FLOAT7:
      // Floats don't need to be scaled or converted,
      // so we can just load/swap/store them directly
      // and return early.
      // (In SSSE3 we still need to store them.)
      for (int i = 0; i < count_in; i++)
      {
        common_x64_load_and_swap(&m_code.emit, 32, scratch3, data, false, nullptr);
        common_x64_mov(&m_code.emit, 32, dest, common_x64_r(scratch3));
        common_x64_oparg_add_mem_offset(&data, sizeof(float));
        common_x64_oparg_add_mem_offset(&dest, sizeof(float));

        // zfreeze
        if (native_format == &m_native_vtx_decl.position ||
            native_format == &m_native_vtx_decl.normals[1] ||
            native_format == &m_native_vtx_decl.normals[2])
        {
          if (cpu_info.bSSE4_1)
          {
            common_x64_pinsrd(&m_code.emit, coords, common_x64_r(scratch3), i);
          }
          else
          {
            common_x64_pinsrw(&m_code.emit, coords, common_x64_r(scratch3), 2 * i + 0);
            common_x64_shr(&m_code.emit, 32, common_x64_r(scratch3), common_x64_imm8(16));
            common_x64_pinsrw(&m_code.emit, coords, common_x64_r(scratch3), 2 * i + 1);
          }
        }
      }

      write_zfreeze();
    }
  }

  if (format < COMPONENT_FORMAT_FLOAT)
  {
    common_x64_cvtdq2ps(&m_code.emit, coords, common_x64_r(coords));

    if (dequantize && scaling_exponent)
      common_x64_mulps(&m_code.emit, coords, MPIC(&scale_factors[scaling_exponent]));
  }

  switch (count_out)
  {
  case 1:
    common_x64_movss_mr(&m_code.emit, dest, coords);
    break;
  case 2:
    common_x64_movlps_mr(&m_code.emit, dest, coords);
    break;
  case 3:
    common_x64_movups_mr(&m_code.emit, dest, coords);
    break;
  }

  write_zfreeze();
}

void VertexLoaderX64::ReadColor(x64_oparg_t data, VertexComponentFormat attribute,
                                ColorFormat format)
{
  int load_bytes = 0;
  switch (format)
  {
  case COLOR_FORMAT_RGB888:
  case COLOR_FORMAT_RGB888X:
  case COLOR_FORMAT_RGBA8888:
    common_x64_mov(&m_code.emit, 32, common_x64_r(scratch1), data);
    if (format != COLOR_FORMAT_RGBA8888)
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0xFF000000));
    common_x64_mov(&m_code.emit, 32, common_x64_mdisp(dst_reg, m_dst_ofs), common_x64_r(scratch1));
    load_bytes = format == COLOR_FORMAT_RGB888 ? 3 : 4;
    break;

  case COLOR_FORMAT_RGB565:
    //                   RRRRRGGG GGGBBBBB
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_x64_load_and_swap(&m_code.emit, 16, scratch1, data, false, nullptr);
    if (cpu_info.bBMI1 && cpu_info.bBMI2FastParallelBitOps)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0x07C3F7C0));
      common_x64_pdep(&m_code.emit, 32, scratch3, scratch1, common_x64_r(scratch2));

      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0xF8FCF800));
      common_x64_pdep(&m_code.emit, 32, scratch1, scratch1, common_x64_r(scratch2));
      common_x64_andn(&m_code.emit, 32, scratch2, scratch2, common_x64_r(scratch3));

      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
    }
    else
    {
      common_x64_shl(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(11));
      common_x64_lea(&m_code.emit, 32, scratch2, common_x64_mscaled(scratch1, SCALE_4, 0));
      common_x64_lea(&m_code.emit, 32, scratch3, common_x64_mscaled(scratch2, SCALE_8, 0));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x0000F800));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0x00FC0000));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch3), common_x64_imm32(0xF8000000));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch3));

      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
      common_x64_shr(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(5));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x07000700));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));

      common_x64_shr(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm8(6));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0x00030000));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
    }
    common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x000000FF));
    common_x64_swap_and_store(&m_code.emit, 32, common_x64_mdisp(dst_reg, m_dst_ofs), scratch1,
                              nullptr);
    load_bytes = 2;
    break;

  case COLOR_FORMAT_RGBA4444:
    //                   RRRRGGGG BBBBAAAA
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_x64_load_and_swap(&m_code.emit, 16, scratch1, data, false, nullptr);
    if (cpu_info.bBMI2FastParallelBitOps)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0x0F0F0F0F));
      common_x64_pdep(&m_code.emit, 32, scratch1, scratch1, common_x64_r(scratch2));
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
      common_x64_shl(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(8));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x00FF00FF));

      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
      common_x64_shl(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(4));
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x0F0F0F0F));
    }
    common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
    common_x64_shl(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(4));
    common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
    common_x64_swap_and_store(&m_code.emit, 32, common_x64_mdisp(dst_reg, m_dst_ofs), scratch1,
                              nullptr);
    load_bytes = 2;
    break;

  case COLOR_FORMAT_RGBA6666:
    //          RRRRRRGG GGGGBBBB BBAAAAAA
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_x64_oparg_add_mem_offset(
        &data, -1);  // subtract one from address so we can use a 32bit load and bswap
    common_x64_load_and_swap(&m_code.emit, 32, scratch1, data, false, nullptr);
    if (cpu_info.bBMI2FastParallelBitOps)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_imm32(0xFCFCFCFC));
      common_x64_pdep(&m_code.emit, 32, scratch1, scratch1, common_x64_r(scratch2));
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
    }
    else
    {
      common_x64_lea(
          &m_code.emit, 32, scratch2,
          common_x64_mscaled(scratch1, SCALE_4, 0));  // ______RR RRRRGGGG GGBBBBBB AAAAAA__
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch2),
                     common_x64_imm32(0x00003FFC));  // ________ ________ __BBBBBB AAAAAA__
      common_x64_shl(&m_code.emit, 32, common_x64_r(scratch1),
                     common_x64_imm8(6));  // __RRRRRR GGGGGGBB BBBBAAAA AA______
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1),
                     common_x64_imm32(0x3FFC0000));  // __RRRRRR GGGGGG__ ________ ________
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1),
                    common_x64_r(scratch2));  // __RRRRRR GGGGGG__ __BBBBBB AAAAAA__

      common_x64_lea(
          &m_code.emit, 32, scratch2,
          common_x64_mscaled(scratch1, SCALE_4, 0));  // RRRRRRGG GGGG____ BBBBBBAA AAAA____
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch2),
                     common_x64_imm32(0xFC00FC00));  // RRRRRR__ ________ BBBBBB__ ________
      common_x64_and(&m_code.emit, 32, common_x64_r(scratch1),
                     common_x64_imm32(0x00FC00FC));  // ________ GGGGGG__ ________ AAAAAA__
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch1),
                    common_x64_r(scratch2));  // RRRRRR__ GGGGGG__ BBBBBB__ AAAAAA__
      common_x64_mov(&m_code.emit, 32, common_x64_r(scratch2), common_x64_r(scratch1));
    }
    common_x64_shr(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(6));
    common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm32(0x03030303));
    common_x64_or(&m_code.emit, 32, common_x64_r(scratch1), common_x64_r(scratch2));
    common_x64_swap_and_store(&m_code.emit, 32, common_x64_mdisp(dst_reg, m_dst_ofs), scratch1,
                              nullptr);
    load_bytes = 3;
    break;
  }
  if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
    m_src_ofs += load_bytes;
}

void VertexLoaderX64::GenerateVertexLoader()
{
  u32 regs = COMMON_BIT(src_reg) | COMMON_BIT(dst_reg) | COMMON_BIT(scratch1) |
             COMMON_BIT(scratch2) | COMMON_BIT(scratch3) | COMMON_BIT(remaining_reg) |
             COMMON_BIT(skipped_reg) | COMMON_BIT(base_reg);
  regs &= ABI_ALL_CALLEE_SAVED;
  regs |= COMMON_BIT(RBP);  // Give us a stack frame
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, regs, 0, 0);

  // Backup count since we're going to count it down.
  common_x64_push(&m_code.emit, 32, common_x64_r(ABI_PARAM3));

  // ABI_PARAM3 is one of the lower registers, so free it for scratch2.
  // We also have it end at a value of 0, to simplify indexing for zfreeze;
  // this requires subtracting 1 at the start.
  common_x64_lea(&m_code.emit, 32, remaining_reg, common_x64_mdisp(ABI_PARAM3, -1));

  common_x64_mov(&m_code.emit, 64, common_x64_r(base_reg), common_x64_r(ABI_PARAM4));

  if (vertex_component_is_indexed(m_VtxDesc.low.Position))
    common_x64_xor(&m_code.emit, 32, common_x64_r(skipped_reg), common_x64_r(skipped_reg));

  // TODO: load constants into registers outside the main loop

  const u8* loop_start = common_x64_get_code_ptr(&m_code.emit);

  if (m_VtxDesc.low.PosMatIdx)
  {
    common_x64_movzx(&m_code.emit, 32, 8, scratch1, common_x64_mdisp(src_reg, m_src_ofs));
    common_x64_and(&m_code.emit, 32, common_x64_r(scratch1), common_x64_imm8(0x3F));
    common_x64_mov(&m_code.emit, 32, common_x64_mdisp(dst_reg, m_dst_ofs), common_x64_r(scratch1));

    // zfreeze
    common_x64_cmp(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_imm8(3));
    x64_fixup_branch_t dont_store = common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_SHORT);
    common_x64_mov(
        &m_code.emit, 32,
        MPIC(&VertexLoaderManager::position_matrix_index_cache[0], remaining_reg, SCALE_4),
        common_x64_r(scratch1));
    common_x64_set_jump_target(&m_code.emit, dont_store);

    m_native_vtx_decl.posmtx.components = 4;
    m_native_vtx_decl.posmtx.enable = true;
    m_native_vtx_decl.posmtx.offset = m_dst_ofs;
    m_native_vtx_decl.posmtx.type = COMPONENT_FORMAT_UBYTE;
    m_native_vtx_decl.posmtx.integer = true;
    m_src_ofs += sizeof(u8);
    m_dst_ofs += sizeof(u32);
  }

  u32 texmatidx_ofs[8];
  for (size_t i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    if (vtx_desc_tex_matrix_index(m_VtxDesc, i))
      texmatidx_ofs[i] = m_src_ofs++;
  }

  x64_oparg_t data = GetVertexAddr(CP_ARRAY_POSITION, m_VtxDesc.low.Position);
  int pos_elements = m_VtxAttr.g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;
  ReadVertex(data, m_VtxDesc.low.Position, m_VtxAttr.g0.PosFormat, pos_elements, pos_elements,
             m_VtxAttr.g0.ByteDequant, m_VtxAttr.g0.PosFrac, &m_native_vtx_decl.position);

  if (m_VtxDesc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
  {
    static constexpr u8 SCALE_MAP[8] = {7, 6, 15, 14, 0, 0, 0, 0};  // by ComponentFormat
    const u8 scaling_exponent = SCALE_MAP[u32(m_VtxAttr.g0.NormalFormat)];

    // Normal
    data = GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal);
    ReadVertex(data, m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true, scaling_exponent,
               &m_native_vtx_decl.normals[0]);

    if (m_VtxAttr.g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB)
    {
      const bool index3 =
          vertex_component_is_indexed(m_VtxDesc.low.Normal) && m_VtxAttr.g0.NormalIndex3;
      const int elem_size = component_format_size(m_VtxAttr.g0.NormalFormat);
      const int load_bytes = elem_size * 3;

      // Tangent
      // If in Index3 mode, and indexed components are used, replace the index with a new index.
      if (index3)
        data = GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal);
      // The tangent comes after the normal; even in index3 mode, this offset is applied.
      // Note that this is different from adding 1 to the index, as the stride for indices may be
      // different from the size of the tangent itself.
      common_x64_oparg_add_mem_offset(&data, load_bytes);

      ReadVertex(data, m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true,
                 scaling_exponent, &m_native_vtx_decl.normals[1]);

      // Undo the offset above so that data points to the normal instead of the tangent.
      // This way, we can add 2*elem_size below to always point to the binormal, even if we replace
      // data with a new index (which would point to the normal).
      common_x64_oparg_add_mem_offset(&data, -load_bytes);

      // Binormal
      if (index3)
        data = GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal);
      common_x64_oparg_add_mem_offset(&data, load_bytes * 2);

      ReadVertex(data, m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true,
                 scaling_exponent, &m_native_vtx_decl.normals[2]);
    }
  }

  for (u8 i = 0; i < VTX_DESC_COLORS; i++)
  {
    if (vtx_desc_color(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      data = GetVertexAddr(CP_ARRAY_COLOR0 + i, vtx_desc_color(m_VtxDesc, i));
      ReadColor(data, vtx_desc_color(m_VtxDesc, i), vat_color_format(&m_VtxAttr, i));
      m_native_vtx_decl.colors[i].components = 4;
      m_native_vtx_decl.colors[i].enable = true;
      m_native_vtx_decl.colors[i].offset = m_dst_ofs;
      m_native_vtx_decl.colors[i].type = COMPONENT_FORMAT_UBYTE;
      m_native_vtx_decl.colors[i].integer = false;
      m_dst_ofs += 4;
    }
  }

  for (u8 i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    int elements = vat_tex_elements(&m_VtxAttr, i) == TEX_COMPONENT_COUNT_ST ? 2 : 1;
    if (vtx_desc_tex_coord(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      data = GetVertexAddr(CP_ARRAY_TEXCOORD0 + i, vtx_desc_tex_coord(m_VtxDesc, i));
      u8 scaling_exponent = vat_tex_frac(&m_VtxAttr, i);
      ReadVertex(data, vtx_desc_tex_coord(m_VtxDesc, i), vat_tex_format(&m_VtxAttr, i), elements,
                 vtx_desc_tex_matrix_index(m_VtxDesc, i) ? 2 : elements, m_VtxAttr.g0.ByteDequant,
                 scaling_exponent, &m_native_vtx_decl.texcoords[i]);
    }
    if (vtx_desc_tex_matrix_index(m_VtxDesc, i))
    {
      m_native_vtx_decl.texcoords[i].components = 3;
      m_native_vtx_decl.texcoords[i].enable = true;
      m_native_vtx_decl.texcoords[i].type = COMPONENT_FORMAT_FLOAT;
      m_native_vtx_decl.texcoords[i].integer = false;
      common_x64_movzx(&m_code.emit, 64, 8, scratch1, common_x64_mdisp(src_reg, texmatidx_ofs[i]));
      if (vtx_desc_tex_coord(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
        common_x64_cvtsi2ss(&m_code.emit, XMM0, common_x64_r(scratch1));
        common_x64_movss_mr(&m_code.emit, common_x64_mdisp(dst_reg, m_dst_ofs), XMM0);
        m_dst_ofs += sizeof(float);
      }
      else
      {
        m_native_vtx_decl.texcoords[i].offset = m_dst_ofs;
        common_x64_pxor(&m_code.emit, XMM0, common_x64_r(XMM0));
        common_x64_cvtsi2ss(&m_code.emit, XMM0, common_x64_r(scratch1));
        common_x64_shufps(&m_code.emit, XMM0, common_x64_r(XMM0), 0x45);  // 000X -> 0X00
        common_x64_movups_mr(&m_code.emit, common_x64_mdisp(dst_reg, m_dst_ofs), XMM0);
        m_dst_ofs += sizeof(float) * 3;
      }
    }
  }

  // Prepare for the next vertex.
  common_x64_add(&m_code.emit, 64, common_x64_r(dst_reg), common_x64_imm32(m_dst_ofs));
  const u8* cont = common_x64_get_code_ptr(&m_code.emit);
  common_x64_add(&m_code.emit, 64, common_x64_r(src_reg), common_x64_imm32(m_src_ofs));

  common_x64_sub(&m_code.emit, 32, common_x64_r(remaining_reg), common_x64_imm8(1));
  common_x64_j_cc_to(&m_code.emit, CC_AE, loop_start);

  // Get the original count.
  common_x64_pop(&m_code.emit, 32, common_x64_r(ABI_RETURN));

  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, regs, 0, 0);

  if (vertex_component_is_indexed(m_VtxDesc.low.Position))
  {
    common_x64_sub(&m_code.emit, 32, common_x64_r(ABI_RETURN), common_x64_r(skipped_reg));
    common_x64_ret(&m_code.emit);

    common_x64_set_jump_target(&m_code.emit, m_skip_vertex);
    common_x64_add(&m_code.emit, 32, common_x64_r(skipped_reg), common_x64_imm8(1));
    common_x64_jmp(&m_code.emit, cont, false);
  }
  else
  {
    common_x64_ret(&m_code.emit);
  }

  ASSERT_MSG(VIDEO, m_vertex_size == m_src_ofs,
             "Vertex size from vertex loader (%u) does not match expected vertex size (%u)!\nVtx "
             "desc: %08x %08x\nVtx attr: %08x %08x %08x",
             m_src_ofs, m_vertex_size, m_VtxDesc.low.Hex, m_VtxDesc.high.Hex, m_VtxAttr.g0.Hex,
             m_VtxAttr.g1.Hex, m_VtxAttr.g2.Hex);
  m_native_vtx_decl.stride = m_dst_ofs;
}

int VertexLoaderX64::RunVertices(const u8* src, u8* dst, int count)
{
  m_numLoadedVertices += count;
  return ((int (*)(const u8* src, u8* dst, int count, const void* base))m_code.region)(
      src, dst, count, memory_base_ptr);
}
