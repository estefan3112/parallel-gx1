// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/AbstractGfx.h"

#include "Common/Assert.h"
#include "Core/System.h"

#include <cstring>
#include <type_traits>

#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderGen.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoConfig.h"

AbstractGfx* g_gfx = nullptr;

/* The backend interface's view of what is bound (VideoCommon/GfxBackend.h) */
extern "C" struct gfx_framebuffer** gfx_device_framebuffer(struct gfx_device* self)
{
  return reinterpret_cast<struct gfx_framebuffer**>(
      &reinterpret_cast<AbstractGfx*>(self)->m_current_framebuffer);
}

extern "C" const struct gfx_pipeline** gfx_device_pipeline(struct gfx_device* self)
{
  return reinterpret_cast<const struct gfx_pipeline**>(
      &reinterpret_cast<AbstractGfx*>(self)->m_current_pipeline);
}

static void EFBSize(uint32_t* width, uint32_t* height)
{
  *width = g_framebuffer_manager->GetEFBWidth();
  *height = g_framebuffer_manager->GetEFBHeight();
}

/* What a backend written in C reads where VideoCommon keeps it (VideoCommon/GfxBackend.h) */
static const struct gfx_vertex_format* CurrentVertexFormat(void)
{
  return reinterpret_cast<const struct gfx_vertex_format*>(
      VertexLoaderManager::GetCurrentVertexFormat());
}

extern "C" void gfx_links_fill(struct gfx_links* out)
{
  Core::System& system = Core::System::GetInstance();
  pixel_shader_manager_t* const pixel = &system.GetPixelShaderManager();
  vertex_shader_manager_t* const vertex = &system.GetVertexShaderManager();
  geometry_shader_manager_t* const geometry = &system.GetGeometryShaderManager();
  const SamplerState point = RenderState::GetPointSamplerState();

  out->pixel.data = &pixel->constants;
  out->pixel.dirty = &pixel->dirty;
  out->pixel.size = sizeof(pixel->constants);
  out->vertex.data = &vertex->constants;
  out->vertex.dirty = &vertex->dirty;
  out->vertex.size = sizeof(vertex->constants);
  out->geometry.data = &geometry->constants;
  out->geometry.dirty = &geometry->dirty;
  out->geometry.size = sizeof(geometry->constants);
  out->point_sampler.tm0 = point.tm0.hex;
  out->point_sampler.tm1 = point.tm1.hex;
  out->max_vertex_bytes = VertexManagerBase::MAXVBUFFERSIZE;
  out->max_indices = VertexManagerBase::MAXIBUFFERSIZE;
  out->motion_block_bytes = MV_BLOCK_ROWS * 16;
  out->efb_size = EFBSize;
  out->current_vertex_format = CurrentVertexFormat;
}

