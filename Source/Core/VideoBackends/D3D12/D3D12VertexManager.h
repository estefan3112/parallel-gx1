// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoCommon/VertexManagerBase.h"

namespace DX12
{
class VertexManager final : public VertexManagerBase
{
public:
  VertexManager();
  ~VertexManager();

  bool Initialize();

  void UploadUtilityUniforms(const void* uniforms, u32 uniforms_size);
  bool UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                         u32* out_offset);
  bool UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format, u32* out_offset,
                         const void* palette_data, u32 palette_size,
                         TexelBufferFormat palette_format, u32* out_palette_offset);

  /* what the backend interface calls (VideoCommon/GfxBackend.h) */
public:
  void ResetBuffer(u32 vertex_stride);
  void CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices, u32* out_base_vertex,
                    u32* out_base_index);
  void UploadUniforms();

  void UpdateVertexShaderConstants();
  void UpdateGeometryShaderConstants();
  void UpdatePixelShaderConstants();

  // Allocates storage in the uniform buffer of the specified size. If this storage cannot be
  // allocated immediately, the current command buffer will be submitted and all stage's
  // constants will be re-uploaded. false will be returned in this case, otherwise true.
  bool ReserveConstantStorage();
  void UploadAllConstants();

  dx12_stream_buffer m_vertex_stream_buffer = {};
  dx12_stream_buffer m_index_stream_buffer = {};
  dx12_stream_buffer m_uniform_stream_buffer = {};
  dx12_stream_buffer m_texel_stream_buffer = {};
  dx12_descriptor_handle m_texel_buffer_views[NUM_TEXEL_BUFFER_FORMATS] = {};
  dx12_descriptor_handle m_vertex_srv = {};
};

}  // namespace DX12
