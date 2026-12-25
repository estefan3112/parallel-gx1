// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexLoaderARM64.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoaderManager.h"

constexpr ARM64Reg src_reg = ARM64_REG_X0;
constexpr ARM64Reg dst_reg = ARM64_REG_X1;
constexpr ARM64Reg remaining_reg = ARM64_REG_W2;
constexpr ARM64Reg skipped_reg = ARM64_REG_W17;
constexpr ARM64Reg scratch1_reg = ARM64_REG_W16;
constexpr ARM64Reg scratch2_reg = ARM64_REG_W15;
constexpr ARM64Reg scratch3_reg = ARM64_REG_W14;
constexpr ARM64Reg saved_count = ARM64_REG_W12;

constexpr ARM64Reg stride_reg = ARM64_REG_X11;
constexpr ARM64Reg arraybase_reg = ARM64_REG_X10;
constexpr ARM64Reg scale_reg = ARM64_REG_X9;

static constexpr int GetLoadSize(int load_bytes)
{
  if (load_bytes == 1)
    return 1;
  else if (load_bytes <= 2)
    return 2;
  else if (load_bytes <= 4)
    return 4;
  else if (load_bytes <= 8)
    return 8;
  else
    return 16;
}

alignas(16) static const float scale_factors[] = {
    1.0 / (1ULL << 0),  1.0 / (1ULL << 1),  1.0 / (1ULL << 2),  1.0 / (1ULL << 3),
    1.0 / (1ULL << 4),  1.0 / (1ULL << 5),  1.0 / (1ULL << 6),  1.0 / (1ULL << 7),
    1.0 / (1ULL << 8),  1.0 / (1ULL << 9),  1.0 / (1ULL << 10), 1.0 / (1ULL << 11),
    1.0 / (1ULL << 12), 1.0 / (1ULL << 13), 1.0 / (1ULL << 14), 1.0 / (1ULL << 15),
    1.0 / (1ULL << 16), 1.0 / (1ULL << 17), 1.0 / (1ULL << 18), 1.0 / (1ULL << 19),
    1.0 / (1ULL << 20), 1.0 / (1ULL << 21), 1.0 / (1ULL << 22), 1.0 / (1ULL << 23),
    1.0 / (1ULL << 24), 1.0 / (1ULL << 25), 1.0 / (1ULL << 26), 1.0 / (1ULL << 27),
    1.0 / (1ULL << 28), 1.0 / (1ULL << 29), 1.0 / (1ULL << 30), 1.0 / (1ULL << 31),
};

OBJECT_POOL_DEFINE(VertexLoaderARM64, 64)

VertexLoaderARM64::VertexLoaderARM64(const TVtxDesc& vtx_desc, const VAT& vtx_att)
    : VertexLoaderBase(vtx_desc, vtx_att, true)
{
  common_arm64_block_alloc_code_space(&m_code, 4096);
  common_jit_page_write_enable_execute_disable(m_code.region);
  common_arm64_block_clear_code_space(&m_code);
  GenerateVertexLoader();
  common_arm64_block_write_protect(&m_code, true);
  common_jit_page_write_disable_execute_enable(m_code.region);
}