/* The backend interface's structs are the classes' layout (VideoCommon/GfxBackend.h) */
#define GFX_SAME(c, cm, g, gm) static_assert(offsetof(c, cm) == offsetof(g, gm), #c "." #cm)
/* and the enums' values theirs */
#define GFX_ENUM(e, v) static_assert(static_cast<u32>(e) == (v), #e)
static_assert(sizeof(ShaderCode) == sizeof(shader_text));
GFX_ENUM(AbstractTextureFormat::RGBA8, GFX_TEXFMT_RGBA8);
GFX_ENUM(AbstractTextureFormat::BGRA8, GFX_TEXFMT_BGRA8);
GFX_ENUM(AbstractTextureFormat::RGB10_A2, GFX_TEXFMT_RGB10_A2);
GFX_ENUM(AbstractTextureFormat::RGBA16F, GFX_TEXFMT_RGBA16F);
GFX_ENUM(AbstractTextureFormat::DXT1, GFX_TEXFMT_DXT1);
GFX_ENUM(AbstractTextureFormat::DXT3, GFX_TEXFMT_DXT3);
GFX_ENUM(AbstractTextureFormat::DXT5, GFX_TEXFMT_DXT5);
GFX_ENUM(AbstractTextureFormat::BPTC, GFX_TEXFMT_BPTC);
GFX_ENUM(AbstractTextureFormat::R16, GFX_TEXFMT_R16);
GFX_ENUM(AbstractTextureFormat::D16, GFX_TEXFMT_D16);
GFX_ENUM(AbstractTextureFormat::D24_S8, GFX_TEXFMT_D24_S8);
GFX_ENUM(AbstractTextureFormat::R32F, GFX_TEXFMT_R32F);
GFX_ENUM(AbstractTextureFormat::D32F, GFX_TEXFMT_D32F);
GFX_ENUM(AbstractTextureFormat::D32F_S8, GFX_TEXFMT_D32F_S8);
GFX_ENUM(AbstractTextureFormat::RG16F, GFX_TEXFMT_RG16F);
GFX_ENUM(AbstractTextureFormat::Undefined, GFX_TEXFMT_UNDEFINED);
GFX_ENUM(ShaderAttrib::Position, GFX_ATTRIB_POSITION);
GFX_ENUM(ShaderAttrib::PositionMatrix, GFX_ATTRIB_POSITION_MATRIX);
GFX_ENUM(ShaderAttrib::Normal, GFX_ATTRIB_NORMAL);
GFX_ENUM(ShaderAttrib::Tangent, GFX_ATTRIB_TANGENT);
GFX_ENUM(ShaderAttrib::Binormal, GFX_ATTRIB_BINORMAL);
GFX_ENUM(ShaderAttrib::Color0, GFX_ATTRIB_COLOR0);
GFX_ENUM(ShaderAttrib::Color1, GFX_ATTRIB_COLOR1);
GFX_ENUM(ShaderAttrib::TexCoord0, GFX_ATTRIB_TEXCOORD0);
static_assert(sizeof(PerfQueryBase) == sizeof(gfx_perf_query));
static_assert(PQG_NUM_MEMBERS == GFX_PERF_QUERY_GROUPS);
static_assert(sizeof(TextureConfig) == sizeof(gfx_texture_config));
GFX_SAME(TextureConfig, width, gfx_texture_config, width);
GFX_SAME(TextureConfig, height, gfx_texture_config, height);
GFX_SAME(TextureConfig, levels, gfx_texture_config, levels);
GFX_SAME(TextureConfig, layers, gfx_texture_config, layers);
GFX_SAME(TextureConfig, samples, gfx_texture_config, samples);
GFX_SAME(TextureConfig, format, gfx_texture_config, format);
GFX_SAME(TextureConfig, flags, gfx_texture_config, flags);
GFX_SAME(TextureConfig, type, gfx_texture_config, type);
static_assert(sizeof(AbstractTextureFormat) == sizeof(uint32_t));
static_assert(sizeof(SamplerState) == sizeof(gfx_sampler_state));
static_assert(sizeof(AttributeFormat) == sizeof(gfx_attribute));
GFX_SAME(AttributeFormat, type, gfx_attribute, type);
GFX_SAME(AttributeFormat, components, gfx_attribute, components);
GFX_SAME(AttributeFormat, offset, gfx_attribute, offset);
GFX_SAME(AttributeFormat, enable, gfx_attribute, enable);
GFX_SAME(AttributeFormat, integer, gfx_attribute, integer);
static_assert(sizeof(PortableVertexDeclaration) == sizeof(gfx_vertex_decl));
GFX_SAME(PortableVertexDeclaration, position, gfx_vertex_decl, position);
GFX_SAME(PortableVertexDeclaration, normals, gfx_vertex_decl, normals);
GFX_SAME(PortableVertexDeclaration, colors, gfx_vertex_decl, colors);
GFX_SAME(PortableVertexDeclaration, texcoords, gfx_vertex_decl, texcoords);
GFX_SAME(PortableVertexDeclaration, posmtx, gfx_vertex_decl, posmtx);
static_assert(sizeof(AbstractPipelineConfig) == sizeof(gfx_pipeline_config));
GFX_SAME(AbstractPipelineConfig, vertex_format, gfx_pipeline_config, vertex_format);
GFX_SAME(AbstractPipelineConfig, vertex_shader, gfx_pipeline_config, vertex_shader);
GFX_SAME(AbstractPipelineConfig, geometry_shader, gfx_pipeline_config, geometry_shader);
GFX_SAME(AbstractPipelineConfig, pixel_shader, gfx_pipeline_config, pixel_shader);
GFX_SAME(AbstractPipelineConfig, rasterization_state, gfx_pipeline_config, rasterization);
GFX_SAME(AbstractPipelineConfig, depth_state, gfx_pipeline_config, depth);
GFX_SAME(AbstractPipelineConfig, blending_state, gfx_pipeline_config, blending);
GFX_SAME(AbstractPipelineConfig, framebuffer_state, gfx_pipeline_config, framebuffer);
GFX_SAME(AbstractPipelineConfig, usage, gfx_pipeline_config, usage);
/* a class with its data in one access is laid out as its struct is */
static_assert(std::is_standard_layout_v<AbstractTexture> &&
              sizeof(AbstractTexture) == sizeof(gfx_texture));
static_assert(std::is_standard_layout_v<AbstractFramebuffer> &&
              sizeof(AbstractFramebuffer) == sizeof(gfx_framebuffer));
static_assert(std::is_standard_layout_v<AbstractShader> &&
              sizeof(AbstractShader) == sizeof(gfx_shader));
static_assert(std::is_standard_layout_v<NativeVertexFormat> &&
              sizeof(NativeVertexFormat) == sizeof(gfx_vertex_format));
static_assert(std::is_standard_layout_v<AbstractPipeline> &&
              sizeof(AbstractPipeline) == sizeof(gfx_pipeline));
GFX_SAME(AbstractPipeline, m_config, gfx_pipeline, config);
static_assert(std::is_standard_layout_v<AbstractStagingTexture> &&
              sizeof(AbstractStagingTexture) == sizeof(gfx_staging_texture));
