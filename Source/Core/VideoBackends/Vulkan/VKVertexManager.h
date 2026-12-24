// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <vector>

#include "Common/CommonTypes.h"
#include "VideoBackends/Vulkan/StreamBuffer.h"
#include "VideoBackends/Vulkan/VulkanLoader.h"
#include "VideoCommon/VertexManagerBase.h"

namespace Vulkan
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
  /* the draw's motion vector block, lent in the uniform stream buffer, then bound */
  float (*MapMotionVectors(u32 size))[4];
  void CommitMotionVectors(u32 size);
  void UploadUniforms();

  void DestroyTexelBufferViews();

  void UpdateVertexShaderConstants();
  void UpdateGeometryShaderConstants();
  void UpdatePixelShaderConstants();

  // Allocates storage in the uniform buffer of the specified size. If this storage cannot be
  // allocated immediately, the current command buffer will be submitted and all stage's
  // constants will be re-uploaded. false will be returned in this case, otherwise true.
  bool ReserveConstantStorage();
  void UploadAllConstants();

  vulkan_stream_buffer_t m_vertex_stream_buffer = {};
  vulkan_stream_buffer_t m_index_stream_buffer = {};
  vulkan_stream_buffer_t m_uniform_stream_buffer = {};
  vulkan_stream_buffer_t m_texel_stream_buffer = {};
  VkBufferView m_texel_buffer_views[NUM_TEXEL_BUFFER_FORMATS] = {};
  u32 m_uniform_buffer_reserve_size = 0;
};
}  // namespace Vulkan
