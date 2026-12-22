// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D12/D3D12VertexManager.h"

#include <retro_miscellaneous.h>

#include "Common/Align.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "Core/System.h"

#include "VideoBackends/D3D12/D3D12Gfx.h"
#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Heaps.h"

#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoConfig.h"

namespace DX12
{
VertexManager::VertexManager() = default;

VertexManager::~VertexManager()
{
  dx12_stream_buffer_destroy(&m_texel_stream_buffer);
  dx12_stream_buffer_destroy(&m_uniform_stream_buffer);
  dx12_stream_buffer_destroy(&m_index_stream_buffer);
  dx12_stream_buffer_destroy(&m_vertex_stream_buffer);
}

bool VertexManager::Initialize()
{
  if (!BaseInitialize())
    return false;

  dx12_stream_buffer_init(&m_vertex_stream_buffer);
  dx12_stream_buffer_init(&m_index_stream_buffer);
  dx12_stream_buffer_init(&m_uniform_stream_buffer);
  dx12_stream_buffer_init(&m_texel_stream_buffer);
  if (!dx12_stream_buffer_allocate(&m_vertex_stream_buffer, VERTEX_STREAM_BUFFER_SIZE, false) ||
      !dx12_stream_buffer_allocate(&m_index_stream_buffer, INDEX_STREAM_BUFFER_SIZE, false) ||
      !dx12_stream_buffer_allocate(&m_uniform_stream_buffer, UNIFORM_STREAM_BUFFER_SIZE, false) ||
      !dx12_stream_buffer_allocate(&m_texel_stream_buffer, TEXEL_STREAM_BUFFER_SIZE, false))
  {
    PanicAlert("Failed to allocate streaming buffers");
    return false;
  }

  // indexed by TexelBufferFormat
  static const DXGI_FORMAT format_mapping[NUM_TEXEL_BUFFER_FORMATS] = {
      DXGI_FORMAT_R8_UINT,
      DXGI_FORMAT_R16_UINT,
      DXGI_FORMAT_R8G8B8A8_UINT,
      DXGI_FORMAT_R32G32_UINT,
  };
  for (u32 i = 0; i < NUM_TEXEL_BUFFER_FORMATS; i++)
  {
    dx12_descriptor_handle& dh = m_texel_buffer_views[i];
    if (!dx12_descriptor_heap_allocate(g_dx_context->GetDescriptorHeapManager(), &dh))
    {
      PanicAlert("Failed to allocate descriptor for texel buffer");
      return false;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {format_mapping[i], D3D12_SRV_DIMENSION_BUFFER,
                                                D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    srv_desc.Buffer.NumElements =
        m_texel_stream_buffer.size / GetTexelBufferElementSize(static_cast<TexelBufferFormat>(i));
    g_dx_context->GetDevice()->CreateShaderResourceView(m_texel_stream_buffer.buffer, &srv_desc,
                                                        dh.cpu_handle);
  }

  if (!dx12_descriptor_heap_allocate(g_dx_context->GetDescriptorHeapManager(), &m_vertex_srv))
  {
    PanicAlert("Failed to allocate descriptor for vertex srv");
    return false;
  }

  D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {DXGI_FORMAT_R32_UINT, D3D12_SRV_DIMENSION_BUFFER,
                                              D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
  srv_desc.Buffer.NumElements = m_vertex_stream_buffer.size / sizeof(u32);
  g_dx_context->GetDevice()->CreateShaderResourceView(m_vertex_stream_buffer.buffer, &srv_desc,
                                                      m_vertex_srv.cpu_handle);

  UploadAllConstants();
  return true;
}

void VertexManager::ResetBuffer(u32 vertex_stride)
{
  // Attempt to allocate from buffers
  bool has_vbuffer_allocation =
      dx12_stream_buffer_reserve(&m_vertex_stream_buffer, MAXVBUFFERSIZE, vertex_stride);
  bool has_ibuffer_allocation =
      dx12_stream_buffer_reserve(&m_index_stream_buffer, MAXIBUFFERSIZE * sizeof(u16), sizeof(u16));
  if (!has_vbuffer_allocation || !has_ibuffer_allocation)
  {
    // Flush any pending commands first, so that we can wait on the fences
    WARN_LOG(VIDEO, "Executing command list while waiting for space in vertex/index buffer");
    Gfx::GetInstance()->ExecuteCommandList(false);

    // Attempt to allocate again, this may cause a fence wait
    if (!has_vbuffer_allocation)
      has_vbuffer_allocation =
          dx12_stream_buffer_reserve(&m_vertex_stream_buffer, MAXVBUFFERSIZE, vertex_stride);
    if (!has_ibuffer_allocation)
      has_ibuffer_allocation = dx12_stream_buffer_reserve(
          &m_index_stream_buffer, MAXIBUFFERSIZE * sizeof(u16), sizeof(u16));

    // If we still failed, that means the allocation was too large and will never succeed, so panic
    if (!has_vbuffer_allocation || !has_ibuffer_allocation)
      PanicAlert("Failed to allocate space in streaming buffers for pending draw");
  }

  // Update pointers
  m_base_buffer_pointer = m_vertex_stream_buffer.host_pointer;
  m_end_buffer_pointer =
      (m_vertex_stream_buffer.host_pointer + m_vertex_stream_buffer.current_offset) +
      MAXVBUFFERSIZE;
  m_cur_buffer_pointer =
      (m_vertex_stream_buffer.host_pointer + m_vertex_stream_buffer.current_offset);
  index_generator_start(&m_index_generator,
                        reinterpret_cast<u16*>((m_index_stream_buffer.host_pointer +
                                                m_index_stream_buffer.current_offset)));
}

void VertexManager::CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices,
                                 u32* out_base_vertex, u32* out_base_index)
{
  const u32 vertex_data_size = num_vertices * vertex_stride;
  const u32 index_data_size = num_indices * sizeof(u16);

  *out_base_vertex =
      vertex_stride > 0 ? (m_vertex_stream_buffer.current_offset / vertex_stride) : 0;
  *out_base_index = m_index_stream_buffer.current_offset / sizeof(u16);

  dx12_stream_buffer_commit(&m_vertex_stream_buffer, vertex_data_size);
  dx12_stream_buffer_commit(&m_index_stream_buffer, index_data_size);

  Gfx::GetInstance()->SetVertexBuffer(m_vertex_stream_buffer.gpu_pointer, m_vertex_srv.cpu_handle,
                                      vertex_stride, m_vertex_stream_buffer.size);
  Gfx::GetInstance()->SetIndexBuffer(m_index_stream_buffer.gpu_pointer, m_index_stream_buffer.size,
                                     DXGI_FORMAT_R16_UINT);
}

void VertexManager::UploadUniforms()
{
  UpdateVertexShaderConstants();
  UpdateGeometryShaderConstants();
  UpdatePixelShaderConstants();
}

void VertexManager::UpdateVertexShaderConstants()
{
  auto& system = Core::System::GetInstance();
  auto& vertex_shader_manager = system.GetVertexShaderManager();

  if (!vertex_shader_manager.dirty || !ReserveConstantStorage())
    return;

  Gfx::GetInstance()->SetConstantBuffer(
      1, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset),
              &vertex_shader_manager.constants, sizeof(VertexShaderConstants));
  dx12_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(VertexShaderConstants));
  vertex_shader_manager.dirty = false;
}

void VertexManager::UpdateGeometryShaderConstants()
{
  auto& system = Core::System::GetInstance();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();

  if (!geometry_shader_manager.dirty || !ReserveConstantStorage())
    return;

  Gfx::GetInstance()->SetConstantBuffer(
      3, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset),
              &geometry_shader_manager.constants, sizeof(GeometryShaderConstants));
  dx12_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(GeometryShaderConstants));
  geometry_shader_manager.dirty = false;
}

