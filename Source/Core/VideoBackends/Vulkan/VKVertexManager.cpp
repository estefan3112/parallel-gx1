// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Vulkan/VKVertexManager.h"

#include <algorithm>
#include <cstring>

#include "Common/Align.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "Core/System.h"

#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/StreamBuffer.h"
#include "VideoBackends/Vulkan/VKGfx.h"
#include "VideoBackends/Vulkan/VulkanContext.h"

#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VertexShaderManager.h"

namespace Vulkan
{
static VkBufferView CreateTexelBufferView(VkBuffer buffer, VkFormat vk_format)
{
  // Create a view of the whole buffer, we'll offset our texel load into it
  VkBufferViewCreateInfo view_info = {
      VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,  // VkStructureType            sType
      nullptr,                                    // const void*                pNext
      0,                                          // VkBufferViewCreateFlags    flags
      buffer,                                     // VkBuffer                   buffer
      vk_format,                                  // VkFormat                   format
      0,                                          // VkDeviceSize               offset
      VK_WHOLE_SIZE                               // VkDeviceSize               range
  };

  VkBufferView view;
  VkResult res = vkCreateBufferView(g_vulkan.device, &view_info, nullptr, &view);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateBufferView failed: ");
    return VK_NULL_HANDLE;
  }

  return view;
}

VertexManager::VertexManager() = default;

VertexManager::~VertexManager()
{
  DestroyTexelBufferViews();
  vulkan_stream_buffer_free(&m_vertex_stream_buffer);
  vulkan_stream_buffer_free(&m_index_stream_buffer);
  vulkan_stream_buffer_free(&m_uniform_stream_buffer);
  vulkan_stream_buffer_free(&m_texel_stream_buffer);
}

bool VertexManager::Initialize()
{
  if (!BaseInitialize())
    return false;

  if (!vulkan_stream_buffer_init(&m_vertex_stream_buffer,
                                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                 VERTEX_STREAM_BUFFER_SIZE, VK_HEAP_UPLOAD) ||
      !vulkan_stream_buffer_init(&m_index_stream_buffer, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                 INDEX_STREAM_BUFFER_SIZE, VK_HEAP_UPLOAD) ||
      !vulkan_stream_buffer_init(&m_uniform_stream_buffer, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                 UNIFORM_STREAM_BUFFER_SIZE, VK_HEAP_UPLOAD))
  {
    PanicAlert("Failed to allocate streaming buffers");
    return false;
  }

  // The validation layer complains if max(offsets) + max(ubo_ranges) >= ubo_size.
  // To work around this we reserve the maximum buffer size at all times, but only commit
  // as many bytes as we use.
  m_uniform_buffer_reserve_size = sizeof(PixelShaderConstants);
  m_uniform_buffer_reserve_size =
      common_align_up_u32(m_uniform_buffer_reserve_size, g_vulkan.info.uniform_buffer_alignment) +
      sizeof(VertexShaderConstants);
  m_uniform_buffer_reserve_size =
      common_align_up_u32(m_uniform_buffer_reserve_size, g_vulkan.info.uniform_buffer_alignment) +
      sizeof(GeometryShaderConstants);

  // Prefer an 8MB buffer if possible, but use less if the device doesn't support this.
  // This buffer is potentially going to be addressed as R8s in the future, so we assume
  // that one element is one byte.
  const u32 texel_buffer_size =
      std::min(TEXEL_STREAM_BUFFER_SIZE, g_vulkan.info.max_texel_buffer_elements);
  if (!vulkan_stream_buffer_init(&m_texel_stream_buffer, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                                 texel_buffer_size, VK_HEAP_UPLOAD))
  {
    PanicAlert("Failed to allocate streaming texel buffer");
    return false;
  }

  // indexed by TexelBufferFormat
  static const VkFormat format_mapping[NUM_TEXEL_BUFFER_FORMATS] = {
      VK_FORMAT_R8_UINT,
      VK_FORMAT_R16_UINT,
      VK_FORMAT_R8G8B8A8_UINT,
      VK_FORMAT_R32G32_UINT,
  };
  for (u32 i = 0; i < NUM_TEXEL_BUFFER_FORMATS; i++)
  {
    if ((m_texel_buffer_views[i] = CreateTexelBufferView(m_texel_stream_buffer.buffer,
                                                         format_mapping[i])) == VK_NULL_HANDLE)
    {
      PanicAlert("Failed to create texel buffer view");
      return false;
    }
  }

  // Bind the buffers to all the known spots even if it's not used, to keep the driver happy.
  UploadAllConstants();
  StateTracker::GetInstance()->SetUtilityUniformBuffer(m_uniform_stream_buffer.buffer, 0,
                                                       sizeof(VertexShaderConstants));
  for (u32 i = 0; i < NUM_COMPUTE_TEXEL_BUFFERS; i++)
  {
    StateTracker::GetInstance()->SetTexelBuffer(i,
                                                m_texel_buffer_views[TEXEL_BUFFER_FORMAT_R8_UINT]);
  }

  return true;
}