GFX_SAME(AbstractStagingTexture, m_transfer_fence, gfx_staging_texture, transfer_fence);
GFX_SAME(AbstractStagingTexture, m_transfer_sync, gfx_staging_texture, transfer_sync);
GFX_SAME(AbstractStagingTexture, m_persistent_map, gfx_staging_texture, persistent_map);
GFX_SAME(AbstractStagingTexture, m_type, gfx_staging_texture, type);
GFX_SAME(AbstractStagingTexture, m_config, gfx_staging_texture, config);
GFX_SAME(AbstractStagingTexture, m_texel_size, gfx_staging_texture, texel_size);
GFX_SAME(AbstractStagingTexture, m_map_pointer, gfx_staging_texture, map_pointer);
GFX_SAME(AbstractStagingTexture, m_map_stride, gfx_staging_texture, map_stride);
GFX_SAME(AbstractStagingTexture, m_needs_flush, gfx_staging_texture, needs_flush);
#undef GFX_SAME

AbstractGfx::AbstractGfx()
{
  event_hook_register(
      &m_config_changed, &GetVideoEvents().config_changed_event,
      [](void* user, void* bits) {
        static_cast<AbstractGfx*>(user)->OnConfigChanged(*static_cast<const u32*>(bits));
      },
      this);
}

AbstractGfx::~AbstractGfx()
{
  event_hook_remove(&m_config_changed);
}

void AbstractGfx::BaseBeginUtilityDrawing()
{
  g_vertex_manager->Flush();
}

void AbstractGfx::BaseEndUtilityDrawing()
{
  // Reset framebuffer. Pipeline will be reset at next draw.
  g_framebuffer_manager->BindEFBFramebuffer();

  // Reset our viewport and scissor to the last stored value
  SetViewport(m_viewport_and_scissor.viewport_x, m_viewport_and_scissor.viewport_y,
              m_viewport_and_scissor.viewport_width, m_viewport_and_scissor.viewport_height,
              m_viewport_and_scissor.viewport_near_depth,
              m_viewport_and_scissor.viewport_far_depth);
  SetScissorRect(m_viewport_and_scissor.scissor_rect);
}

void AbstractGfx::BaseSetFramebuffer(AbstractFramebuffer* framebuffer)
{
  m_current_framebuffer = framebuffer;
}

void AbstractGfx::BaseSetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  m_current_framebuffer = framebuffer;
}

void AbstractGfx::BaseSetAndClearFramebuffer(AbstractFramebuffer* framebuffer,
                                             const ClearColor& color_value, float depth_value)
{
  m_current_framebuffer = framebuffer;
}

void AbstractGfx::BaseClearRegion(const struct gfx_rect& target_rc, bool colorEnable,
                                  bool alphaEnable, bool zEnable, u32 color, u32 z)
{
  // This is a generic fallback for any ClearRegion operations that backends don't support.
  // It simply draws a Quad.

  BeginUtilityDrawing();

  // Set up uniforms.
  struct Uniforms
  {
    float clear_color[4];
    float clear_depth;
    float padding1, padding2, padding3;
  };
  static_assert(std::is_standard_layout<Uniforms>::value);
  Uniforms uniforms = {{static_cast<float>((color >> 16) & 0xFF) / 255.0f,
                        static_cast<float>((color >> 8) & 0xFF) / 255.0f,
                        static_cast<float>((color >> 0) & 0xFF) / 255.0f,
                        static_cast<float>((color >> 24) & 0xFF) / 255.0f},
                       static_cast<float>(z & 0xFFFFFF) / 16777216.0f};
  if (!g_backend_info.bSupportsReversedDepthRange)
    uniforms.clear_depth = 1.0f - uniforms.clear_depth;
  g_vertex_manager->UploadUtilityUniforms(&uniforms, sizeof(uniforms));

  g_gfx->SetPipeline(g_framebuffer_manager->GetClearPipeline(colorEnable, alphaEnable, zEnable));
  g_gfx->SetViewportAndScissor(target_rc);
  g_gfx->Draw(0, 3);
  EndUtilityDrawing();
}

void AbstractGfx::StoreViewportAndScissor(const ViewportAndScissor& viewport_and_scissor)
{
  m_viewport_and_scissor = viewport_and_scissor;
}

void AbstractGfx::SetViewportAndScissor(const struct gfx_rect& rect, float min_depth,
                                        float max_depth)
{
  SetViewport(static_cast<float>(rect.left), static_cast<float>(rect.top),
              static_cast<float>(gfx_rect_width(&rect)), static_cast<float>(gfx_rect_height(&rect)),
              min_depth, max_depth);
  SetScissorRect(rect);
}

