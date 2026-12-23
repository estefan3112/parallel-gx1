// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/HookableEvent.h"
#include "Common/MathUtil.h"

#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderBuild.h"

#include <memory>
#include <vector>
#include "VideoCommon/GfxBackend.h"

class AbstractFramebuffer;
class AbstractPipeline;
class AbstractShader;
class AbstractTexture;
class AbstractStagingTexture;
class NativeVertexFormat;
struct ComputePipelineConfig;
struct AbstractPipelineConfig;
struct PortableVertexDeclaration;
struct TextureConfig;
enum class AbstractTextureFormat : u32;
enum class ShaderStage;
enum class StagingTextureType;

struct SurfaceInfo
{
  u32 width = 0;
  u32 height = 0;
  float scale = 0.0f;
  AbstractTextureFormat format = {};
};

typedef float ClearColor[4];

// AbstractGfx is the root of Dolphin's Graphics API abstraction layer.
//
// Abstract knows nothing about the internals of the GameCube/Wii, that is all handled elsewhere in
// VideoCommon.

class ShaderCode;

class AbstractGfx
{
public:
  AbstractGfx();

  bool IsHeadless() const;

  // Does the backend support drawing a UI or doing post-processing
  bool SupportsUtilityDrawing() const;

  void SetPipeline(const AbstractPipeline* pipeline);
  /* The state the draws with the pipeline just set are in, where the backend sets some of it per
   * draw (BackendInfo::uDrawState*Bits): after SetPipeline, until the next one. */
  void SetDrawState(const RasterizationState& rasterization, const DepthState& depth,
                    const BlendingState& blending);
  /* Decodes a texture with shader into scratch (its compute image 0), and copies rect of it into
   * dst's level, ahead of the draws recorded so far, where the backend can: false where it
   * cannot, and the caller records it in order. The bindings it reads are set already. */
  bool DecodeTextureAhead(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                          u32 groups_x, u32 groups_y, AbstractTexture* scratch,
                          AbstractTexture* dst, const MathUtil::Rectangle<int>& rect,
                          u32 dst_level);
  void SetScissorRect(const MathUtil::Rectangle<int>& rc);
  void SetTexture(u32 index, const AbstractTexture* texture);
  void SetSamplerState(u32 index, const SamplerState& state);
  void SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write);
  void UnbindTexture(const AbstractTexture* texture);
  void SetViewport(float x, float y, float width, float height, float near_depth, float far_depth);
  void BeginUtilityDrawing();
  void EndUtilityDrawing();
  AbstractTexture* CreateTexture(const TextureConfig& config,
                                                 std::string_view name = "");
  AbstractStagingTexture* CreateStagingTexture(StagingTextureType type,
                                                               const TextureConfig& config);
  AbstractFramebuffer*
  CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment);
  // With the temporal upscaler's motion vector target beside the colour: nullptr where the backend
  // draws none
  AbstractFramebuffer* CreateFramebufferMV(AbstractTexture* color_attachment,
                                           AbstractTexture* depth_attachment,
                                           AbstractTexture* mv_attachment);

  // Framebuffer operations.
  void SetFramebuffer(AbstractFramebuffer* framebuffer);
  void SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer);
  void SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value = {},
                              float depth_value = 0.0f);

  void ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool colorEnable, bool alphaEnable,
                   bool zEnable, u32 color, u32 z);

  // Drawing with currently-bound pipeline state.
  void Draw(u32 base_vertex, u32 num_vertices);
  void DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex);

  // Dispatching compute shaders with currently-bound state.
  void DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                             u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z);

  // Binds the backbuffer for rendering. The buffer will be cleared immediately after binding.
  // This is where any window size changes are detected, therefore m_backbuffer_width and/or
  // m_backbuffer_height may change after this function returns.
  // If this returns false, a problem occurred binding the backbuffer.
  // Don't render anything to it, but still call `PresentBackbuffer`, which will reset any
  // per-frame resources and prepare for the next frame.
  bool BindBackbuffer(const ClearColor& clear_color = {});

  // Presents the backbuffer to the window system, or "swaps buffers".
  void PresentBackbuffer();

  /* Presents the top-left width x height of a texture as the picture, in
   * place of BindBackbuffer, a draw and PresentBackbuffer; false when the
   * backend cannot, and nothing was done. */
  bool PresentTexture(const AbstractTexture* texture, u32 width, u32 height);

  /* Whether a texture given to PresentTexture may still be read by whoever
   * shows the pictures; kept alive by the caller until it is not. */
  bool IsTextureHeld(const AbstractTexture* texture);

  // Shader modules/objects. The source's text is the backend's to write its header in front
  // of, or to take.
  AbstractShader* CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                                                         std::string_view name = "");
  AbstractShader* CreateShaderFromSource(ShaderStage stage, ShaderCode& source,
                                                         std::string_view name = "")
  {
    return CreateShaderFromSource(stage, &source, name);
  }
  AbstractShader* CreateShaderFromSource(ShaderStage stage, ShaderCode&& source,
                                                         std::string_view name = "")
  {
    return CreateShaderFromSource(stage, &source, name);
  }
  /* A stage fn builds by calls, compiled for the backend; arg is fn's. */
  AbstractShader* CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn, const void* arg,
                                        std::string_view name = "");
  AbstractShader* CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                         size_t length, std::string_view name = "");
  NativeVertexFormat*
  CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl);
  AbstractPipeline* CreatePipeline(const AbstractPipelineConfig& config,
                                                   const void* cache_data = nullptr,
                                                   size_t cache_data_length = 0);

  AbstractFramebuffer* GetCurrentFramebuffer() const { return m_current_framebuffer; }

  struct ViewportAndScissor
  {
    MathUtil::Rectangle<int> scissor_rect;
    float viewport_x = 0;
    float viewport_y = 0;
    float viewport_width = 0;
    float viewport_height = 0;
    float viewport_near_depth = 0;
    float viewport_far_depth = 0;
  };

  // Stores the last viewport and scissor, the stored data is restored in 'EndUtilityDrawing'
  void StoreViewportAndScissor(const ViewportAndScissor& viewport_and_scissor);

  // Sets viewport and scissor to the specified rectangle. rect is assumed to be in framebuffer
  // coordinates, i.e. lower-left origin in OpenGL.
  void SetViewportAndScissor(const MathUtil::Rectangle<int>& rect, float min_depth = 0.0f,
                             float max_depth = 1.0f);

  // Scales a GPU texture using a copy shader.
  void ScaleTexture(AbstractFramebuffer* dst_framebuffer, const MathUtil::Rectangle<int>& dst_rect,
                    const AbstractTexture* src_texture, const MathUtil::Rectangle<int>& src_rect);

  // Converts an upper-left to lower-left if required by the backend, optionally
  // clamping to the framebuffer size.
  MathUtil::Rectangle<int> ConvertFramebufferRectangle(const MathUtil::Rectangle<int>& rect,
                                                       u32 fb_width, u32 fb_height) const;
  MathUtil::Rectangle<int>
  ConvertFramebufferRectangle(const MathUtil::Rectangle<int>& rect,
                              const AbstractFramebuffer* framebuffer) const;

  void Flush();
  void WaitForGPUIdle();

  // For opengl's glDrawBuffer
  void SelectLeftBuffer();
  void SelectRightBuffer();
  void SelectMainBuffer();

  // A simple presentation fallback, only used by video software
  void ShowImage(const AbstractTexture* source_texture, const MathUtil::Rectangle<int>& source_rc);

  // Whether the driver compiles on threads of its own (AsyncShaderCompiler::SetDeferred).
  bool CompilesShadersOnItsOwnThreads() const;

  // Called when the configuration changes, and backend structures need to be updated.
  void OnConfigChanged(u32 changed_bits);

  // Returns true if a layer-expanding geometry shader should be used when rendering
  // the user interface on the output buffer.

  // Returns info about the main surface (aka backbuffer)
  SurfaceInfo GetSurfaceInfo() const;

  // What a backend's Gfx does not do itself; it may also call these from its own, and the
  // backend interface's defaults do.
  void BaseBeginUtilityDrawing();
  void BaseEndUtilityDrawing();
  void BaseSetFramebuffer(AbstractFramebuffer* framebuffer);
  void BaseSetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer);
  void BaseSetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value,
                                  float depth_value);
  void BaseClearRegion(const MathUtil::Rectangle<int>& target_rc, bool colorEnable,
                       bool alphaEnable, bool zEnable, u32 color, u32 z);
  void BaseScaleTexture(AbstractFramebuffer* dst_framebuffer,
                        const MathUtil::Rectangle<int>& dst_rect,
                        const AbstractTexture* src_texture,
                        const MathUtil::Rectangle<int>& src_rect);
  void BaseOnConfigChanged(u32 changed_bits);

