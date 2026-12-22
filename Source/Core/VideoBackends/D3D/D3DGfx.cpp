// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D/D3DGfx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <strsafe.h>
#include <tuple>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"

#include "Core/Core.h"

#include "VideoBackends/D3D/D3DBase.h"
#include "VideoBackends/D3D/D3DBoundingBox.h"
#include "VideoBackends/D3D/D3DState.h"
#include "VideoBackends/D3D/DXPipeline.h"
#include "VideoBackends/D3D/DXShader.h"
#include "VideoBackends/D3D/DXTexture.h"

#include "VideoBackends/D3D/D3DPerfQuery.h"
#include "VideoBackends/D3D/D3DVertexManager.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/FrameOutput.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/XFMemory.h"

/* The calls this backend takes from VideoCommon, made the ones in use by InstallGfxOps */
static struct gfx_backend_ops s_gfx_ops;

namespace DX11
{
Gfx::Gfx(FrameOutput* output, float backbuffer_scale)
    : m_backbuffer_scale(backbuffer_scale), m_output(output)
{
  g_video_backend_kind = VIDEO_BACKEND_D3D11;
  InstallGfxOps();
}

Gfx::~Gfx()
{
  FrameOutputDelete(m_output);
}

bool Gfx::IsHeadless() const
{
  return !m_output;
}

AbstractTexture* Gfx::CreateTexture(const TextureConfig& config,
                                                    std::string_view name)
{
  return DXTexture::Create(config, name);
}

AbstractStagingTexture* Gfx::CreateStagingTexture(StagingTextureType type,
                                                                  const TextureConfig& config)
{
  return DXStagingTexture::Create(type, config);
}

AbstractFramebuffer*
Gfx::CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment)
{
  return DXFramebuffer::Create(static_cast<DXTexture*>(color_attachment),
                               static_cast<DXTexture*>(depth_attachment));
}

AbstractShader*
Gfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                            std::string_view name)
{
  ShaderBinary bytecode;
  if (!DXShader::CompileShader(D3DCommon::ShaderModel(D3D::feature_level), stage, source,
                               &bytecode))
    return nullptr;

  return DXShader::CreateFromBytecode(stage, bytecode, name);
}

AbstractShader* Gfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn,
                                           const void* arg, std::string_view name)
{
  ShaderBinary bytecode;
  if (!DXShader::CompileBuild(D3DCommon::ShaderModel(D3D::feature_level), stage, fn, arg,
                              &bytecode))
    return nullptr;

  return DXShader::CreateFromBytecode(stage, bytecode, name);
}

AbstractShader* Gfx::CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                            size_t length, std::string_view name)
{
  ShaderBinary bytecode;
  if (!ShaderBinaryCopy(&bytecode, data, length))
    return nullptr;
  return DXShader::CreateFromBytecode(stage, bytecode, name);
}

AbstractPipeline* Gfx::CreatePipeline(const AbstractPipelineConfig& config,
                                                      const void* cache_data,
                                                      size_t cache_data_length)
{
  return DXPipeline::Create(config);
}

void Gfx::SetPipeline(const AbstractPipeline* pipeline)
{
  const DXPipeline* dx_pipeline = static_cast<const DXPipeline*>(pipeline);
  if (m_current_pipeline == dx_pipeline)
    return;

  if (dx_pipeline)
  {
    D3D::stateman->SetRasterizerState(dx_pipeline->GetRasterizerState());
    D3D::stateman->SetDepthState(dx_pipeline->GetDepthState());
    D3D::stateman->SetBlendState(dx_pipeline->GetBlendState());
    D3D::stateman->SetPrimitiveTopology(dx_pipeline->GetPrimitiveTopology());
    D3D::stateman->SetInputLayout(dx_pipeline->GetInputLayout());
    D3D::stateman->SetVertexShader(dx_pipeline->GetVertexShader());
    D3D::stateman->SetGeometryShader(dx_pipeline->GetGeometryShader());
    D3D::stateman->SetPixelShader(dx_pipeline->GetPixelShader());
    D3D::stateman->SetIntegerRTV(dx_pipeline->UseLogicOp());
  }
  else
  {
    // These will be destroyed at pipeline destruction.
    D3D::stateman->SetInputLayout(nullptr);
    D3D::stateman->SetVertexShader(nullptr);
    D3D::stateman->SetGeometryShader(nullptr);
    D3D::stateman->SetPixelShader(nullptr);
  }
}

void Gfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  // TODO: Move to stateman
  m_scissor = CD3D11_RECT(rc.left, rc.top, std::max(rc.right, rc.left + 1),
                          std::max(rc.bottom, rc.top + 1));
  D3D::context->RSSetScissorRects(1, &m_scissor);
}

void Gfx::SetViewport(float x, float y, float width, float height, float near_depth,
                      float far_depth)
{
  // TODO: Move to stateman
  m_viewport = CD3D11_VIEWPORT(x, y, width, height, near_depth, far_depth);
  D3D::context->RSSetViewports(1, &m_viewport);
}

/* Everything bound on the context, again, after someone else used it. */
void Gfx::RestoreContext()
{
  D3D::stateman->Restore();
  D3D::context->RSSetViewports(1, &m_viewport);
  D3D::context->RSSetScissorRects(1, &m_scissor);
}

void Gfx::Draw(u32 base_vertex, u32 num_vertices)
{
  D3D::stateman->Apply();
  D3D::context->Draw(num_vertices, base_vertex);
}

void Gfx::DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
  D3D::stateman->Apply();
  D3D::context->DrawIndexed(num_indices, base_index, base_vertex);
}

void Gfx::DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                                u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z)
{
  D3D::stateman->SetComputeShader(static_cast<const DXShader*>(shader)->GetD3DComputeShader());
  D3D::stateman->SyncComputeBindings();
  D3D::context->Dispatch(groups_x, groups_y, groups_z);
}

bool Gfx::BindBackbuffer(const ClearColor& clear_color)
{
  AbstractFramebuffer* fb = m_output->Acquire();
  if (!fb)
    return false;
  SetAndClearFramebuffer(fb, clear_color);
  return true;
}

void Gfx::PresentBackbuffer()
{
  m_output->Present();
}

bool Gfx::PresentTexture(const AbstractTexture* texture, u32 width, u32 height)
{
  return m_output->PresentTexture(texture, width, height);
}

bool Gfx::IsTextureHeld(const AbstractTexture* texture)
{
  return m_output->IsTextureHeld(texture);
}

void Gfx::SetFramebuffer(AbstractFramebuffer* framebuffer)
{
  if (m_current_framebuffer == framebuffer)
    return;

  // We can't leave the framebuffer bound as a texture and a render target.
  DXFramebuffer* fb = static_cast<DXFramebuffer*>(framebuffer);
  fb->Unbind();

  D3D::stateman->SetFramebuffer(fb);
  m_current_framebuffer = fb;
}

void Gfx::SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  SetFramebuffer(framebuffer);
}

void Gfx::SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value,
                                 float depth_value)
{
  SetFramebuffer(framebuffer);
  D3D::stateman->Apply();

  DXFramebuffer* fb = static_cast<DXFramebuffer*>(framebuffer);
  fb->Clear(color_value, depth_value);
}

void Gfx::SetTexture(u32 index, const AbstractTexture* texture)
{
  D3D::stateman->SetTexture(index, texture ? static_cast<const DXTexture*>(texture)->GetD3DSRV() :
                                             nullptr);
}

void Gfx::SetSamplerState(u32 index, const SamplerState& state)
{
  D3D::stateman->SetSampler(index, m_state_cache.Get(state));
}

void Gfx::SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write)
{
  D3D::stateman->SetComputeUAV(index,
                               texture ? static_cast<DXTexture*>(texture)->GetD3DUAV() : nullptr);
}

void Gfx::UnbindTexture(const AbstractTexture* texture)
{
  if (D3D::stateman->UnsetTexture(static_cast<const DXTexture*>(texture)->GetD3DSRV()) != 0)
    D3D::stateman->ApplyTextures();
}

void Gfx::Flush()
{
  D3D::context->Flush();
}

void Gfx::WaitForGPUIdle()
{
  // There is no glFinish() equivalent in D3D.
  D3D::context->Flush();
}