void VertexManager::DestroyTexelBufferViews()
{
  for (VkBufferView view : m_texel_buffer_views)
  {
    if (view != VK_NULL_HANDLE)
      vkDestroyBufferView(g_vulkan.device, view, nullptr);
  }
}

void VertexManager::ResetBuffer(u32 vertex_stride)
{
  // Attempt to allocate from buffers
  bool has_vbuffer_allocation =
      vulkan_stream_buffer_reserve(&m_vertex_stream_buffer, MAXVBUFFERSIZE, vertex_stride, true);
  bool has_ibuffer_allocation = vulkan_stream_buffer_reserve(
      &m_index_stream_buffer, MAXIBUFFERSIZE * sizeof(u16), sizeof(u16), true);
  if (!has_vbuffer_allocation || !has_ibuffer_allocation)
  {
    // Flush any pending commands first, so that we can wait on the fences
    WARN_LOG(VIDEO, "Executing command list while waiting for space in vertex/index buffer");
    VKGfx::GetInstance()->ExecuteCommandBuffer(false);

    // Attempt to allocate again, this may cause a fence wait
    if (!has_vbuffer_allocation)
      has_vbuffer_allocation = vulkan_stream_buffer_reserve(&m_vertex_stream_buffer, MAXVBUFFERSIZE,
                                                            vertex_stride, true);
    if (!has_ibuffer_allocation)
      has_ibuffer_allocation = vulkan_stream_buffer_reserve(
          &m_index_stream_buffer, MAXIBUFFERSIZE * sizeof(u16), sizeof(u16), true);

    // If we still failed, that means the allocation was too large and will never succeed, so panic
    if (!has_vbuffer_allocation || !has_ibuffer_allocation)
      PanicAlert("Failed to allocate space in streaming buffers for pending draw");
  }

  // Update pointers
  m_base_buffer_pointer = m_vertex_stream_buffer.map;
  m_end_buffer_pointer = vulkan_stream_buffer_pointer(&m_vertex_stream_buffer) + MAXVBUFFERSIZE;
  m_cur_buffer_pointer = vulkan_stream_buffer_pointer(&m_vertex_stream_buffer);
  index_generator_start(&m_index_generator, reinterpret_cast<u16*>(vulkan_stream_buffer_pointer(
                                                &m_index_stream_buffer)));
}

void VertexManager::CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices,
                                 u32* out_base_vertex, u32* out_base_index)
{
  const u32 vertex_data_size = num_vertices * vertex_stride;
  const u32 index_data_size = num_indices * sizeof(u16);

  *out_base_vertex = vertex_stride > 0 ? (m_vertex_stream_buffer.offset / vertex_stride) : 0;
  *out_base_index = m_index_stream_buffer.offset / sizeof(u16);

  vulkan_stream_buffer_commit(&m_vertex_stream_buffer, vertex_data_size);
  vulkan_stream_buffer_commit(&m_index_stream_buffer, index_data_size);

  StateTracker::GetInstance()->SetVertexBuffer(m_vertex_stream_buffer.buffer, 0,
                                               VERTEX_STREAM_BUFFER_SIZE);
  StateTracker::GetInstance()->SetIndexBuffer(m_index_stream_buffer.buffer, 0,
                                              VK_INDEX_TYPE_UINT16);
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

  StateTracker::GetInstance()->SetGXUniformBuffer(
      UBO_DESCRIPTOR_SET_BINDING_VS, m_uniform_stream_buffer.buffer, m_uniform_stream_buffer.offset,
      sizeof(VertexShaderConstants));
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer),
              &vertex_shader_manager.constants, sizeof(VertexShaderConstants));
  vulkan_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(VertexShaderConstants));
  vertex_shader_manager.dirty = false;
}

