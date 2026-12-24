// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>

#include "OGLTexture.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/Constants.h"
#include "VideoCommon/GfxRect.h"

#include "Common/GL/GLContext.h"

namespace OGL
{
class OGLFramebuffer;
class OGLTexture;

class OGLGfx final : public AbstractGfx
{
public:
  OGLGfx(const gl_context_t& main_gl_context, float backbuffer_scale);
  ~OGLGfx();

  bool IsHeadless() const;

  AbstractTexture* CreateTexture(const TextureConfig& config,
                                                 std::string_view name);
  AbstractStagingTexture*
  CreateStagingTexture(StagingTextureType type, const TextureConfig& config);
  AbstractShader*
  CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                         std::string_view name);
  AbstractShader* CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn, const void* arg,
                                        std::string_view name);
  AbstractShader* CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                         size_t length,
                                                         std::string_view name);
  NativeVertexFormat*
  CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl);
  AbstractPipeline* CreatePipeline(const AbstractPipelineConfig& config,
                                                   const void* cache_data = nullptr,
                                                   size_t cache_data_length = 0);
  AbstractFramebuffer*
  CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment);

  void SetPipeline(const AbstractPipeline* pipeline);
  void SetFramebuffer(AbstractFramebuffer* framebuffer);
  void SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer);
  void SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value = {},
                              float depth_value = 0.0f);
  void ClearRegion(const struct gfx_rect& target_rc, bool colorEnable, bool alphaEnable,
                   bool zEnable, u32 color, u32 z);
  void SetScissorRect(const struct gfx_rect& rc);
  void SetTexture(u32 index, const AbstractTexture* texture);
  void SetSamplerState(u32 index, const SamplerState& state);
  void SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write);
  void UnbindTexture(const AbstractTexture* texture);
  void SetViewport(float x, float y, float width, float height, float near_depth,
                   float far_depth);
  void Draw(u32 base_vertex, u32 num_vertices);
  void DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex);
  void DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                             u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z);
  bool BindBackbuffer(const ClearColor& clear_color = {});
  void PresentBackbuffer();

  void BeginUtilityDrawing();
  void EndUtilityDrawing();

  void Flush();
  void WaitForGPUIdle();
  void OnConfigChanged(u32 bits);

  void SelectLeftBuffer();
  void SelectRightBuffer();
  void SelectMainBuffer();

  // Only call methods from this on the GPU thread.
  bool IsGLES() const;

  // Invalidates a cached texture binding. Required for texel buffers when they borrow the units.
  void InvalidateTextureBinding(u32 index) { m_bound_textures[index] = nullptr; }

  // The shared framebuffer exists for copying textures when extensions are not available. It is
  // slower, but the only way to do these things otherwise.
  u32 GetSharedReadFramebuffer() const { return m_shared_read_framebuffer; }
  u32 GetSharedDrawFramebuffer() const { return m_shared_draw_framebuffer; }
  void BindSharedReadFramebuffer();
  void BindSharedDrawFramebuffer();

  // Restores FBO binding after it's been changed.
  void RestoreFramebufferBinding();

  SurfaceInfo GetSurfaceInfo() const;

  void SetSystemFrameBuffer(GLuint fbo)
  {
    m_system_framebuffer->SetFBO(fbo);
  }

private:

  void ApplyRasterizationState(const RasterizationState state);
  void ApplyDepthState(const DepthState state);
  void ApplyBlendingState(const BlendingState state);

  gl_context_t m_main_gl_context;
  OGLFramebuffer* m_system_framebuffer = nullptr;
  const OGLTexture* m_bound_textures[VideoCommon::MAX_PIXEL_SHADER_SAMPLERS]{};
  const AbstractTexture* m_bound_image_textures[VideoCommon::MAX_COMPUTE_SHADER_SAMPLERS]{};
  AbstractTexture* m_bound_image_texture = nullptr;
  RasterizationState m_current_rasterization_state;
  DepthState m_current_depth_state;
  BlendingState m_current_blend_state;
  u32 m_shared_read_framebuffer = 0;
  u32 m_shared_draw_framebuffer = 0;
  float m_backbuffer_scale;
};

inline OGLGfx* GetOGLGfx()
{
  return static_cast<OGLGfx*>(g_gfx);
}

/* Makes this backend the one VideoCommon calls (VideoCommon/GfxBackend.h) */
void InstallGfxOps();

}  // namespace OGL