protected:
  /* kept by a backend that binds them itself too (VideoCommon/GfxBackend.h) */
  friend struct gfx_framebuffer** ::gfx_device_framebuffer(struct gfx_device* self);
  friend const struct gfx_pipeline** ::gfx_device_pipeline(struct gfx_device* self);
  AbstractFramebuffer* m_current_framebuffer = nullptr;
  const AbstractPipeline* m_current_pipeline = nullptr;

private:
  Common::EventHook m_config_changed;
  ViewportAndScissor m_viewport_and_scissor;
};

/* Deletes a gfx as the backend's own class; NULL is let be. */
void AbstractGfxDelete(AbstractGfx* gfx);

extern AbstractGfx* g_gfx;

/* What it asks of the backend in use (VideoCommon/GfxBackend.h) */

/* SurfaceInfo as the backend interface passes it, and back */
inline gfx_surface_info GfxSurfaceInfo(const SurfaceInfo& info)
{
  gfx_surface_info out;
  out.width = info.width;
  out.height = info.height;
  out.scale = info.scale;
  out.format = static_cast<uint32_t>(info.format);
  return out;
}

inline SurfaceInfo SurfaceInfoFromGfx(const gfx_surface_info& info)
{
  SurfaceInfo out;
  out.width = info.width;
  out.height = info.height;
  out.scale = info.scale;
  out.format = static_cast<AbstractTextureFormat>(info.format);
  return out;
}