SurfaceInfo Gfx::GetSurfaceInfo() const
{
  return {m_output ? m_output->GetWidth() : 0, m_output ? m_output->GetHeight() : 0,
          m_backbuffer_scale,
          m_output ? m_output->GetFormat() : AbstractTextureFormat::Undefined};
}

}  // namespace DX11

/* The backend interface's calls into this backend (VideoCommon/GfxBackend.h) */
extern "C" {
static void dx11_set_pipeline(struct gfx_device* self, const struct gfx_pipeline* pipeline)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetPipeline(reinterpret_cast<const AbstractPipeline*>(pipeline));
}

static void dx11_set_texture(struct gfx_device* self, uint32_t index,
                             const struct gfx_texture* texture)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetTexture(index, reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx11_set_sampler_state(struct gfx_device* self, uint32_t index,
                                   const struct gfx_sampler_state* state)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetSamplerState(index, *reinterpret_cast<const SamplerState*>(state));
}

static void dx11_upload_uniforms(struct gfx_vertex_manager* self)
{
  static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))->UploadUniforms();
}

static void dx11_commit_buffer(struct gfx_vertex_manager* self, uint32_t num_vertices,
                               uint32_t vertex_stride, uint32_t num_indices,
                               uint32_t* out_base_vertex, uint32_t* out_base_index)
{
  static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->CommitBuffer(num_vertices, vertex_stride, num_indices, out_base_vertex, out_base_index);
}

static void dx11_draw_indexed(struct gfx_device* self, uint32_t base_index, uint32_t num_indices,
                              uint32_t base_vertex)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DrawIndexed(base_index, num_indices, base_vertex);
}

static void dx11_draw(struct gfx_device* self, uint32_t base_vertex, uint32_t num_vertices)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->Draw(base_vertex, num_vertices);
}

static void dx11_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->ResetBuffer(vertex_stride);
}

static void dx11_enable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->EnableQuery(static_cast<PerfQueryGroup>(group));
}

static void dx11_disable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->DisableQuery(static_cast<PerfQueryGroup>(group));
}

static void dx11_set_viewport(struct gfx_device* self, float x, float y, float width, float height,
                              float near_depth, float far_depth)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetViewport(x, y, width, height, near_depth, far_depth);
}

static void dx11_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetScissorRect(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect));
}

static void dx11_set_compute_image_texture(struct gfx_device* self, uint32_t index,
                                           struct gfx_texture* texture, bool read, bool write)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetComputeImageTexture(index, reinterpret_cast<AbstractTexture*>(texture), read, write);
}

static void dx11_unbind_texture(struct gfx_device* self, const struct gfx_texture* texture)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->UnbindTexture(reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx11_set_framebuffer(struct gfx_device* self, struct gfx_framebuffer* framebuffer)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx11_set_and_discard_framebuffer(struct gfx_device* self,
                                             struct gfx_framebuffer* framebuffer)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndDiscardFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx11_set_and_clear_framebuffer(struct gfx_device* self,
                                           struct gfx_framebuffer* framebuffer, const float* color,
                                           float depth)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndClearFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer),
                               *reinterpret_cast<const ClearColor*>(color), depth);
}

static void dx11_dispatch_compute_shader(struct gfx_device* self, const struct gfx_shader* shader,
                                         uint32_t groupsize_x, uint32_t groupsize_y,
                                         uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y,
                                         uint32_t groups_z)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DispatchComputeShader(reinterpret_cast<const AbstractShader*>(shader), groupsize_x,
                              groupsize_y, groupsize_z, groups_x, groups_y, groups_z);
}

static void dx11_upload_utility_uniforms(struct gfx_vertex_manager* self, const void* uniforms,
                                         uint32_t uniforms_size)
{
  static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadUtilityUniforms(uniforms, uniforms_size);
}

static bool dx11_upload_texel_buffer(struct gfx_vertex_manager* self, const void* data,
                                     uint32_t data_size, uint32_t format, uint32_t* out_offset)
{
  return static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset);
}

static bool dx11_upload_texel_buffer_palette(struct gfx_vertex_manager* self, const void* data,
                                             uint32_t data_size, uint32_t format,
                                             uint32_t* out_offset, const void* palette_data,
                                             uint32_t palette_size, uint32_t palette_format,
                                             uint32_t* out_palette_offset)
{
  return static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset,
                          palette_data, palette_size,
                          static_cast<TexelBufferFormat>(palette_format), out_palette_offset);
}