void AbstractGfx::BaseScaleTexture(AbstractFramebuffer* dst_framebuffer,
                                   const struct gfx_rect& dst_rect,
                                   const AbstractTexture* src_texture,
                                   const struct gfx_rect& src_rect)
{
  ASSERT(dst_framebuffer->GetColorFormat() == AbstractTextureFormat::RGBA8);

  BeginUtilityDrawing();

  // The shader needs to know the source rectangle.
  const auto converted_src_rect =
      ConvertFramebufferRectangle(src_rect, src_texture->GetWidth(), src_texture->GetHeight());
  const float rcp_src_width = 1.0f / src_texture->GetWidth();
  const float rcp_src_height = 1.0f / src_texture->GetHeight();
  const float uniforms[4] = {converted_src_rect.left * rcp_src_width,
                             converted_src_rect.top * rcp_src_height,
                             gfx_rect_width(&converted_src_rect) * rcp_src_width,
                             gfx_rect_height(&converted_src_rect) * rcp_src_height};
  g_vertex_manager->UploadUtilityUniforms(uniforms, sizeof(uniforms));

  // Discard if we're overwriting the whole thing.
  if (static_cast<u32>(gfx_rect_width(&dst_rect)) == dst_framebuffer->GetWidth() &&
      static_cast<u32>(gfx_rect_height(&dst_rect)) == dst_framebuffer->GetHeight())
  {
    SetAndDiscardFramebuffer(dst_framebuffer);
  }
  else
  {
    SetFramebuffer(dst_framebuffer);
  }

  SetViewportAndScissor(ConvertFramebufferRectangle(dst_rect, dst_framebuffer));
  SetPipeline(dst_framebuffer->GetLayers() > 1 ? g_shader_cache->GetRGBA8StereoCopyPipeline() :
                                                 g_shader_cache->GetRGBA8CopyPipeline());
  SetTexture(0, src_texture);
  SetSamplerState(0, RenderState::GetLinearSamplerState());
  Draw(0, 3);
  EndUtilityDrawing();
  if (dst_framebuffer->GetColorAttachment())
    dst_framebuffer->GetColorAttachment()->FinishedRendering();
}

struct gfx_rect
AbstractGfx::ConvertFramebufferRectangle(const struct gfx_rect& rect,
                                         const AbstractFramebuffer* framebuffer) const
{
  return ConvertFramebufferRectangle(rect, framebuffer->GetWidth(), framebuffer->GetHeight());
}

struct gfx_rect AbstractGfx::ConvertFramebufferRectangle(const struct gfx_rect& rect, u32 fb_width,
                                                         u32 fb_height) const
{
  struct gfx_rect ret = rect;
  if (g_backend_info.bUsesLowerLeftOrigin)
  {
    ret.top = fb_height - rect.bottom;
    ret.bottom = fb_height - rect.top;
  }
  return ret;
}

void AbstractGfx::BaseOnConfigChanged(u32 changed_bits)
{
  // If there's any shader changes, wait for the GPU to finish before destroying anything.
  if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
  {
    WaitForGPUIdle();
    SetPipeline(nullptr);
  }
}

AbstractShader* AbstractGfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                                                    std::string_view name)
{
  STUTTER_MARK(t);
  AbstractShader* const shader =
      reinterpret_cast<AbstractShader*>(g_gfx_ops->create_shader_from_source(
          reinterpret_cast<struct gfx_device*>(this), static_cast<uint32_t>(stage),
          reinterpret_cast<struct shader_code*>(source), name.data(), name.size()));
  STUTTER_SINCE(STUTTER_SHADER_CREATE, t);
  return shader;
}

AbstractShader* AbstractGfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn,
                                                   const void* arg, std::string_view name)
{
  STUTTER_MARK(t);
  AbstractShader* const shader =
      reinterpret_cast<AbstractShader*>(g_gfx_ops->create_shader_from_build(
          reinterpret_cast<struct gfx_device*>(this), static_cast<uint32_t>(stage), fn, arg,
          name.data(), name.size()));
  STUTTER_SINCE(STUTTER_SHADER_CREATE, t);
  return shader;
}

AbstractPipeline* AbstractGfx::CreatePipeline(const AbstractPipelineConfig& config,
                                              const void* cache_data, size_t cache_data_length)
{
  STUTTER_MARK(t);
  AbstractPipeline* const pipeline = reinterpret_cast<AbstractPipeline*>(g_gfx_ops->create_pipeline(
      reinterpret_cast<struct gfx_device*>(this),
      reinterpret_cast<const struct gfx_pipeline_config*>(&config), cache_data, cache_data_length));
  STUTTER_SINCE(STUTTER_PIPELINE_CREATE, t);
  return pipeline;
}

/* The backend interface's defaults: what a backend that does not do something itself gets
 * (VideoCommon/GfxBackend.h) */
extern "C" {
static void gfx_default_set_pipeline(struct gfx_device* self, const struct gfx_pipeline* pipeline)
{
  (void)self;
  (void)pipeline;
}

static void gfx_default_set_draw_state(struct gfx_device* self, uint32_t rasterization,
                                       uint32_t depth, uint32_t blending)
{
  (void)self;
  (void)rasterization;
  (void)depth;
  (void)blending;
}

static void gfx_default_set_texture(struct gfx_device* self, uint32_t index,
                                    const struct gfx_texture* texture)
{
  (void)self;
  (void)index;
  (void)texture;
}

static void gfx_default_set_sampler_state(struct gfx_device* self, uint32_t index,
                                          const struct gfx_sampler_state* state)
{
  (void)self;
  (void)index;
  (void)state;
}

static void gfx_default_upload_uniforms(struct gfx_vertex_manager* self)
{
  (void)self;
}

static void gfx_default_commit_buffer(struct gfx_vertex_manager* self, uint32_t num_vertices,
                                      uint32_t vertex_stride, uint32_t num_indices,
                                      uint32_t* out_base_vertex, uint32_t* out_base_index)
{
  (void)self;
  (void)num_vertices;
  (void)vertex_stride;
  (void)num_indices;
  *out_base_vertex = 0;
  *out_base_index = 0;
}

static void gfx_default_draw_current_batch(struct gfx_vertex_manager* self, uint32_t base_index,
                                           uint32_t num_indices, uint32_t base_vertex)
{
  reinterpret_cast<VertexManagerBase*>(self)->BaseDrawCurrentBatch(base_index, num_indices,
                                                                   base_vertex);
}

static void gfx_default_draw_indexed(struct gfx_device* self, uint32_t base_index,
                                     uint32_t num_indices, uint32_t base_vertex)
{
  (void)self;
  (void)base_index;
  (void)num_indices;
  (void)base_vertex;
}

static void gfx_default_draw(struct gfx_device* self, uint32_t base_vertex, uint32_t num_vertices)
{
  (void)self;
  (void)base_vertex;
  (void)num_vertices;
}

static void gfx_default_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  reinterpret_cast<VertexManagerBase*>(self)->BaseResetBuffer(vertex_stride);
}