void VertexManager::UpdatePixelShaderConstants()
{
  auto& system = Core::System::GetInstance();
  auto& pixel_shader_manager = system.GetPixelShaderManager();

  if (!ReserveConstantStorage())
    return;

  if (pixel_shader_manager.dirty)
  {
    Gfx::GetInstance()->SetConstantBuffer(
        0, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
    std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset),
                &pixel_shader_manager.constants, sizeof(PixelShaderConstants));
    dx12_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(PixelShaderConstants));
    pixel_shader_manager.dirty = false;
  }
}

bool VertexManager::ReserveConstantStorage()
{
  static constexpr u32 reserve_size =
      static_cast<u32>(MAX(MAX(sizeof(PixelShaderConstants), sizeof(VertexShaderConstants)),
                           sizeof(GeometryShaderConstants)));
  if (dx12_stream_buffer_reserve(&m_uniform_stream_buffer, reserve_size,
                                 D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
  {
    return true;
  }

  // The only places that call constant updates are safe to have state restored.
  WARN_LOG(VIDEO, "Executing command list while waiting for space in uniform buffer");
  Gfx::GetInstance()->ExecuteCommandList(false);

  // Since we are on a new command buffer, all constants have been invalidated, and we need
  // to reupload them. We may as well do this now, since we're issuing a draw anyway.
  UploadAllConstants();
  return false;
}

void VertexManager::UploadAllConstants()
{
  auto& system = Core::System::GetInstance();
  auto& pixel_shader_manager = system.GetPixelShaderManager();

  // We are free to re-use parts of the buffer now since we're uploading all constants.
  const u32 pixel_constants_offset = 0;
  constexpr u32 vertex_constants_offset =
      Common::AlignUp(pixel_constants_offset + sizeof(PixelShaderConstants),
                      D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
  constexpr u32 geometry_constants_offset =
      Common::AlignUp(vertex_constants_offset + sizeof(VertexShaderConstants),
                      D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
  constexpr u32 allocation_size = geometry_constants_offset + sizeof(GeometryShaderConstants);

  // Allocate everything at once.
  // We should only be here if the buffer was full and a command buffer was submitted anyway.
  if (!dx12_stream_buffer_reserve(&m_uniform_stream_buffer, allocation_size,
                                  D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
  {
    PanicAlert("Failed to allocate space for constants in streaming buffer");
    return;
  }

  // Update bindings
  Gfx::GetInstance()->SetConstantBuffer(
      0, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset) +
             pixel_constants_offset);
  Gfx::GetInstance()->SetConstantBuffer(
      1, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset) +
             vertex_constants_offset);
  Gfx::GetInstance()->SetConstantBuffer(
      3, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset) +
             geometry_constants_offset);

  auto& vertex_shader_manager = system.GetVertexShaderManager();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();

  // Copy the actual data in
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset) +
                  pixel_constants_offset,
              &pixel_shader_manager.constants, sizeof(PixelShaderConstants));
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset) +
                  vertex_constants_offset,
              &vertex_shader_manager.constants, sizeof(VertexShaderConstants));
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset) +
                  geometry_constants_offset,
              &geometry_shader_manager.constants, sizeof(GeometryShaderConstants));
  // Finally, flush buffer memory after copying
  dx12_stream_buffer_commit(&m_uniform_stream_buffer, allocation_size);

  // Clear dirty flags
  vertex_shader_manager.dirty = false;
  geometry_shader_manager.dirty = false;
  pixel_shader_manager.dirty = false;
}