static bool dx11_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  return static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->BindBackbuffer(*reinterpret_cast<const ClearColor*>(clear_color));
}

static void dx11_present_backbuffer(struct gfx_device* self)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->PresentBackbuffer();
}

static bool dx11_present_texture(struct gfx_device* self, const struct gfx_texture* texture,
                                 uint32_t width, uint32_t height)
{
  return static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->PresentTexture(reinterpret_cast<const AbstractTexture*>(texture), width, height);
}

static bool dx11_is_texture_held(struct gfx_device* self, const struct gfx_texture* texture)
{
  return static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->IsTextureHeld(reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx11_flush(struct gfx_device* self)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->Flush();
}

static void dx11_wait_for_gpu_idle(struct gfx_device* self)
{
  static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->WaitForGPUIdle();
}

static struct gfx_surface_info dx11_get_surface_info(const struct gfx_device* self)
{
  return GfxSurfaceInfo(
      static_cast<const DX11::Gfx*>(reinterpret_cast<const AbstractGfx*>(self))->GetSurfaceInfo());
}

static bool dx11_is_headless(const struct gfx_device* self)
{
  return static_cast<const DX11::Gfx*>(reinterpret_cast<const AbstractGfx*>(self))->IsHeadless();
}

static struct gfx_texture* dx11_create_texture(struct gfx_device* self,
                                               const struct gfx_texture_config* config,
                                               const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_texture*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateTexture(*reinterpret_cast<const TextureConfig*>(config),
                          std::string_view(name, name_len)));
}

static struct gfx_staging_texture*
dx11_create_staging_texture(struct gfx_device* self, uint32_t type,
                            const struct gfx_texture_config* config)
{
  return reinterpret_cast<struct gfx_staging_texture*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateStagingTexture(static_cast<StagingTextureType>(type),
                                 *reinterpret_cast<const TextureConfig*>(config)));
}

static struct gfx_framebuffer* dx11_create_framebuffer(struct gfx_device* self,
                                                       struct gfx_texture* color_attachment,
                                                       struct gfx_texture* depth_attachment)
{
  return reinterpret_cast<struct gfx_framebuffer*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateFramebuffer(reinterpret_cast<AbstractTexture*>(color_attachment),
                              reinterpret_cast<AbstractTexture*>(depth_attachment)));
}

static struct gfx_shader* dx11_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                         struct shader_code* source,
                                                         const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromSource(static_cast<ShaderStage>(stage),
                                   reinterpret_cast<ShaderCode*>(source),
                                   std::string_view(name, name_len)));
}

static struct gfx_shader* dx11_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                        shader_build_fn fn, const void* arg,
                                                        const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBuild(static_cast<ShaderStage>(stage), fn, arg,
                                  std::string_view(name, name_len)));
}

static struct gfx_shader* dx11_create_shader_from_binary(struct gfx_device* self, uint32_t stage,
                                                         const void* data, size_t length,
                                                         const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBinary(static_cast<ShaderStage>(stage), data, length,
                                   std::string_view(name, name_len)));
}

static struct gfx_vertex_format* dx11_create_vertex_format(struct gfx_device* self,
                                                           const struct gfx_vertex_decl* decl)
{
  return reinterpret_cast<struct gfx_vertex_format*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateNativeVertexFormat(*reinterpret_cast<const PortableVertexDeclaration*>(decl)));
}

static struct gfx_pipeline* dx11_create_pipeline(struct gfx_device* self,
                                                 const struct gfx_pipeline_config* config,
                                                 const void* cache_data, size_t cache_data_length)
{
  return reinterpret_cast<struct gfx_pipeline*>(
      static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreatePipeline(*reinterpret_cast<const AbstractPipelineConfig*>(config), cache_data,
                           cache_data_length));
}

static void dx11_texture_delete(struct gfx_texture* texture)
{
  delete static_cast<DX11::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture));
}