static struct gfx_data_reader
gfx_default_prepare_for_additional_data(struct gfx_vertex_manager* self, uint32_t primitive,
                                        uint32_t count, uint32_t stride, bool cullall)
{
  return GfxDataReader(reinterpret_cast<VertexManagerBase*>(self)->BasePrepareForAdditionalData(
      static_cast<OpcodeDecoder::Primitive>(primitive), count, stride, cullall));
}

static void gfx_default_enable_query(struct gfx_perf_query* self, uint32_t group)
{
  (void)self;
  (void)group;
}

static void gfx_default_disable_query(struct gfx_perf_query* self, uint32_t group)
{
  (void)self;
  (void)group;
}

static void gfx_default_set_viewport(struct gfx_device* self, float x, float y, float width,
                                     float height, float near_depth, float far_depth)
{
  (void)self;
  (void)x;
  (void)y;
  (void)width;
  (void)height;
  (void)near_depth;
  (void)far_depth;
}

static void gfx_default_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  (void)self;
  (void)rect;
}

static void gfx_default_set_compute_image_texture(struct gfx_device* self, uint32_t index,
                                                  struct gfx_texture* texture, bool read,
                                                  bool write)
{
  (void)self;
  (void)index;
  (void)texture;
  (void)read;
  (void)write;
}

static void gfx_default_unbind_texture(struct gfx_device* self, const struct gfx_texture* texture)
{
  (void)self;
  (void)texture;
}

static void gfx_default_set_framebuffer(struct gfx_device* self,
                                        struct gfx_framebuffer* framebuffer)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseSetFramebuffer(
      reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void gfx_default_set_and_discard_framebuffer(struct gfx_device* self,
                                                    struct gfx_framebuffer* framebuffer)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseSetAndDiscardFramebuffer(
      reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void gfx_default_set_and_clear_framebuffer(struct gfx_device* self,
                                                  struct gfx_framebuffer* framebuffer,
                                                  const float* color, float depth)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseSetAndClearFramebuffer(
      reinterpret_cast<AbstractFramebuffer*>(framebuffer),
      *reinterpret_cast<const ClearColor*>(color), depth);
}

static void gfx_default_clear_region(struct gfx_device* self, const struct gfx_rect* rect,
                                     bool color_enable, bool alpha_enable, bool z_enable,
                                     uint32_t color, uint32_t z)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseClearRegion(*rect, color_enable, alpha_enable, z_enable,
                                                        color, z);
}

static void gfx_default_dispatch_compute_shader(struct gfx_device* self,
                                                const struct gfx_shader* shader,
                                                uint32_t groupsize_x, uint32_t groupsize_y,
                                                uint32_t groupsize_z, uint32_t groups_x,
                                                uint32_t groups_y, uint32_t groups_z)
{
  (void)self;
  (void)shader;
  (void)groupsize_x;
  (void)groupsize_y;
  (void)groupsize_z;
  (void)groups_x;
  (void)groups_y;
  (void)groups_z;
}

static bool gfx_default_decode_texture_ahead(struct gfx_device* self,
                                             const struct gfx_shader* shader, uint32_t groupsize_x,
                                             uint32_t groupsize_y, uint32_t groups_x,
                                             uint32_t groups_y, struct gfx_texture* scratch,
                                             struct gfx_texture* dst, const struct gfx_rect* rect,
                                             uint32_t dst_level)
{
  (void)self;
  (void)shader;
  (void)groupsize_x;
  (void)groupsize_y;
  (void)groups_x;
  (void)groups_y;
  (void)scratch;
  (void)dst;
  (void)rect;
  (void)dst_level;
  return false;
}

static void gfx_default_begin_utility_drawing(struct gfx_device* self)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseBeginUtilityDrawing();
}

static void gfx_default_end_utility_drawing(struct gfx_device* self)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseEndUtilityDrawing();
}

static void gfx_default_upload_utility_uniforms(struct gfx_vertex_manager* self,
                                                const void* uniforms, uint32_t uniforms_size)
{
  (void)self;
  (void)uniforms;
  (void)uniforms_size;
}