void VertexManager::UpdateGeometryShaderConstants()
{
  auto& system = Core::System::GetInstance();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();

  if (!geometry_shader_manager.dirty || !ReserveConstantStorage())
    return;

  StateTracker::GetInstance()->SetGXUniformBuffer(
      UBO_DESCRIPTOR_SET_BINDING_GS, m_uniform_stream_buffer.buffer, m_uniform_stream_buffer.offset,
      sizeof(GeometryShaderConstants));
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer),
              &geometry_shader_manager.constants, sizeof(GeometryShaderConstants));
  vulkan_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(GeometryShaderConstants));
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
    StateTracker::GetInstance()->SetGXUniformBuffer(
        UBO_DESCRIPTOR_SET_BINDING_PS, m_uniform_stream_buffer.buffer,
        m_uniform_stream_buffer.offset, sizeof(PixelShaderConstants));
    std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer),
                &pixel_shader_manager.constants, sizeof(PixelShaderConstants));
    vulkan_stream_buffer_commit(&m_uniform_stream_buffer, sizeof(PixelShaderConstants));
    pixel_shader_manager.dirty = false;
  }
}

bool VertexManager::ReserveConstantStorage()
{
  if (vulkan_stream_buffer_reserve(&m_uniform_stream_buffer, m_uniform_buffer_reserve_size,
                                   g_vulkan.info.uniform_buffer_alignment, true))
  {
    return true;
  }

  // The only places that call constant updates are safe to have state restored.
  WARN_LOG(VIDEO, "Executing command buffer while waiting for space in uniform buffer");
  VKGfx::GetInstance()->ExecuteCommandBuffer(false);

  // Since we are on a new command buffer, all constants have been invalidated, and we need
  // to reupload them. We may as well do this now, since we're issuing a draw anyway.
  UploadAllConstants();
  return false;
}

float (*VertexManager::MapMotionVectors(u32 size))[4]
{
  const u32 alignment = static_cast<u32>(g_vulkan.info.uniform_buffer_alignment);
  if (!vulkan_stream_buffer_reserve(&m_uniform_stream_buffer, size, alignment, true))
  {
    // as the constants do: run what was recorded, and upload all of them again, ahead of the draw
    WARN_LOG(VIDEO, "Executing command buffer while waiting for space in uniform buffer");
    VKGfx::GetInstance()->ExecuteCommandBuffer(false);
    UploadAllConstants();
    if (!vulkan_stream_buffer_reserve(&m_uniform_stream_buffer, size, alignment, true))
      return nullptr;
  }
  return reinterpret_cast<float(*)[4]>(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer));
}

void VertexManager::CommitMotionVectors(u32 size)
{
  StateTracker::GetInstance()->SetGXUniformBuffer(UBO_DESCRIPTOR_SET_BINDING_MV,
                                                  m_uniform_stream_buffer.buffer,
                                                  m_uniform_stream_buffer.offset, size);
  vulkan_stream_buffer_commit(&m_uniform_stream_buffer, size);
}

void VertexManager::UploadAllConstants()
{
  auto& system = Core::System::GetInstance();
  auto& pixel_shader_manager = system.GetPixelShaderManager();

  // We are free to re-use parts of the buffer now since we're uploading all constants.
  const u32 ub_alignment = static_cast<u32>(g_vulkan.info.uniform_buffer_alignment);
  const u32 pixel_constants_offset = 0;
  const u32 vertex_constants_offset =
      common_align_up_u64(pixel_constants_offset + sizeof(PixelShaderConstants), ub_alignment);
  const u32 geometry_constants_offset =
      common_align_up_u64(vertex_constants_offset + sizeof(VertexShaderConstants), ub_alignment);
  const u32 allocation_size =
      static_cast<u32>(geometry_constants_offset + sizeof(GeometryShaderConstants));

  // Allocate everything at once.
  // We should only be here if the buffer was full and a command buffer was submitted anyway.
  if (!vulkan_stream_buffer_reserve(&m_uniform_stream_buffer, allocation_size, ub_alignment, true))
  {
    PanicAlert("Failed to allocate space for constants in streaming buffer");
    return;
  }

  auto& vertex_shader_manager = system.GetVertexShaderManager();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();

  // Update bindings
  StateTracker::GetInstance()->SetGXUniformBuffer(
      UBO_DESCRIPTOR_SET_BINDING_PS, m_uniform_stream_buffer.buffer,
      m_uniform_stream_buffer.offset + pixel_constants_offset, sizeof(PixelShaderConstants));
  StateTracker::GetInstance()->SetGXUniformBuffer(
      UBO_DESCRIPTOR_SET_BINDING_VS, m_uniform_stream_buffer.buffer,
      m_uniform_stream_buffer.offset + vertex_constants_offset, sizeof(VertexShaderConstants));

  StateTracker::GetInstance()->SetGXUniformBuffer(
      UBO_DESCRIPTOR_SET_BINDING_GS, m_uniform_stream_buffer.buffer,
      m_uniform_stream_buffer.offset + geometry_constants_offset, sizeof(GeometryShaderConstants));
  static_assert(sizeof(VertexShaderConstants) >= MV_BLOCK_ROWS * 16, "the stand-in is too small");
  // the motion vector block's binding is never left empty: until a draw's own is uploaded, the
  // vertex constants (as large) stand in, read only by pipelines drawing motion vectors
  if (g_backend_info.bSupportsMotionVectors)
  {
    StateTracker::GetInstance()->SetGXUniformBuffer(
        UBO_DESCRIPTOR_SET_BINDING_MV, m_uniform_stream_buffer.buffer,
        m_uniform_stream_buffer.offset + vertex_constants_offset, MV_BLOCK_ROWS * 16);
  }

  // Copy the actual data in
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer) + pixel_constants_offset,
              &pixel_shader_manager.constants, sizeof(PixelShaderConstants));
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer) + vertex_constants_offset,
              &vertex_shader_manager.constants, sizeof(VertexShaderConstants));
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer) + geometry_constants_offset,
              &geometry_shader_manager.constants, sizeof(GeometryShaderConstants));

  // Finally, flush buffer memory after copying
  vulkan_stream_buffer_commit(&m_uniform_stream_buffer, allocation_size);

  // Clear dirty flags
  vertex_shader_manager.dirty = false;
  geometry_shader_manager.dirty = false;
  pixel_shader_manager.dirty = false;
}