static void dx11_texture_copy_rectangle(struct gfx_texture* texture, const struct gfx_texture* src,
                                        const struct gfx_rect* src_rect, uint32_t src_layer,
                                        uint32_t src_level, const struct gfx_rect* dst_rect,
                                        uint32_t dst_layer, uint32_t dst_level)
{
  static_cast<DX11::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->CopyRectangleFromTexture(
          reinterpret_cast<const AbstractTexture*>(src),
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer, src_level,
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer, dst_level);
}

static void dx11_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                                 const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  static_cast<DX11::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->ResolveFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), layer, level);
}

static void dx11_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                              uint32_t height, uint32_t row_length, const uint8_t* buffer,
                              size_t buffer_size, uint32_t layer)
{
  static_cast<DX11::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->Load(level, width, height, row_length, buffer, buffer_size, layer);
}

static void dx11_staging_delete(struct gfx_staging_texture* staging)
{
  delete static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging));
}

static void dx11_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                           const struct gfx_texture* src,
                                           const struct gfx_rect* src_rect, uint32_t src_layer,
                                           uint32_t src_level, const struct gfx_rect* dst_rect)
{
  static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                        *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer,
                        src_level, *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect));
}

static void dx11_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                         const struct gfx_rect* src_rect, struct gfx_texture* dst,
                                         const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                         uint32_t dst_level)
{
  static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyToTexture(*reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect),
                      reinterpret_cast<AbstractTexture*>(dst),
                      *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer,
                      dst_level);
}

static bool dx11_staging_map(struct gfx_staging_texture* staging)
{
  return static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Map();
}

static void dx11_staging_unmap(struct gfx_staging_texture* staging)
{
  static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Unmap();
}

static void dx11_staging_flush(struct gfx_staging_texture* staging)
{
  static_cast<DX11::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Flush();
}

static void dx11_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete static_cast<DX11::DXFramebuffer*>(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx11_shader_delete(struct gfx_shader* shader)
{
  delete static_cast<DX11::DXShader*>(reinterpret_cast<AbstractShader*>(shader));
}

static const uint8_t* dx11_shader_get_binary(const struct gfx_shader* shader, size_t* size)
{
  return static_cast<const DX11::DXShader*>(reinterpret_cast<const AbstractShader*>(shader))
      ->GetBinary(size);
}

static void dx11_pipeline_delete(struct gfx_pipeline* pipeline)
{
  delete static_cast<DX11::DXPipeline*>(reinterpret_cast<AbstractPipeline*>(pipeline));
}

static void dx11_vertex_format_delete(struct gfx_vertex_format* format)
{
  delete static_cast<DX11::D3DVertexFormat*>(reinterpret_cast<NativeVertexFormat*>(format));
}

static void dx11_device_delete(struct gfx_device* self)
{
  delete static_cast<DX11::Gfx*>(reinterpret_cast<AbstractGfx*>(self));
}

static void dx11_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self));
}

static bool dx11_vertex_manager_initialize(struct gfx_vertex_manager* self)
{
  return static_cast<DX11::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->Initialize();
}

static void dx11_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete static_cast<DX11::D3DBoundingBox*>(reinterpret_cast<BoundingBox*>(self));
}

static bool dx11_bounding_box_initialize(struct gfx_bounding_box* self)
{
  return static_cast<DX11::D3DBoundingBox*>(reinterpret_cast<BoundingBox*>(self))->Initialize();
}

static void dx11_bounding_box_read(struct gfx_bounding_box* self, uint32_t index, uint32_t length,
                                   int32_t* values)
{
  static_cast<DX11::D3DBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Read(index, length, values);
}

static void dx11_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                    const int32_t* values, uint32_t length)
{
  static_cast<DX11::D3DBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Write(index, values, length);
}

static void dx11_perf_query_delete(struct gfx_perf_query* self)
{
  delete static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self));
}

static void dx11_reset_query(struct gfx_perf_query* self)
{
  static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->ResetQuery();
}

static uint32_t dx11_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  return static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->GetQueryResult(static_cast<PerfQueryType>(type));
}

static void dx11_flush_results(struct gfx_perf_query* self)
{
  static_cast<DX11::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->FlushResults();
}

static bool dx11_is_flushed(const struct gfx_perf_query* self)
{
  return static_cast<const DX11::PerfQuery*>(reinterpret_cast<const PerfQueryBase*>(self))
      ->IsFlushed();
}
}

