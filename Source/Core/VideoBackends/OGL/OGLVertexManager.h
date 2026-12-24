// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"
#include "Common/GL/GLExtensions/GLExtensions.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/VertexManagerBase.h"

namespace OGL
{
class StreamBuffer;
class GLVertexFormat final : public NativeVertexFormat
{
public:
  GLVertexFormat(const PortableVertexDeclaration& vtx_decl);
  ~GLVertexFormat();

  GLuint VAO;
};

// Handles the OpenGL details of drawing lots of vertices quickly.
// Other functionality is moving out.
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

  GLuint GetVertexBufferHandle() const;
  GLuint GetIndexBufferHandle() const;

  /* what the backend interface calls (VideoCommon/GfxBackend.h) */
public:
  void ResetBuffer(u32 vertex_stride);
  void CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices, u32* out_base_vertex,
                    u32* out_base_index);
  void UploadUniforms();

private:
  StreamBuffer* m_vertex_buffer = nullptr;
  StreamBuffer* m_index_buffer = nullptr;
  StreamBuffer* m_texel_buffer = nullptr;
  GLuint m_texel_buffer_views[NUM_TEXEL_BUFFER_FORMATS]{};
};
}  // namespace OGL