void VertexManager::UploadUtilityUniforms(const void* data, u32 data_size)
{
  InvalidateConstants();
  if (!vulkan_stream_buffer_reserve(&m_uniform_stream_buffer, data_size,
                                    g_vulkan.info.uniform_buffer_alignment, true))
  {
    WARN_LOG(VIDEO, "Executing command buffer while waiting for ext space in uniform buffer");
    VKGfx::GetInstance()->ExecuteCommandBuffer(false);
  }

  StateTracker::GetInstance()->SetUtilityUniformBuffer(m_uniform_stream_buffer.buffer,
                                                       m_uniform_stream_buffer.offset, data_size);
  std::memcpy(vulkan_stream_buffer_pointer(&m_uniform_stream_buffer), data, data_size);
  vulkan_stream_buffer_commit(&m_uniform_stream_buffer, data_size);
}

bool VertexManager::UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                                      u32* out_offset)
{
  if (data_size > m_texel_stream_buffer.size)
    return false;

  const u32 elem_size = GetTexelBufferElementSize(format);
  if (!vulkan_stream_buffer_reserve(&m_texel_stream_buffer, data_size, elem_size, false))
  {
    /* No room until the GPU has read more of the buffer. A texture to decode is not worth the
     * video thread waiting for that: the caller decodes it on the CPU. The palette of a
     * conversion has no other way to the GPU. */
    if (!m_texel_upload_waits)
      return false;
    // Try submitting cmdbuffer.
    WARN_LOG(VIDEO, "Submitting command buffer while waiting for space in texel buffer");
    VKGfx::GetInstance()->ExecuteCommandBuffer(false, false);
    if (!vulkan_stream_buffer_reserve(&m_texel_stream_buffer, data_size, elem_size, true))
    {
      PanicAlert("Failed to allocate %u bytes from texel buffer", data_size);
      return false;
    }
  }

  std::memcpy(vulkan_stream_buffer_pointer(&m_texel_stream_buffer), data, data_size);
  *out_offset = static_cast<u32>(m_texel_stream_buffer.offset) / elem_size;
  vulkan_stream_buffer_commit(&m_texel_stream_buffer, data_size);
  StateTracker::GetInstance()->SetTexelBuffer(0, m_texel_buffer_views[format]);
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

  /* a texture and its palette, to decode: on the CPU where the GPU has yet to make room */
  if (!vulkan_stream_buffer_reserve(&m_texel_stream_buffer, reserve_size, elem_size, false))
    return false;

  const u32 palette_byte_offset = common_align_up_u32(data_size, palette_elem_size);
  std::memcpy(vulkan_stream_buffer_pointer(&m_texel_stream_buffer), data, data_size);
  std::memcpy(vulkan_stream_buffer_pointer(&m_texel_stream_buffer) + palette_byte_offset,
              palette_data, palette_size);
  *out_offset = static_cast<u32>(m_texel_stream_buffer.offset) / elem_size;
  *out_palette_offset =
      (static_cast<u32>(m_texel_stream_buffer.offset) + palette_byte_offset) / palette_elem_size;

  vulkan_stream_buffer_commit(&m_texel_stream_buffer, palette_byte_offset + palette_size);
  StateTracker::GetInstance()->SetTexelBuffer(0, m_texel_buffer_views[format]);
  StateTracker::GetInstance()->SetTexelBuffer(1, m_texel_buffer_views[palette_format]);
  return true;
}
}  // namespace Vulkan