// Gives the register to use as the base and an offset from that register.
// For indexed attributes, the index is read into scratch1_reg, and then scratch1_reg with no offset
// is given. For direct attributes, an offset from src_reg is given.
void VertexLoaderARM64::GetVertexAddr(CPArray array, VertexComponentFormat attribute, ARM64Reg* reg,
                                      u32* offset)
{
  if (vertex_component_is_indexed(attribute))
  {
    if (attribute == VERTEX_COMPONENT_FORMAT_INDEX8)
    {
      common_arm64_ldurb(&m_code.emit, scratch1_reg, src_reg, m_src_ofs);
      m_src_ofs += 1;
    }
    else  // Index16
    {
      common_arm64_ldurh(&m_code.emit, scratch1_reg, src_reg, m_src_ofs);
      m_src_ofs += 2;
      common_arm64_rev16(&m_code.emit, scratch1_reg, scratch1_reg);
    }

    if (array == CP_ARRAY_POSITION)
    {
      common_arm64_eor_imm(&m_code.emit, scratch2_reg, scratch1_reg,
                           attribute == VERTEX_COMPONENT_FORMAT_INDEX8 ?
                               common_arm64_logical_imm(0xFF, ARM64_GPR_B32) :
                               common_arm64_logical_imm(0xFFFF, ARM64_GPR_B32));
      m_skip_vertex = common_arm64_cbz(&m_code.emit, scratch2_reg);
    }

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch2_reg, stride_reg,
                     static_cast<u8>(array) * 4);
    common_arm64_mul(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg);

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED,
                     common_arm64_encode_reg_to_64(scratch2_reg), arraybase_reg,
                     static_cast<u8>(array) * 8);
    common_arm64_add(&m_code.emit, common_arm64_encode_reg_to_64(scratch1_reg),
                     common_arm64_encode_reg_to_64(scratch1_reg),
                     common_arm64_encode_reg_to_64(scratch2_reg));
    *reg = common_arm64_encode_reg_to_64(scratch1_reg);
    *offset = 0;
  }
  else
  {
    *reg = src_reg;
    *offset = m_src_ofs;
  }
}

void VertexLoaderARM64::ReadVertex(VertexComponentFormat attribute, ComponentFormat format,
                                   int count_in, int count_out, bool dequantize,
                                   u8 scaling_exponent, struct gfx_attribute* native_format,
                                   ARM64Reg reg, u32 offset)
{
  ARM64Reg coords = count_in == 3 ? ARM64_REG_Q31 : ARM64_REG_D31;
  ARM64Reg scale = count_in == 3 ? ARM64_REG_Q30 : ARM64_REG_D30;

  int elem_size = component_format_size(format);
  int load_bytes = elem_size * count_in;
  int load_size = GetLoadSize(load_bytes);
  load_size <<= 3;

  common_arm64_fp_ldur(&m_code.emit, load_size, coords, reg, offset);

  if (format < COMPONENT_FORMAT_FLOAT)
  {
    // Extend and convert to float
    switch (format)
    {
    case COMPONENT_FORMAT_UBYTE:
      common_arm64_fp_uxtl(&m_code.emit, 8, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      common_arm64_fp_uxtl(&m_code.emit, 16, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      break;
    case COMPONENT_FORMAT_BYTE:
      common_arm64_fp_sxtl(&m_code.emit, 8, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      common_arm64_fp_sxtl(&m_code.emit, 16, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      break;
    case COMPONENT_FORMAT_USHORT:
      common_arm64_fp_rev16(&m_code.emit, 8, common_arm64_encode_reg_to_double(coords),
                            common_arm64_encode_reg_to_double(coords));
      common_arm64_fp_uxtl(&m_code.emit, 16, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      break;
    case COMPONENT_FORMAT_SHORT:
      common_arm64_fp_rev16(&m_code.emit, 8, common_arm64_encode_reg_to_double(coords),
                            common_arm64_encode_reg_to_double(coords));
      common_arm64_fp_sxtl(&m_code.emit, 16, common_arm64_encode_reg_to_double(coords),
                           common_arm64_encode_reg_to_double(coords));
      break;
    default:
      // the float formats are not below Float
      break;
    }

    common_arm64_fp_scvtf_v(&m_code.emit, 32, coords, coords);

    if (dequantize && scaling_exponent)
    {
      common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, scale, scale_reg,
                          scaling_exponent * 4);
      common_arm64_fp_fmul_v_elem(&m_code.emit, 32, coords, coords, scale, 0);
    }
  }
  else
  {
    common_arm64_fp_rev32(&m_code.emit, 8, coords, coords);
  }

  const u32 write_size = count_out == 3 ? 128 : count_out * 32;
  common_arm64_fp_stur(&m_code.emit, write_size, coords, dst_reg, m_dst_ofs);

  // Z-Freeze
  if (native_format == &m_native_vtx_decl.position)
  {
    common_arm64_cmp_imm(&m_code.emit, remaining_reg, 3, false);
    arm64_fixup_branch_t dont_store = common_arm64_b_cc(&m_code.emit, CC_GE);
    common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(scratch2_reg),
                        (const void*)&VertexLoaderManager::position_cache[0]);
    common_arm64_fp_str_reg(&m_code.emit, 128, coords, common_arm64_encode_reg_to_64(scratch2_reg),
                            common_arm64_arith_option(remaining_reg, true));
    common_arm64_set_jump_target(&m_code.emit, dont_store);
  }
  else if (native_format == &m_native_vtx_decl.normals[0])
  {
    arm64_fixup_branch_t dont_store = common_arm64_cbnz(&m_code.emit, remaining_reg);
    common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(scratch2_reg),
                        &VertexLoaderManager::normal_cache[0]);
    common_arm64_fp_str(&m_code.emit, 128, ARM64_INDEX_UNSIGNED, coords,
                        common_arm64_encode_reg_to_64(scratch2_reg), 0);
    common_arm64_set_jump_target(&m_code.emit, dont_store);
  }
  else if (native_format == &m_native_vtx_decl.normals[1])
  {
    arm64_fixup_branch_t dont_store = common_arm64_cbnz(&m_code.emit, remaining_reg);
    common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(scratch2_reg),
                        &VertexLoaderManager::tangent_cache[0]);
    common_arm64_fp_str(&m_code.emit, 128, ARM64_INDEX_UNSIGNED, coords,
                        common_arm64_encode_reg_to_64(scratch2_reg), 0);
    common_arm64_set_jump_target(&m_code.emit, dont_store);
  }
  else if (native_format == &m_native_vtx_decl.normals[2])
  {
    arm64_fixup_branch_t dont_store = common_arm64_cbnz(&m_code.emit, remaining_reg);
    common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(scratch2_reg),
                        &VertexLoaderManager::binormal_cache[0]);
    common_arm64_fp_str(&m_code.emit, 128, ARM64_INDEX_UNSIGNED, coords,
                        common_arm64_encode_reg_to_64(scratch2_reg), 0);
    common_arm64_set_jump_target(&m_code.emit, dont_store);
  }

  native_format->components = count_out;
  native_format->enable = true;
  native_format->offset = m_dst_ofs;
  native_format->type = COMPONENT_FORMAT_FLOAT;
  native_format->integer = false;
  m_dst_ofs += sizeof(float) * count_out;

  if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
    m_src_ofs += load_bytes;
}