inline void AbstractGfx::SetPipeline(const AbstractPipeline* pipeline)
{
  g_gfx_ops->set_pipeline(reinterpret_cast<struct gfx_device*>(this),
                          reinterpret_cast<const struct gfx_pipeline*>(pipeline));
}

inline void AbstractGfx::SetDrawState(const RasterizationState& rasterization,
                                      const DepthState& depth, const BlendingState& blending)
{
  g_gfx_ops->set_draw_state(reinterpret_cast<struct gfx_device*>(this), rasterization.hex,
                            depth.hex, blending.hex);
}

inline void AbstractGfx::SetTexture(u32 index, const AbstractTexture* texture)
{
  g_gfx_ops->set_texture(reinterpret_cast<struct gfx_device*>(this), index,
                         reinterpret_cast<const struct gfx_texture*>(texture));
}

inline void AbstractGfx::SetSamplerState(u32 index, const SamplerState& state)
{
  g_gfx_ops->set_sampler_state(reinterpret_cast<struct gfx_device*>(this), index,
                               reinterpret_cast<const struct gfx_sampler_state*>(&state));
}

inline void AbstractGfx::DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
  g_gfx_ops->draw_indexed(reinterpret_cast<struct gfx_device*>(this), base_index, num_indices,
                          base_vertex);
}

inline void AbstractGfx::Draw(u32 base_vertex, u32 num_vertices)
{
  g_gfx_ops->draw(reinterpret_cast<struct gfx_device*>(this), base_vertex, num_vertices);
}

inline void AbstractGfx::SetViewport(float x, float y, float width, float height, float near_depth,
                                     float far_depth)
{
  g_gfx_ops->set_viewport(reinterpret_cast<struct gfx_device*>(this), x, y, width, height,
                          near_depth, far_depth);
}

inline void AbstractGfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  g_gfx_ops->set_scissor_rect(reinterpret_cast<struct gfx_device*>(this),
                              reinterpret_cast<const struct gfx_rect*>(&rc));
}

inline void AbstractGfx::SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read,
                                                bool write)
{
  g_gfx_ops->set_compute_image_texture(reinterpret_cast<struct gfx_device*>(this), index,
                                       reinterpret_cast<struct gfx_texture*>(texture), read, write);
}

inline void AbstractGfx::UnbindTexture(const AbstractTexture* texture)
{
  g_gfx_ops->unbind_texture(reinterpret_cast<struct gfx_device*>(this),
                            reinterpret_cast<const struct gfx_texture*>(texture));
}

inline void AbstractGfx::SetFramebuffer(AbstractFramebuffer* framebuffer)
{
  g_gfx_ops->set_framebuffer(reinterpret_cast<struct gfx_device*>(this),
                             reinterpret_cast<struct gfx_framebuffer*>(framebuffer));
}