static bool gfx_default_upload_texel_buffer(struct gfx_vertex_manager* self, const void* data,
                                            uint32_t data_size, uint32_t format,
                                            uint32_t* out_offset)
{
  (void)self;
  (void)data;
  (void)data_size;
  (void)format;
  (void)out_offset;
  return false;
}

static bool gfx_default_upload_texel_buffer_palette(struct gfx_vertex_manager* self,
                                                    const void* data, uint32_t data_size,
                                                    uint32_t format, uint32_t* out_offset,
                                                    const void* palette_data, uint32_t palette_size,
                                                    uint32_t palette_format,
                                                    uint32_t* out_palette_offset)
{
  (void)self;
  (void)data;
  (void)data_size;
  (void)format;
  (void)out_offset;
  (void)palette_data;
  (void)palette_size;
  (void)palette_format;
  (void)out_palette_offset;
  return false;
}

static void gfx_default_scale_texture(struct gfx_device* self,
                                      struct gfx_framebuffer* dst_framebuffer,
                                      const struct gfx_rect* dst_rect,
                                      const struct gfx_texture* src_texture,
                                      const struct gfx_rect* src_rect)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseScaleTexture(
      reinterpret_cast<AbstractFramebuffer*>(dst_framebuffer), *dst_rect,
      reinterpret_cast<const AbstractTexture*>(src_texture), *src_rect);
}

static bool gfx_default_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  (void)self;
  (void)clear_color;
  return true;
}

static void gfx_default_present_backbuffer(struct gfx_device* self)
{
  (void)self;
}

static bool gfx_default_present_texture(struct gfx_device* self, const struct gfx_texture* texture,
                                        uint32_t width, uint32_t height)
{
  (void)self;
  (void)texture;
  (void)width;
  (void)height;
  return false;
}

static bool gfx_default_is_texture_held(struct gfx_device* self, const struct gfx_texture* texture)
{
  (void)self;
  (void)texture;
  return false;
}

static void gfx_default_flush(struct gfx_device* self)
{
  (void)self;
}

static void gfx_default_wait_for_gpu_idle(struct gfx_device* self)
{
  (void)self;
}

static void gfx_default_select_left_buffer(struct gfx_device* self)
{
  (void)self;
}

static void gfx_default_select_right_buffer(struct gfx_device* self)
{
  (void)self;
}

static void gfx_default_select_main_buffer(struct gfx_device* self)
{
  (void)self;
}

static void gfx_default_show_image(struct gfx_device* self,
                                   const struct gfx_texture* source_texture,
                                   const struct gfx_rect* source_rect)
{
  (void)self;
  (void)source_texture;
  (void)source_rect;
}

static struct gfx_surface_info gfx_default_get_surface_info(const struct gfx_device* self)
{
  (void)self;
  gfx_surface_info info;
  info.width = 0;
  info.height = 0;
  info.scale = 0.0f;
  info.format = GFX_TEXFMT_RGBA8;
  return info;
}

static void gfx_default_on_config_changed(struct gfx_device* self, uint32_t changed_bits)
{
  reinterpret_cast<AbstractGfx*>(self)->BaseOnConfigChanged(changed_bits);
}

static bool gfx_default_is_headless(const struct gfx_device* self)
{
  (void)self;
  return true;
}

static bool gfx_default_supports_utility_drawing(const struct gfx_device* self)
{
  (void)self;
  return true;
}

static bool gfx_default_compiles_shaders_on_its_own_threads(const struct gfx_device* self)
{
  (void)self;
  return false;
}

static struct gfx_texture* gfx_default_create_texture(struct gfx_device* self,
                                                      const struct gfx_texture_config* config,
                                                      const char* name, size_t name_len)
{
  (void)self;
  (void)config;
  (void)name;
  (void)name_len;
  return NULL;
}

static struct gfx_staging_texture*
gfx_default_create_staging_texture(struct gfx_device* self, uint32_t type,
                                   const struct gfx_texture_config* config)
{
  (void)self;
  (void)type;
  (void)config;
  return NULL;
}

static struct gfx_framebuffer* gfx_default_create_framebuffer(struct gfx_device* self,
                                                              struct gfx_texture* color_attachment,
                                                              struct gfx_texture* depth_attachment)
{
  (void)self;
  (void)color_attachment;
  (void)depth_attachment;
  return NULL;
}

static struct gfx_shader* gfx_default_create_shader_from_source(struct gfx_device* self,
                                                                uint32_t stage,
                                                                struct shader_code* source,
                                                                const char* name, size_t name_len)
{
  (void)self;
  (void)stage;
  (void)source;
  (void)name;
  (void)name_len;
  return NULL;
}

static struct gfx_shader* gfx_default_create_shader_from_build(struct gfx_device* self,
                                                               uint32_t stage, shader_build_fn fn,
                                                               const void* arg, const char* name,
                                                               size_t name_len)
{
  (void)self;
  (void)stage;
  (void)fn;
  (void)arg;
  (void)name;
  (void)name_len;
  return NULL;
}