void VertexLoaderARM64::ReadColor(VertexComponentFormat attribute, ColorFormat format, ARM64Reg reg,
                                  u32 offset)
{
  int load_bytes = 0;
  switch (format)
  {
  case COLOR_FORMAT_RGB888:
  case COLOR_FORMAT_RGB888X:
  case COLOR_FORMAT_RGBA8888:
    common_arm64_ldur(&m_code.emit, scratch2_reg, reg, offset);

    if (format != COLOR_FORMAT_RGBA8888)
      common_arm64_orr_imm(&m_code.emit, scratch2_reg, scratch2_reg,
                           common_arm64_logical_imm(0xFF000000, ARM64_GPR_B32));
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch2_reg, dst_reg, m_dst_ofs);
    load_bytes = format == COLOR_FORMAT_RGB888 ? 3 : 4;
    break;

  case COLOR_FORMAT_RGB565:
    //                   RRRRRGGG GGGBBBBB
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_arm64_ldurh(&m_code.emit, scratch3_reg, reg, offset);

    common_arm64_rev16(&m_code.emit, scratch3_reg, scratch3_reg);

    // B
    common_arm64_and_imm(&m_code.emit, scratch2_reg, scratch3_reg,
                         common_arm64_logical_imm(0x1F, ARM64_GPR_B32));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, scratch2_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 5));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 16));

    // G
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 5, 10);
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 2));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, scratch2_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 6));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 8));

    // R
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 11, 15);
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 2));

    // A
    common_arm64_orr_imm(&m_code.emit, scratch1_reg, scratch1_reg,
                         common_arm64_logical_imm(0xFF000000, ARM64_GPR_B32));

    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch1_reg, dst_reg, m_dst_ofs);
    load_bytes = 2;
    break;

  case COLOR_FORMAT_RGBA4444:
    //                   BBBBAAAA RRRRGGGG
    //           REV16 - RRRRGGGG BBBBAAAA
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_arm64_ldurh(&m_code.emit, scratch3_reg, reg, offset);

    // R
    common_arm64_ubfm(&m_code.emit, scratch1_reg, scratch3_reg, 4, 7);

    // G
    common_arm64_and_imm(&m_code.emit, scratch2_reg, scratch3_reg,
                         common_arm64_logical_imm(0xF, ARM64_GPR_B32));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 8));

    // B
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 12, 15);
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 16));

    // A
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 8, 11);
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 24));

    // Final duplication
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch1_reg,
                         common_arm64_arith_option_shift(scratch1_reg, ARM64_SHIFT_LSL, 4));

    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch1_reg, dst_reg, m_dst_ofs);
    load_bytes = 2;
    break;

  case COLOR_FORMAT_RGBA6666:
    //          RRRRRRGG GGGGBBBB BBAAAAAA
    // AAAAAAAA BBBBBBBB GGGGGGGG RRRRRRRR
    common_arm64_ldur(&m_code.emit, scratch3_reg, reg, offset - 1);

    common_arm64_rev32(&m_code.emit, scratch3_reg, scratch3_reg);

    // A
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 0, 5);
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 2));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, scratch2_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 6));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 24));

    // B
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 6, 11);
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 2));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, scratch2_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 6));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 16));

    // G
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 12, 17);
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, ARM64_REG_WSP, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 2));
    common_arm64_orr_opt(&m_code.emit, scratch2_reg, scratch2_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 6));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 8));

    // R
    common_arm64_ubfm(&m_code.emit, scratch2_reg, scratch3_reg, 18, 23);
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSL, 2));
    common_arm64_orr_opt(&m_code.emit, scratch1_reg, scratch1_reg, scratch2_reg,
                         common_arm64_arith_option_shift(scratch2_reg, ARM64_SHIFT_LSR, 4));

    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch1_reg, dst_reg, m_dst_ofs);

    load_bytes = 3;
    break;
  }
  if (attribute == VERTEX_COMPONENT_FORMAT_DIRECT)
    m_src_ofs += load_bytes;
}

