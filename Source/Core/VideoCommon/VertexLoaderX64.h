// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/ObjectPool.h"
#include "Common/x64Emitter.h"
#include "VideoCommon/VertexLoaderBase.h"

enum class VertexComponentFormat : u32;
enum class ComponentFormat : u32;
enum class ColorFormat : u32;
enum class CPArray : u8;

class VertexLoaderX64 : public VertexLoaderBase
{
public:
  VertexLoaderX64(const TVtxDesc& vtx_desc, const VAT& vtx_att);
  ~VertexLoaderX64()
  {
    if (m_code.region)
      common_x64_block_free_code_space(&m_code);
  }
  /* from the class's pool (VertexLoaderPoolsCreate) */
  OBJECT_POOL_MEMBERS

  int RunVertices(const u8* src, u8* dst, int count);

private:
  x64_code_block_t m_code{};
  u32 m_src_ofs = 0;
  u32 m_dst_ofs = 0;
  x64_fixup_branch_t m_skip_vertex;
  x64_oparg_t GetVertexAddr(CPArray array, VertexComponentFormat attribute);
  void ReadVertex(x64_oparg_t data, VertexComponentFormat attribute, ComponentFormat format,
                  int count_in, int count_out, bool dequantize, u8 scaling_exponent,
                  AttributeFormat* native_format);
  void ReadColor(x64_oparg_t data, VertexComponentFormat attribute, ColorFormat format);
  void GenerateVertexLoader();
};