/* Makes this backend the one VideoCommon calls */
void DX11::InstallGfxOps()
{
  struct gfx_backend_ops ops = gfx_default_ops;
  ops.set_pipeline = dx11_set_pipeline;
  ops.set_texture = dx11_set_texture;
  ops.set_sampler_state = dx11_set_sampler_state;
  ops.upload_uniforms = dx11_upload_uniforms;
  ops.commit_buffer = dx11_commit_buffer;
  ops.draw_indexed = dx11_draw_indexed;
  ops.draw = dx11_draw;
  ops.reset_buffer = dx11_reset_buffer;
  ops.enable_query = dx11_enable_query;
  ops.disable_query = dx11_disable_query;
  ops.set_viewport = dx11_set_viewport;
  ops.set_scissor_rect = dx11_set_scissor_rect;
  ops.set_compute_image_texture = dx11_set_compute_image_texture;
  ops.unbind_texture = dx11_unbind_texture;
  ops.set_framebuffer = dx11_set_framebuffer;
  ops.set_and_discard_framebuffer = dx11_set_and_discard_framebuffer;
  ops.set_and_clear_framebuffer = dx11_set_and_clear_framebuffer;
  ops.dispatch_compute_shader = dx11_dispatch_compute_shader;
  ops.upload_utility_uniforms = dx11_upload_utility_uniforms;
  ops.upload_texel_buffer = dx11_upload_texel_buffer;
  ops.upload_texel_buffer_palette = dx11_upload_texel_buffer_palette;
  ops.bind_backbuffer = dx11_bind_backbuffer;
  ops.present_backbuffer = dx11_present_backbuffer;
  ops.present_texture = dx11_present_texture;
  ops.is_texture_held = dx11_is_texture_held;
  ops.flush = dx11_flush;
  ops.wait_for_gpu_idle = dx11_wait_for_gpu_idle;
  ops.get_surface_info = dx11_get_surface_info;
  ops.is_headless = dx11_is_headless;
  ops.create_texture = dx11_create_texture;
  ops.create_staging_texture = dx11_create_staging_texture;
  ops.create_framebuffer = dx11_create_framebuffer;
  ops.create_shader_from_source = dx11_create_shader_from_source;
  ops.create_shader_from_build = dx11_create_shader_from_build;
  ops.create_shader_from_binary = dx11_create_shader_from_binary;
  ops.create_vertex_format = dx11_create_vertex_format;
  ops.create_pipeline = dx11_create_pipeline;
  ops.texture_delete = dx11_texture_delete;
  ops.texture_copy_rectangle = dx11_texture_copy_rectangle;
  ops.texture_resolve = dx11_texture_resolve;
  ops.texture_load = dx11_texture_load;
  ops.staging_delete = dx11_staging_delete;
  ops.staging_copy_from_texture = dx11_staging_copy_from_texture;
  ops.staging_copy_to_texture = dx11_staging_copy_to_texture;
  ops.staging_map = dx11_staging_map;
  ops.staging_unmap = dx11_staging_unmap;
  ops.staging_flush = dx11_staging_flush;
  ops.framebuffer_delete = dx11_framebuffer_delete;
  ops.shader_delete = dx11_shader_delete;
  ops.shader_get_binary = dx11_shader_get_binary;
  ops.pipeline_delete = dx11_pipeline_delete;
  ops.vertex_format_delete = dx11_vertex_format_delete;
  ops.device_delete = dx11_device_delete;
  ops.vertex_manager_delete = dx11_vertex_manager_delete;
  ops.vertex_manager_initialize = dx11_vertex_manager_initialize;
  ops.bounding_box_delete = dx11_bounding_box_delete;
  ops.bounding_box_initialize = dx11_bounding_box_initialize;
  ops.bounding_box_read = dx11_bounding_box_read;
  ops.bounding_box_write = dx11_bounding_box_write;
  ops.perf_query_delete = dx11_perf_query_delete;
  ops.reset_query = dx11_reset_query;
  ops.get_query_result = dx11_get_query_result;
  ops.flush_results = dx11_flush_results;
  ops.is_flushed = dx11_is_flushed;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
