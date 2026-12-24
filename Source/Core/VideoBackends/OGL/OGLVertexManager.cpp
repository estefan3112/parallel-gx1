// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/OGL/OGLVertexManager.h"

#include <cstring>
#include <retro_miscellaneous.h>

#include <memory>

#include "Common/Align.h"
#include "Common/CommonTypes.h"
#include "Common/GL/GLExtensions/GLExtensions.h"
#include "Common/GL/GLUtil.h"

#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoBackends/OGL/OGLStreamBuffer.h"
#include "VideoBackends/OGL/ProgramShaderCache.h"

#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VideoConfig.h"

namespace OGL
{
static void CheckBufferBinding()
{
  // The index buffer is part of the VAO state, therefore we need to bind it first.
  if (!ProgramShaderCache::IsValidVertexFormatBound())
  {
    ProgramShaderCache::BindVertexFormat(
        static_cast<GLVertexFormat*>(VertexLoaderManager::GetCurrentVertexFormat()));
  }
}

VertexManager::VertexManager() = default;

VertexManager::~VertexManager()
{
  if (g_backend_info.bSupportsPaletteConversion)
  {
    glDeleteTextures(static_cast<GLsizei>(ARRAY_SIZE(m_texel_buffer_views)), m_texel_buffer_views);
  }

  // VAO must be found when destroying the index buffer.
  CheckBufferBinding();
  delete m_texel_buffer;
  delete m_index_buffer;
  delete m_vertex_buffer;
}

bool VertexManager::Initialize()
{
  if (!BaseInitialize())
    return false;

  m_vertex_buffer = StreamBuffer::Create(GL_ARRAY_BUFFER, VERTEX_STREAM_BUFFER_SIZE);
  m_index_buffer = StreamBuffer::Create(GL_ELEMENT_ARRAY_BUFFER, INDEX_STREAM_BUFFER_SIZE);
  if (video_config_vs_line_point_expand(&g_ActiveConfig) ||
      g_backend_info.bSupportsDynamicVertexLoader)
  {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_vertex_buffer->GetGLBufferId());
  }

  if (g_backend_info.bSupportsPaletteConversion)
  {
    // The minimum MAX_TEXTURE_BUFFER_SIZE that the spec mandates is 65KB, we are asking for a 1MB
    // buffer here. This buffer is also used as storage for undecoded textures when compute shader
    // texture decoding is enabled, in which case the requested size is 32MB.
    GLint max_buffer_size;
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &max_buffer_size);
    m_texel_buffer = StreamBuffer::Create(
        GL_TEXTURE_BUFFER, MIN(max_buffer_size, static_cast<GLint>(TEXEL_STREAM_BUFFER_SIZE)));

    // Allocate texture views backed by buffer.
    // indexed by TexelBufferFormat
    static const GLenum format_mapping[NUM_TEXEL_BUFFER_FORMATS] = {
        GL_R8UI,
        GL_R16UI,
        GL_RGBA8UI,
        GL_RG32UI,
    };
    glGenTextures(static_cast<GLsizei>(ARRAY_SIZE(m_texel_buffer_views)), m_texel_buffer_views);
    glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
    for (u32 i = 0; i < NUM_TEXEL_BUFFER_FORMATS; i++)
    {
      glBindTexture(GL_TEXTURE_BUFFER, m_texel_buffer_views[i]);
      glTexBuffer(GL_TEXTURE_BUFFER, format_mapping[i], m_texel_buffer->GetGLBufferId());
    }
  }

  return true;
}

void VertexManager::UploadUtilityUniforms(const void* uniforms, u32 uniforms_size)
{
  InvalidateConstants();
  ProgramShaderCache::UploadConstants(uniforms, uniforms_size);
}

bool VertexManager::UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                                      u32* out_offset)
{
  if (data_size > m_texel_buffer->GetSize())
    return false;

  const u32 elem_size = GetTexelBufferElementSize(format);
  u32 offset;
  u8* const dst = m_texel_buffer->Map(data_size, elem_size, &offset);
  std::memcpy(dst, data, data_size);
  *out_offset = offset / elem_size;
  m_texel_buffer->Unmap(data_size);

  // Bind the correct view to the texel buffer slot.
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_BUFFER, m_texel_buffer_views[static_cast<u32>(format)]);
  GetOGLGfx()->InvalidateTextureBinding(0);
  return true;
}

bool VertexManager::UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                                      u32* out_offset, const void* palette_data, u32 palette_size,
                                      TexelBufferFormat palette_format, u32* out_palette_offset)
{
  const u32 elem_size = GetTexelBufferElementSize(format);
  const u32 palette_elem_size = GetTexelBufferElementSize(palette_format);
  const u32 reserve_size = data_size + palette_size + palette_elem_size;
  if (reserve_size > m_texel_buffer->GetSize())
    return false;

  u32 offset;
  u8* const dst = m_texel_buffer->Map(reserve_size, elem_size, &offset);
  const u32 palette_byte_offset = common_align_up_u32(data_size, palette_elem_size);
  std::memcpy(dst, data, data_size);
  std::memcpy(dst + palette_byte_offset, palette_data, palette_size);
  *out_offset = offset / elem_size;
  *out_palette_offset = (offset + palette_byte_offset) / palette_elem_size;
  m_texel_buffer->Unmap(palette_byte_offset + palette_size);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_BUFFER, m_texel_buffer_views[static_cast<u32>(format)]);
  GetOGLGfx()->InvalidateTextureBinding(0);

  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_BUFFER, m_texel_buffer_views[static_cast<u32>(palette_format)]);
  GetOGLGfx()->InvalidateTextureBinding(1);

  return true;
}

GLuint VertexManager::GetVertexBufferHandle() const
{
  return m_vertex_buffer->m_buffer;
}

GLuint VertexManager::GetIndexBufferHandle() const
{
  return m_index_buffer->m_buffer;
}

void VertexManager::ResetBuffer(u32 vertex_stride)
{
  CheckBufferBinding();

  u32 offset;
  u8* const vertices = m_vertex_buffer->Map(MAXVBUFFERSIZE, vertex_stride, &offset);
  m_cur_buffer_pointer = m_base_buffer_pointer = vertices;
  m_end_buffer_pointer = vertices + MAXVBUFFERSIZE;

  u8* const indices = m_index_buffer->Map(MAXIBUFFERSIZE * sizeof(u16), &offset);
  index_generator_start(&m_index_generator, reinterpret_cast<u16*>(indices));
}

void VertexManager::CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices,
                                 u32* out_base_vertex, u32* out_base_index)
{
  u32 vertex_data_size = num_vertices * vertex_stride;
  u32 index_data_size = num_indices * sizeof(u16);

  *out_base_vertex = vertex_stride > 0 ? (m_vertex_buffer->GetCurrentOffset() / vertex_stride) : 0;
  *out_base_index = m_index_buffer->GetCurrentOffset() / sizeof(u16);

  CheckBufferBinding();
  m_vertex_buffer->Unmap(vertex_data_size);
  m_index_buffer->Unmap(index_data_size);
}

void VertexManager::UploadUniforms()
{
  ProgramShaderCache::UploadConstants();
}
}  // namespace OGL
