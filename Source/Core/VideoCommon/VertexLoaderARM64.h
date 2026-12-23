// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <utility>

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"
#include "Common/ObjectPool.h"
#include "VideoCommon/VertexLoaderBase.h"

enum class VertexComponentFormat : u32;
enum class ComponentFormat : u32;
enum class ColorFormat : u32;
enum class CPArray : u8;

class VertexLoaderARM64 : public VertexLoaderBase
{
public:
  VertexLoaderARM64(const TVtxDesc& vtx_desc, const VAT& vtx_att);
  ~VertexLoaderARM64()
  {
    if (m_code.region)
      common_arm64_block_free_code_space(&m_code);
  }
  /* from the class's pool (VertexLoaderPoolsCreate) */
  OBJECT_POOL_MEMBERS

  int RunVertices(const u8* src, u8* dst, int count);

private:
  arm64_code_block_t m_code{};
  u32 m_src_ofs = 0;
  u32 m_dst_ofs = 0;
  arm64_fixup_branch_t m_skip_vertex;
  void GetVertexAddr(CPArray array, VertexComponentFormat attribute, ARM64Reg* reg, u32* offset);
  void ReadVertex(VertexComponentFormat attribute, ComponentFormat format, int count_in,
                  int count_out, bool dequantize, u8 scaling_exponent,
                  AttributeFormat* native_format, ARM64Reg reg, u32 offset);
  void ReadColor(VertexComponentFormat attribute, ColorFormat format, ARM64Reg reg, u32 offset);
  void GenerateVertexLoader();
};