void VertexManager::UploadUtilityUniforms(const void* data, u32 data_size)
{
  InvalidateConstants();
  if (!dx12_stream_buffer_reserve(&m_uniform_stream_buffer, data_size,
                                  D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
  {
    WARN_LOG(VIDEO, "Executing command buffer while waiting for ext space in uniform buffer");
    Gfx::GetInstance()->ExecuteCommandList(false);
  }

  Gfx::GetInstance()->SetConstantBuffer(
      0, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
  Gfx::GetInstance()->SetConstantBuffer(
      1, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
  Gfx::GetInstance()->SetConstantBuffer(
      2, (m_uniform_stream_buffer.gpu_pointer + m_uniform_stream_buffer.current_offset));
  std::memcpy((m_uniform_stream_buffer.host_pointer + m_uniform_stream_buffer.current_offset), data,
              data_size);
  dx12_stream_buffer_commit(&m_uniform_stream_buffer, data_size);
}

bool VertexManager::UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                                      u32* out_offset)
{
  if (data_size > m_texel_stream_buffer.size)
    return false;

  const u32 elem_size = GetTexelBufferElementSize(format);
  if (!dx12_stream_buffer_reserve(&m_texel_stream_buffer, data_size, elem_size))
  {
    // Try submitting cmdbuffer.
    WARN_LOG(VIDEO, "Submitting command buffer while waiting for space in texel buffer");
    Gfx::GetInstance()->ExecuteCommandList(false);
    if (!dx12_stream_buffer_reserve(&m_texel_stream_buffer, data_size, elem_size))
    {
      PanicAlert("Failed to allocate %u bytes from texel buffer", data_size);
      return false;
    }
  }

  std::memcpy((m_texel_stream_buffer.host_pointer + m_texel_stream_buffer.current_offset), data,
              data_size);
  *out_offset = static_cast<u32>(m_texel_stream_buffer.current_offset) / elem_size;
  dx12_stream_buffer_commit(&m_texel_stream_buffer, data_size);
  Gfx::GetInstance()->SetTextureDescriptor(0, m_texel_buffer_views[format].cpu_handle);
  return true;
}

bool VertexManager::UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                                      u32* out_offset, const void* palette_data, u32 palette_size,
                                      TexelBufferFormat palette_format, u32* out_palette_offset)
{
  const u32 elem_size = GetTexelBufferElementSize(format);
  const u32 palette_elem_size = GetTexelBufferElementSize(palette_format);
  const u32 reserve_size = data_size + palette_size + palette_elem_size;
  if (reserve_size > m_texel_stream_buffer.size)
    return false;

  if (!dx12_stream_buffer_reserve(&m_texel_stream_buffer, reserve_size, elem_size))
  {
    // Try submitting cmdbuffer.
    WARN_LOG(VIDEO, "Submitting command buffer while waiting for space in texel buffer");
    Gfx::GetInstance()->ExecuteCommandList(false);
    if (!dx12_stream_buffer_reserve(&m_texel_stream_buffer, reserve_size, elem_size))
    {
      PanicAlert("Failed to allocate %u bytes from texel buffer", reserve_size);
      return false;
    }
  }

  const u32 palette_byte_offset = Common::AlignUp(data_size, palette_elem_size);
  std::memcpy((m_texel_stream_buffer.host_pointer + m_texel_stream_buffer.current_offset), data,
              data_size);
  std::memcpy((m_texel_stream_buffer.host_pointer + m_texel_stream_buffer.current_offset) +
                  palette_byte_offset,
              palette_data, palette_size);
  *out_offset = static_cast<u32>(m_texel_stream_buffer.current_offset) / elem_size;
  *out_palette_offset =
      (static_cast<u32>(m_texel_stream_buffer.current_offset) + palette_byte_offset) /
      palette_elem_size;

  dx12_stream_buffer_commit(&m_texel_stream_buffer, palette_byte_offset + palette_size);
  Gfx::GetInstance()->SetTextureDescriptor(0, m_texel_buffer_views[format].cpu_handle);
  Gfx::GetInstance()->SetTextureDescriptor(1, m_texel_buffer_views[palette_format].cpu_handle);
  return true;
}
}  // namespace DX12