inline void AbstractGfx::SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  g_gfx_ops->set_and_discard_framebuffer(reinterpret_cast<struct gfx_device*>(this),
                                         reinterpret_cast<struct gfx_framebuffer*>(framebuffer));
}

inline void AbstractGfx::SetAndClearFramebuffer(AbstractFramebuffer* framebuffer,
                                                const ClearColor& color_value, float depth_value)
{
  g_gfx_ops->set_and_clear_framebuffer(reinterpret_cast<struct gfx_device*>(this),
                                       reinterpret_cast<struct gfx_framebuffer*>(framebuffer),
                                       reinterpret_cast<const float*>(&color_value), depth_value);
}

inline void AbstractGfx::ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool colorEnable,
                                     bool alphaEnable, bool zEnable, u32 color, u32 z)
{
  g_gfx_ops->clear_region(reinterpret_cast<struct gfx_device*>(this),
                          reinterpret_cast<const struct gfx_rect*>(&target_rc), colorEnable,
                          alphaEnable, zEnable, color, z);
}

inline void AbstractGfx::DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x,
                                               u32 groupsize_y, u32 groupsize_z, u32 groups_x,
                                               u32 groups_y, u32 groups_z)
{
  g_gfx_ops->dispatch_compute_shader(reinterpret_cast<struct gfx_device*>(this),
                                     reinterpret_cast<const struct gfx_shader*>(shader),
                                     groupsize_x, groupsize_y, groupsize_z, groups_x, groups_y,
                                     groups_z);
}

inline bool AbstractGfx::DecodeTextureAhead(const AbstractShader* shader, u32 groupsize_x,
                                            u32 groupsize_y, u32 groups_x, u32 groups_y,
                                            AbstractTexture* scratch, AbstractTexture* dst,
                                            const MathUtil::Rectangle<int>& rect, u32 dst_level)
{
  return g_gfx_ops->decode_texture_ahead(
      reinterpret_cast<struct gfx_device*>(this),
      reinterpret_cast<const struct gfx_shader*>(shader), groupsize_x, groupsize_y, groups_x,
      groups_y, reinterpret_cast<struct gfx_texture*>(scratch),
      reinterpret_cast<struct gfx_texture*>(dst), reinterpret_cast<const struct gfx_rect*>(&rect),
      dst_level);
}