void VertexLoaderARM64::GenerateVertexLoader()
{
  // The largest input vertex (with the position matrix index and all texture matrix indices
  // enabled, and all components set as direct) is 129 bytes (corresponding to a 156-byte
  // output). This is small enough that we can always use the unscaled load/store instructions
  // (which allow an offset from -256 to +255).
  ASSERT(m_vertex_size <= 255);

  // R0 - Source pointer
  // R1 - Destination pointer
  // R2 - Count
  // R30 - LR
  //
  // R0 return how many
  //
  // Registers we don't have to worry about saving
  // R9-R17 are caller saved temporaries
  // R18 is a temporary or platform specific register(iOS)
  //
  // VFP registers
  // We can touch all except v8-v15
  // If we need to use those, we need to retain the lower 64bits(!) of the register

  bool has_tc = false;
  bool has_tc_scale = false;
  for (size_t i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    has_tc |= vtx_desc_tex_coord(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;
    has_tc_scale |= (vat_tex_frac(&m_VtxAttr, i) != 0);
  }

  bool need_scale = (m_VtxAttr.g0.ByteDequant && m_VtxAttr.g0.PosFrac) ||
                    (has_tc && has_tc_scale) ||
                    (m_VtxDesc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT);

  common_arm64_align_code16(&m_code.emit);
  if (vertex_component_is_indexed(m_VtxDesc.low.Position))
    common_arm64_mov(&m_code.emit, skipped_reg, ARM64_REG_WZR);
  common_arm64_add_imm(&m_code.emit, saved_count, remaining_reg, 1, false);

  common_arm64_movp2r(&m_code.emit, stride_reg, g_main_cp_state.array_strides);
  common_arm64_movp2r(&m_code.emit, arraybase_reg, VertexLoaderManager::cached_arraybases);

  if (need_scale)
    common_arm64_movp2r(&m_code.emit, scale_reg, scale_factors);

  const u8* loop_start = common_arm64_get_code_ptr(&m_code.emit);

  if (m_VtxDesc.low.PosMatIdx)
  {
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch1_reg, src_reg, m_src_ofs);
    common_arm64_and_imm(&m_code.emit, scratch1_reg, scratch1_reg,
                         common_arm64_logical_imm(0x3F, ARM64_GPR_B32));
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch1_reg, dst_reg, m_dst_ofs);

    // Z-Freeze
    common_arm64_cmp_imm(&m_code.emit, remaining_reg, 3, false);
    arm64_fixup_branch_t dont_store = common_arm64_b_cc(&m_code.emit, CC_GE);
    common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(scratch2_reg),
                        &VertexLoaderManager::position_matrix_index_cache[0]);
    common_arm64_str_reg(&m_code.emit, scratch1_reg, common_arm64_encode_reg_to_64(scratch2_reg),
                         common_arm64_arith_option(remaining_reg, true));
    common_arm64_set_jump_target(&m_code.emit, dont_store);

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

  // Position
  {
    const int pos_elements = m_VtxAttr.g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;

    ARM64Reg reg;
    u32 offset;
    GetVertexAddr(CP_ARRAY_POSITION, m_VtxDesc.low.Position, &reg, &offset);
    ReadVertex(m_VtxDesc.low.Position, m_VtxAttr.g0.PosFormat, pos_elements, pos_elements,
               m_VtxAttr.g0.ByteDequant, m_VtxAttr.g0.PosFrac, &m_native_vtx_decl.position, reg,
               offset);
  }

  if (m_VtxDesc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
  {
    static constexpr u8 SCALE_MAP[8] = {7, 6, 15, 14, 0, 0, 0, 0};  // by ComponentFormat
    const u8 scaling_exponent = SCALE_MAP[u32(m_VtxAttr.g0.NormalFormat)];

    // Normal
    ARM64Reg reg;
    u32 offset;
    GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal, &reg, &offset);
    ReadVertex(m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true, scaling_exponent,
               &m_native_vtx_decl.normals[0], reg, offset);

    if (m_VtxAttr.g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB)
    {
      const bool index3 =
          vertex_component_is_indexed(m_VtxDesc.low.Normal) && m_VtxAttr.g0.NormalIndex3;
      const int elem_size = component_format_size(m_VtxAttr.g0.NormalFormat);
      const int load_bytes = elem_size * 3;

      // Tangent
      // If in Index3 mode, and indexed components are used, replace the index with a new index.
      if (index3)
        GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal, &reg, &offset);
      // The tangent comes after the normal; even in index3 mode, an extra offset of load_bytes is
      // applied. Note that this is different from adding 1 to the index, as the stride for indices
      // may be different from the size of the tangent itself.
      ReadVertex(m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true, scaling_exponent,
                 &m_native_vtx_decl.normals[1], reg, offset + load_bytes);
      // Binormal
      if (index3)
        GetVertexAddr(CP_ARRAY_NORMAL, m_VtxDesc.low.Normal, &reg, &offset);
      ReadVertex(m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat, 3, 3, true, scaling_exponent,
                 &m_native_vtx_decl.normals[2], reg, offset + load_bytes * 2);
    }
  }

  for (u8 i = 0; i < VTX_DESC_COLORS; i++)
  {
    m_native_vtx_decl.colors[i].components = 4;
    m_native_vtx_decl.colors[i].type = COMPONENT_FORMAT_UBYTE;
    m_native_vtx_decl.colors[i].integer = false;

    if (vtx_desc_color(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      ARM64Reg reg;
      u32 offset;
      GetVertexAddr(CP_ARRAY_COLOR0 + i, vtx_desc_color(m_VtxDesc, i), &reg, &offset);
      ReadColor(vtx_desc_color(m_VtxDesc, i), vat_color_format(&m_VtxAttr, i), reg, offset);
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
    m_native_vtx_decl.texcoords[i].offset = m_dst_ofs;
    m_native_vtx_decl.texcoords[i].type = COMPONENT_FORMAT_FLOAT;
    m_native_vtx_decl.texcoords[i].integer = false;

    const int elements = vat_tex_elements(&m_VtxAttr, i) == TEX_COMPONENT_COUNT_S ? 1 : 2;
    if (vtx_desc_tex_coord(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      ARM64Reg reg;
      u32 offset;
      GetVertexAddr(CP_ARRAY_TEXCOORD0 + i, vtx_desc_tex_coord(m_VtxDesc, i), &reg, &offset);
      u8 scaling_exponent = vat_tex_frac(&m_VtxAttr, i);
      ReadVertex(vtx_desc_tex_coord(m_VtxDesc, i), vat_tex_format(&m_VtxAttr, i), elements,
                 vtx_desc_tex_matrix_index(m_VtxDesc, i) ? 2 : elements, m_VtxAttr.g0.ByteDequant,
                 scaling_exponent, &m_native_vtx_decl.texcoords[i], reg, offset);
    }
    if (vtx_desc_tex_matrix_index(m_VtxDesc, i))
    {
      m_native_vtx_decl.texcoords[i].components = 3;
      m_native_vtx_decl.texcoords[i].enable = true;
      m_native_vtx_decl.texcoords[i].type = COMPONENT_FORMAT_FLOAT;
      m_native_vtx_decl.texcoords[i].integer = false;

      common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch2_reg, src_reg,
                        texmatidx_ofs[i]);
      common_arm64_fp_ucvtf(&m_code.emit, ARM64_REG_S31, scratch2_reg);

      if (vtx_desc_tex_coord(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
        common_arm64_fp_str(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D31, dst_reg,
                            m_dst_ofs);
        m_dst_ofs += sizeof(float);
      }
      else
      {
        m_native_vtx_decl.texcoords[i].offset = m_dst_ofs;

        common_arm64_stur(&m_code.emit, ARM64_REG_SP, dst_reg, m_dst_ofs);
        common_arm64_fp_str(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D31, dst_reg,
                            m_dst_ofs + 8);

        m_dst_ofs += sizeof(float) * 3;
      }
    }
  }

  // Prepare for the next vertex.
  common_arm64_add_imm(&m_code.emit, dst_reg, dst_reg, m_dst_ofs, false);
  const u8* cont = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_add_imm(&m_code.emit, src_reg, src_reg, m_src_ofs, false);

  common_arm64_subs_imm(&m_code.emit, remaining_reg, remaining_reg, 1, false);
  common_arm64_b_cc_to(&m_code.emit, CCFlags::CC_GE, loop_start);

  if (vertex_component_is_indexed(m_VtxDesc.low.Position))
  {
    common_arm64_sub(&m_code.emit, ARM64_REG_W0, saved_count, skipped_reg);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);

    common_arm64_set_jump_target(&m_code.emit, m_skip_vertex);
    common_arm64_add_imm(&m_code.emit, skipped_reg, skipped_reg, 1, false);
    common_arm64_b_to(&m_code.emit, cont);
  }
  else
  {
    common_arm64_mov(&m_code.emit, ARM64_REG_W0, saved_count);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }

  common_arm64_flush_icache(&m_code.emit);

  ASSERT_MSG(VIDEO, m_vertex_size == m_src_ofs,
             "Vertex size from vertex loader (%u) does not match expected vertex size (%u)!\nVtx "
             "desc: %08x %08x\nVtx attr: %08x %08x %08x",
             m_src_ofs, m_vertex_size, m_VtxDesc.low.Hex, m_VtxDesc.high.Hex, m_VtxAttr.g0.Hex,
             m_VtxAttr.g1.Hex, m_VtxAttr.g2.Hex);
  m_native_vtx_decl.stride = m_dst_ofs;
}

int VertexLoaderARM64::RunVertices(const u8* src, u8* dst, int count)
{
  m_numLoadedVertices += count;
  return ((int (*)(const u8* src, u8* dst, int count))m_code.region)(src, dst, count - 1);
}