static struct gfx_shader* gfx_default_create_shader_from_binary(struct gfx_device* self,
                                                                uint32_t stage, const void* data,
                                                                size_t length, const char* name,
                                                                size_t name_len)
{
  (void)self;
  (void)stage;
  (void)data;
  (void)length;
  (void)name;
  (void)name_len;
  return NULL;
}

static struct gfx_vertex_format*
gfx_default_create_vertex_format(struct gfx_device* self, const struct gfx_vertex_decl* decl)
{
  (void)self;
  (void)decl;
  return NULL;
}

static struct gfx_pipeline* gfx_default_create_pipeline(struct gfx_device* self,
                                                        const struct gfx_pipeline_config* config,
                                                        const void* cache_data,
                                                        size_t cache_data_length)
{
  (void)self;
  (void)config;
  (void)cache_data;
  (void)cache_data_length;
  return NULL;
}

static void gfx_default_texture_delete(struct gfx_texture* texture)
{
  delete reinterpret_cast<AbstractTexture*>(texture);
}

static void gfx_default_texture_copy_rectangle(struct gfx_texture* texture,
                                               const struct gfx_texture* src,
                                               const struct gfx_rect* src_rect, uint32_t src_layer,
                                               uint32_t src_level, const struct gfx_rect* dst_rect,
                                               uint32_t dst_layer, uint32_t dst_level)
{
  (void)texture;
  (void)src;
  (void)src_rect;
  (void)src_layer;
  (void)src_level;
  (void)dst_rect;
  (void)dst_layer;
  (void)dst_level;
}

static void gfx_default_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                                        const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  (void)texture;
  (void)src;
  (void)rect;
  (void)layer;
  (void)level;
}

static void gfx_default_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                                     uint32_t height, uint32_t row_length, const uint8_t* buffer,
                                     size_t buffer_size, uint32_t layer)
{
  (void)texture;
  (void)level;
  (void)width;
  (void)height;
  (void)row_length;
  (void)buffer;
  (void)buffer_size;
  (void)layer;
}

static uint8_t* gfx_default_texture_lend_load(struct gfx_texture* texture, uint32_t level,
                                              uint32_t width, uint32_t height, uint32_t row_length,
                                              size_t size, uint32_t layer)
{
  (void)texture;
  (void)level;
  (void)width;
  (void)height;
  (void)row_length;
  (void)size;
  (void)layer;
  return NULL;
}

static void gfx_default_texture_commit_load(struct gfx_texture* texture)
{
  (void)texture;
}

static void gfx_default_texture_finished_rendering(struct gfx_texture* texture)
{
  (void)texture;
}

static void gfx_default_staging_delete(struct gfx_staging_texture* staging)
{
  delete reinterpret_cast<AbstractStagingTexture*>(staging);
}

static void gfx_default_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                                  const struct gfx_texture* src,
                                                  const struct gfx_rect* src_rect,
                                                  uint32_t src_layer, uint32_t src_level,
                                                  const struct gfx_rect* dst_rect)
{
  (void)staging;
  (void)src;
  (void)src_rect;
  (void)src_layer;
  (void)src_level;
  (void)dst_rect;
}

static void gfx_default_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                                const struct gfx_rect* src_rect,
                                                struct gfx_texture* dst,
                                                const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                                uint32_t dst_level)
{
  (void)staging;
  (void)src_rect;
  (void)dst;
  (void)dst_rect;
  (void)dst_layer;
  (void)dst_level;
}

static bool gfx_default_staging_map(struct gfx_staging_texture* staging)
{
  (void)staging;
  return false;
}

static void gfx_default_staging_unmap(struct gfx_staging_texture* staging)
{
  (void)staging;
}

static void gfx_default_staging_flush(struct gfx_staging_texture* staging)
{
  (void)staging;
}

static void gfx_default_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete reinterpret_cast<AbstractFramebuffer*>(framebuffer);
}

static void gfx_default_shader_delete(struct gfx_shader* shader)
{
  delete reinterpret_cast<AbstractShader*>(shader);
}

static const uint8_t* gfx_default_shader_get_binary(const struct gfx_shader* shader, size_t* size)
{
  (void)shader;
  *size = 0;
  return NULL;
}

static void gfx_default_pipeline_delete(struct gfx_pipeline* pipeline)
{
  delete reinterpret_cast<AbstractPipeline*>(pipeline);
}

static size_t gfx_default_pipeline_write_cache_data(const struct gfx_pipeline* pipeline,
                                                    gfx_cache_reserve_fn reserve, void* ctx)
{
  (void)pipeline;
  (void)reserve;
  (void)ctx;
  return 0;
}

static bool gfx_default_pipeline_is_ready(const struct gfx_pipeline* pipeline)
{
  (void)pipeline;
  return true;
}

static bool gfx_default_pipeline_is_building(const struct gfx_pipeline* pipeline)
{
  (void)pipeline;
  return false;
}

static void gfx_default_vertex_format_delete(struct gfx_vertex_format* format)
{
  delete reinterpret_cast<NativeVertexFormat*>(format);
}

static void gfx_default_device_delete(struct gfx_device* self)
{
  delete reinterpret_cast<AbstractGfx*>(self);
}