inline void AbstractGfx::BeginUtilityDrawing()
{
  g_gfx_ops->begin_utility_drawing(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::EndUtilityDrawing()
{
  g_gfx_ops->end_utility_drawing(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::ScaleTexture(AbstractFramebuffer* dst_framebuffer,
                                      const MathUtil::Rectangle<int>& dst_rect,
                                      const AbstractTexture* src_texture,
                                      const MathUtil::Rectangle<int>& src_rect)
{
  g_gfx_ops->scale_texture(reinterpret_cast<struct gfx_device*>(this),
                           reinterpret_cast<struct gfx_framebuffer*>(dst_framebuffer),
                           reinterpret_cast<const struct gfx_rect*>(&dst_rect),
                           reinterpret_cast<const struct gfx_texture*>(src_texture),
                           reinterpret_cast<const struct gfx_rect*>(&src_rect));
}

inline bool AbstractGfx::BindBackbuffer(const ClearColor& clear_color)
{
  return g_gfx_ops->bind_backbuffer(reinterpret_cast<struct gfx_device*>(this),
                                    reinterpret_cast<const float*>(&clear_color));
}

inline void AbstractGfx::PresentBackbuffer()
{
  g_gfx_ops->present_backbuffer(reinterpret_cast<struct gfx_device*>(this));
}

inline bool AbstractGfx::PresentTexture(const AbstractTexture* texture, u32 width, u32 height)
{
  return g_gfx_ops->present_texture(reinterpret_cast<struct gfx_device*>(this),
                                    reinterpret_cast<const struct gfx_texture*>(texture), width,
                                    height);
}

inline bool AbstractGfx::IsTextureHeld(const AbstractTexture* texture)
{
  return g_gfx_ops->is_texture_held(reinterpret_cast<struct gfx_device*>(this),
                                    reinterpret_cast<const struct gfx_texture*>(texture));
}

inline void AbstractGfx::Flush()
{
  g_gfx_ops->flush(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::WaitForGPUIdle()
{
  g_gfx_ops->wait_for_gpu_idle(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::SelectLeftBuffer()
{
  g_gfx_ops->select_left_buffer(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::SelectRightBuffer()
{
  g_gfx_ops->select_right_buffer(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::SelectMainBuffer()
{
  g_gfx_ops->select_main_buffer(reinterpret_cast<struct gfx_device*>(this));
}

inline void AbstractGfx::ShowImage(const AbstractTexture* source_texture,
                                   const MathUtil::Rectangle<int>& source_rc)
{
  g_gfx_ops->show_image(reinterpret_cast<struct gfx_device*>(this),
                        reinterpret_cast<const struct gfx_texture*>(source_texture),
                        reinterpret_cast<const struct gfx_rect*>(&source_rc));
}

inline SurfaceInfo AbstractGfx::GetSurfaceInfo() const
{
  return SurfaceInfoFromGfx(
      g_gfx_ops->get_surface_info(reinterpret_cast<const struct gfx_device*>(this)));
}

inline void AbstractGfx::OnConfigChanged(u32 changed_bits)
{
  g_gfx_ops->on_config_changed(reinterpret_cast<struct gfx_device*>(this), changed_bits);
}

inline bool AbstractGfx::IsHeadless() const
{
  return g_gfx_ops->is_headless(reinterpret_cast<const struct gfx_device*>(this));
}

inline bool AbstractGfx::SupportsUtilityDrawing() const
{
  return g_gfx_ops->supports_utility_drawing(reinterpret_cast<const struct gfx_device*>(this));
}

inline bool AbstractGfx::CompilesShadersOnItsOwnThreads() const
{
  return g_gfx_ops->compiles_shaders_on_its_own_threads(
      reinterpret_cast<const struct gfx_device*>(this));
}

inline AbstractTexture* AbstractGfx::CreateTexture(const TextureConfig& config,
                                                   std::string_view name)
{
  return reinterpret_cast<AbstractTexture*>(g_gfx_ops->create_texture(
      reinterpret_cast<struct gfx_device*>(this),
      reinterpret_cast<const struct gfx_texture_config*>(&config), name.data(), name.size()));
}

inline AbstractStagingTexture* AbstractGfx::CreateStagingTexture(StagingTextureType type,
                                                                 const TextureConfig& config)
{
  return reinterpret_cast<AbstractStagingTexture*>(g_gfx_ops->create_staging_texture(
      reinterpret_cast<struct gfx_device*>(this), static_cast<uint32_t>(type),
      reinterpret_cast<const struct gfx_texture_config*>(&config)));
}

inline AbstractFramebuffer* AbstractGfx::CreateFramebuffer(AbstractTexture* color_attachment,
                                                           AbstractTexture* depth_attachment)
{
  return reinterpret_cast<AbstractFramebuffer*>(
      g_gfx_ops->create_framebuffer(reinterpret_cast<struct gfx_device*>(this),
                                    reinterpret_cast<struct gfx_texture*>(color_attachment),
                                    reinterpret_cast<struct gfx_texture*>(depth_attachment)));
}

inline AbstractFramebuffer* AbstractGfx::CreateFramebufferMV(AbstractTexture* color_attachment,
                                                             AbstractTexture* depth_attachment,
                                                             AbstractTexture* mv_attachment)
{
  if (!g_gfx_ops->create_framebuffer_mv)
    return nullptr;
  return reinterpret_cast<AbstractFramebuffer*>(
      g_gfx_ops->create_framebuffer_mv(reinterpret_cast<struct gfx_device*>(this),
                                       reinterpret_cast<struct gfx_texture*>(color_attachment),
                                       reinterpret_cast<struct gfx_texture*>(depth_attachment),
                                       reinterpret_cast<struct gfx_texture*>(mv_attachment)));
}

inline AbstractShader* AbstractGfx::CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                           size_t length, std::string_view name)
{
  return reinterpret_cast<AbstractShader*>(g_gfx_ops->create_shader_from_binary(
      reinterpret_cast<struct gfx_device*>(this), static_cast<uint32_t>(stage), data, length,
      name.data(), name.size()));
}

inline NativeVertexFormat*
AbstractGfx::CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl)
{
  return reinterpret_cast<NativeVertexFormat*>(
      g_gfx_ops->create_vertex_format(reinterpret_cast<struct gfx_device*>(this),
                                      reinterpret_cast<const struct gfx_vertex_decl*>(&vtx_decl)));
}

inline void AbstractGfxDelete(AbstractGfx* object)
{
  if (!object)
    return;
  g_gfx_ops->device_delete(reinterpret_cast<struct gfx_device*>(object));
}