static void gfx_default_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete reinterpret_cast<VertexManagerBase*>(self);
}

static bool gfx_default_vertex_manager_initialize(struct gfx_vertex_manager* self)
{
  return reinterpret_cast<VertexManagerBase*>(self)->BaseInitialize();
}

static void gfx_default_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete reinterpret_cast<BoundingBox*>(self);
}

static bool gfx_default_bounding_box_initialize(struct gfx_bounding_box* self)
{
  (void)self;
  return true;
}

static void gfx_default_bounding_box_read(struct gfx_bounding_box* self, uint32_t index,
                                          uint32_t length, int32_t* values)
{
  (void)self;
  (void)index;
  std::memset(values, 0, sizeof(*values) * length);
}

static void gfx_default_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                           const int32_t* values, uint32_t length)
{
  (void)self;
  (void)index;
  (void)values;
  (void)length;
}

static void gfx_default_perf_query_delete(struct gfx_perf_query* self)
{
  delete reinterpret_cast<PerfQueryBase*>(self);
}

static bool gfx_default_perf_query_initialize(struct gfx_perf_query* self)
{
  (void)self;
  return true;
}

static void gfx_default_reset_query(struct gfx_perf_query* self)
{
  (void)self;
}

static uint32_t gfx_default_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  (void)self;
  (void)type;
  return 0;
}

static void gfx_default_flush_results(struct gfx_perf_query* self)
{
  (void)self;
}

static bool gfx_default_is_flushed(const struct gfx_perf_query* self)
{
  (void)self;
  return true;
}

const struct gfx_backend_ops gfx_default_ops = {
    gfx_default_set_pipeline,
    gfx_default_set_draw_state,
    gfx_default_set_texture,
    gfx_default_set_sampler_state,
    gfx_default_upload_uniforms,
    gfx_default_commit_buffer,
    gfx_default_draw_current_batch,
    gfx_default_draw_indexed,
    gfx_default_draw,
    gfx_default_reset_buffer,
    gfx_default_prepare_for_additional_data,
    gfx_default_enable_query,
    gfx_default_disable_query,
    gfx_default_set_viewport,
    gfx_default_set_scissor_rect,
    gfx_default_set_compute_image_texture,
    gfx_default_unbind_texture,
    gfx_default_set_framebuffer,
    gfx_default_set_and_discard_framebuffer,
    gfx_default_set_and_clear_framebuffer,
    gfx_default_clear_region,
    gfx_default_dispatch_compute_shader,
    gfx_default_decode_texture_ahead,
    gfx_default_begin_utility_drawing,
    gfx_default_end_utility_drawing,
    gfx_default_upload_utility_uniforms,
    gfx_default_upload_texel_buffer,
    gfx_default_upload_texel_buffer_palette,
    gfx_default_scale_texture,
    gfx_default_bind_backbuffer,
    gfx_default_present_backbuffer,
    gfx_default_present_texture,
    gfx_default_is_texture_held,
    gfx_default_flush,
    gfx_default_wait_for_gpu_idle,
    gfx_default_select_left_buffer,
    gfx_default_select_right_buffer,
    gfx_default_select_main_buffer,
    gfx_default_show_image,
    gfx_default_get_surface_info,
    gfx_default_on_config_changed,
    gfx_default_is_headless,
    gfx_default_supports_utility_drawing,
    gfx_default_compiles_shaders_on_its_own_threads,
    gfx_default_create_texture,
    gfx_default_create_staging_texture,
    gfx_default_create_framebuffer,
    gfx_default_create_shader_from_source,
    gfx_default_create_shader_from_build,
    gfx_default_create_shader_from_binary,
    gfx_default_create_vertex_format,
    gfx_default_create_pipeline,
    gfx_default_texture_delete,
    gfx_default_texture_copy_rectangle,
    gfx_default_texture_resolve,
    gfx_default_texture_load,
    gfx_default_texture_lend_load,
    gfx_default_texture_commit_load,
    gfx_default_texture_finished_rendering,
    gfx_default_staging_delete,
    gfx_default_staging_copy_from_texture,
    gfx_default_staging_copy_to_texture,
    gfx_default_staging_map,
    gfx_default_staging_unmap,
    gfx_default_staging_flush,
    gfx_default_framebuffer_delete,
    gfx_default_shader_delete,
    gfx_default_shader_get_binary,
    gfx_default_pipeline_delete,
    gfx_default_pipeline_write_cache_data,
    gfx_default_pipeline_is_ready,
    gfx_default_pipeline_is_building,
    gfx_default_vertex_format_delete,
    gfx_default_device_delete,
    gfx_default_vertex_manager_delete,
    gfx_default_vertex_manager_initialize,
    gfx_default_bounding_box_delete,
    gfx_default_bounding_box_initialize,
    gfx_default_bounding_box_read,
    gfx_default_bounding_box_write,
    gfx_default_perf_query_delete,
    gfx_default_perf_query_initialize,
    gfx_default_reset_query,
    gfx_default_get_query_result,
    gfx_default_flush_results,
    gfx_default_is_flushed,
};

const struct gfx_backend_ops* g_gfx_ops = &gfx_default_ops;
}
