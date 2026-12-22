// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Software/SWGfx.h"

#include <cstdlib>

#include <algorithm>

#include "DolphinLibretro/Common/Globals.h"

#include "VideoBackends/Software/EfbCopy.h"
#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWTexture.h"

#include "VideoBackends/Software/SWBoundingBox.h"
#include "VideoBackends/Software/SWPerfQuery.h"
#include "VideoBackends/Software/SWVertexLoader.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoCommon.h"

/* The calls this backend takes from VideoCommon, made the ones in use by InstallGfxOps */
static struct gfx_backend_ops s_gfx_ops;

namespace SW
{
SWGfx::SWGfx()
{
  g_video_backend_kind = VIDEO_BACKEND_SOFTWARE;
  InstallGfxOps();
}

SWGfx::~SWGfx()
{
  std::free(m_picture);
}

bool SWGfx::IsHeadless() const
{
  return false;
}

bool SWGfx::SupportsUtilityDrawing() const
{
  return false;
}

AbstractTexture* SWGfx::CreateTexture(const TextureConfig& config,
                                                      std::string_view /* name */)
{
  return new SWTexture(config);
}

AbstractStagingTexture* SWGfx::CreateStagingTexture(StagingTextureType type,
                                                                    const TextureConfig& config)
{
  return new SWStagingTexture(type, config);
}

AbstractFramebuffer*
SWGfx::CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment)
{
  return SWFramebuffer::Create(static_cast<SWTexture*>(color_attachment),
                               static_cast<SWTexture*>(depth_attachment));
}

bool SWGfx::BindBackbuffer(const ClearColor& clear_color)
{
  return true;
}

AbstractShader*
SWGfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* /* source */,
                              std::string_view /* name */)
{
  return new AbstractShader(stage);
}

AbstractShader* SWGfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn /* fn */,
                                              const void* /* arg */, std::string_view /* name */)
{
  return new AbstractShader(stage);
}

AbstractShader* SWGfx::CreateShaderFromBinary(ShaderStage stage,
                                                              const void* /* data */,
                                                              size_t /* length */,
                                                              std::string_view /* name */)
{
  return new AbstractShader(stage);
}

AbstractPipeline* SWGfx::CreatePipeline(const AbstractPipelineConfig& config,
                                                        const void* cache_data,
                                                        size_t cache_data_length)
{
  return new AbstractPipeline();
}

// Called on the GPU thread. The frontend takes the picture in memory, in
// its XRGB8888 order: one pass from the texture's RGBA8, into a buffer
// that grows only when the picture does.
void SWGfx::ShowImage(const AbstractTexture* source_texture,
                      const MathUtil::Rectangle<int>& source_rc)
{
  const SWTexture* texture = static_cast<const SWTexture*>(source_texture);
  const u32 tex_width = texture->GetWidth();
  const u32 tex_height = texture->GetHeight();
  const u32 left = static_cast<u32>(std::clamp(source_rc.left, 0, static_cast<int>(tex_width)));
  const u32 top = static_cast<u32>(std::clamp(source_rc.top, 0, static_cast<int>(tex_height)));
  const u32 right =
      static_cast<u32>(std::clamp(source_rc.right, static_cast<int>(left), static_cast<int>(tex_width)));
  const u32 bottom =
      static_cast<u32>(std::clamp(source_rc.bottom, static_cast<int>(top), static_cast<int>(tex_height)));
  const u32 width = right - left;
  const u32 height = bottom - top;
  if (!width || !height)
    return;

  if (m_picture_capacity < static_cast<size_t>(width) * height)
  {
    u32* const grown = static_cast<u32*>(
        std::realloc(m_picture, static_cast<size_t>(width) * height * sizeof(u32)));
    if (!grown)
      return;
    m_picture = grown;
    m_picture_capacity = static_cast<size_t>(width) * height;
  }

  const u8* src = texture->GetData(0, 0) + (static_cast<size_t>(top) * tex_width + left) * 4;
  u32* dst = m_picture;
  for (u32 y = 0; y < height; y++)
  {
    const u8* s = src + static_cast<size_t>(y) * tex_width * 4;
    for (u32 x = 0; x < width; x++, s += 4)
      *dst++ = (static_cast<u32>(s[0]) << 16) | (static_cast<u32>(s[1]) << 8) | s[2];
  }

  Libretro::Video::video_cb(m_picture, width, height, width * 4);
}

void SWGfx::ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool colorEnable,
                        bool alphaEnable, bool zEnable, u32 color, u32 z)
{
  EfbCopy::ClearEfb();
}

NativeVertexFormat*
SWGfx::CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl)
{
  return new NativeVertexFormat(vtx_decl);
}

void SWGfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  // BPFunctions calls SetScissorRect with the "best" scissor rect whenever the viewport or scissor
  // changes.  However, the software renderer is actually able to use multiple scissor rects (which
  // is necessary in a few rendering edge cases, such as with Major Minor's Majestic March).
  // Thus, we use this as a signal to update the list of scissor rects, but ignore the parameter.
  Rasterizer::ScissorChanged();
}

SurfaceInfo SWGfx::GetSurfaceInfo() const
{
  return {EFB_WIDTH, EFB_HEIGHT, 1.0f, AbstractTextureFormat::RGBA8};
}

}  // namespace SW

/* The backend interface's calls into this backend (VideoCommon/GfxBackend.h) */
extern "C" {
static void sw_draw_current_batch(struct gfx_vertex_manager* self, uint32_t base_index,
                                  uint32_t num_indices, uint32_t base_vertex)
{
  static_cast<SWVertexLoader*>(reinterpret_cast<VertexManagerBase*>(self))
      ->DrawCurrentBatch(base_index, num_indices, base_vertex);
}

static struct gfx_data_reader sw_prepare_for_additional_data(struct gfx_vertex_manager* self,
                                                             uint32_t primitive, uint32_t count,
                                                             uint32_t stride, bool cullall)
{
  return GfxDataReader(
      static_cast<SWVertexLoader*>(reinterpret_cast<VertexManagerBase*>(self))
          ->PrepareForAdditionalData(static_cast<OpcodeDecoder::Primitive>(primitive), count,
                                     stride, cullall));
}

static void sw_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetScissorRect(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect));
}

static void sw_clear_region(struct gfx_device* self, const struct gfx_rect* rect, bool color_enable,
                            bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
  static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ClearRegion(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), color_enable,
                    alpha_enable, z_enable, color, z);
}

static void sw_scale_texture(struct gfx_device* self, struct gfx_framebuffer* dst_framebuffer,
                             const struct gfx_rect* dst_rect, const struct gfx_texture* src_texture,
                             const struct gfx_rect* src_rect)
{
  static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ScaleTexture(reinterpret_cast<AbstractFramebuffer*>(dst_framebuffer),
                     *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect),
                     reinterpret_cast<const AbstractTexture*>(src_texture),
                     *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect));
}

static bool sw_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  return static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->BindBackbuffer(*reinterpret_cast<const ClearColor*>(clear_color));
}

static void sw_show_image(struct gfx_device* self, const struct gfx_texture* source_texture,
                          const struct gfx_rect* source_rect)
{
  static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ShowImage(reinterpret_cast<const AbstractTexture*>(source_texture),
                  *reinterpret_cast<const MathUtil::Rectangle<int>*>(source_rect));
}

static struct gfx_surface_info sw_get_surface_info(const struct gfx_device* self)
{
  return GfxSurfaceInfo(
      static_cast<const SW::SWGfx*>(reinterpret_cast<const AbstractGfx*>(self))->GetSurfaceInfo());
}

static bool sw_is_headless(const struct gfx_device* self)
{
  return static_cast<const SW::SWGfx*>(reinterpret_cast<const AbstractGfx*>(self))->IsHeadless();
}

static bool sw_supports_utility_drawing(const struct gfx_device* self)
{
  return static_cast<const SW::SWGfx*>(reinterpret_cast<const AbstractGfx*>(self))
      ->SupportsUtilityDrawing();
}

static struct gfx_texture* sw_create_texture(struct gfx_device* self,
                                             const struct gfx_texture_config* config,
                                             const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_texture*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateTexture(*reinterpret_cast<const TextureConfig*>(config),
                          std::string_view(name, name_len)));
}

static struct gfx_staging_texture*
sw_create_staging_texture(struct gfx_device* self, uint32_t type,
                          const struct gfx_texture_config* config)
{
  return reinterpret_cast<struct gfx_staging_texture*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateStagingTexture(static_cast<StagingTextureType>(type),
                                 *reinterpret_cast<const TextureConfig*>(config)));
}

static struct gfx_framebuffer* sw_create_framebuffer(struct gfx_device* self,
                                                     struct gfx_texture* color_attachment,
                                                     struct gfx_texture* depth_attachment)
{
  return reinterpret_cast<struct gfx_framebuffer*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateFramebuffer(reinterpret_cast<AbstractTexture*>(color_attachment),
                              reinterpret_cast<AbstractTexture*>(depth_attachment)));
}

static struct gfx_shader* sw_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                       struct shader_code* source, const char* name,
                                                       size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromSource(static_cast<ShaderStage>(stage),
                                   reinterpret_cast<ShaderCode*>(source),
                                   std::string_view(name, name_len)));
}

static struct gfx_shader* sw_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                      shader_build_fn fn, const void* arg,
                                                      const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBuild(static_cast<ShaderStage>(stage), fn, arg,
                                  std::string_view(name, name_len)));
}

static struct gfx_shader* sw_create_shader_from_binary(struct gfx_device* self, uint32_t stage,
                                                       const void* data, size_t length,
                                                       const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBinary(static_cast<ShaderStage>(stage), data, length,
                                   std::string_view(name, name_len)));
}

static struct gfx_vertex_format* sw_create_vertex_format(struct gfx_device* self,
                                                         const struct gfx_vertex_decl* decl)
{
  return reinterpret_cast<struct gfx_vertex_format*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateNativeVertexFormat(*reinterpret_cast<const PortableVertexDeclaration*>(decl)));
}

static struct gfx_pipeline* sw_create_pipeline(struct gfx_device* self,
                                               const struct gfx_pipeline_config* config,
                                               const void* cache_data, size_t cache_data_length)
{
  return reinterpret_cast<struct gfx_pipeline*>(
      static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreatePipeline(*reinterpret_cast<const AbstractPipelineConfig*>(config), cache_data,
                           cache_data_length));
}

static void sw_texture_delete(struct gfx_texture* texture)
{
  delete static_cast<SW::SWTexture*>(reinterpret_cast<AbstractTexture*>(texture));
}

static void sw_texture_copy_rectangle(struct gfx_texture* texture, const struct gfx_texture* src,
                                      const struct gfx_rect* src_rect, uint32_t src_layer,
                                      uint32_t src_level, const struct gfx_rect* dst_rect,
                                      uint32_t dst_layer, uint32_t dst_level)
{
  static_cast<SW::SWTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->CopyRectangleFromTexture(
          reinterpret_cast<const AbstractTexture*>(src),
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer, src_level,
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer, dst_level);
}

static void sw_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                               const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  static_cast<SW::SWTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->ResolveFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), layer, level);
}

static void sw_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                            uint32_t height, uint32_t row_length, const uint8_t* buffer,
                            size_t buffer_size, uint32_t layer)
{
  static_cast<SW::SWTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->Load(level, width, height, row_length, buffer, buffer_size, layer);
}

static void sw_staging_delete(struct gfx_staging_texture* staging)
{
  delete static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging));
}

static void sw_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                         const struct gfx_texture* src,
                                         const struct gfx_rect* src_rect, uint32_t src_layer,
                                         uint32_t src_level, const struct gfx_rect* dst_rect)
{
  static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                        *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer,
                        src_level, *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect));
}

static void sw_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                       const struct gfx_rect* src_rect, struct gfx_texture* dst,
                                       const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                       uint32_t dst_level)
{
  static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyToTexture(*reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect),
                      reinterpret_cast<AbstractTexture*>(dst),
                      *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer,
                      dst_level);
}

static bool sw_staging_map(struct gfx_staging_texture* staging)
{
  return static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Map();
}

static void sw_staging_unmap(struct gfx_staging_texture* staging)
{
  static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Unmap();
}

static void sw_staging_flush(struct gfx_staging_texture* staging)
{
  static_cast<SW::SWStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Flush();
}

static void sw_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete static_cast<SW::SWFramebuffer*>(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void sw_device_delete(struct gfx_device* self)
{
  delete static_cast<SW::SWGfx*>(reinterpret_cast<AbstractGfx*>(self));
}

static void sw_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete static_cast<SWVertexLoader*>(reinterpret_cast<VertexManagerBase*>(self));
}

static void sw_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete static_cast<SW::SWBoundingBox*>(reinterpret_cast<BoundingBox*>(self));
}

static void sw_bounding_box_read(struct gfx_bounding_box* self, uint32_t index, uint32_t length,
                                 int32_t* values)
{
  static_cast<SW::SWBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Read(index, length, values);
}

static void sw_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                  const int32_t* values, uint32_t length)
{
  static_cast<SW::SWBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Write(index, values, length);
}

static void sw_perf_query_delete(struct gfx_perf_query* self)
{
  delete static_cast<SW::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self));
}

static void sw_reset_query(struct gfx_perf_query* self)
{
  static_cast<SW::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->ResetQuery();
}

static uint32_t sw_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  return static_cast<SW::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->GetQueryResult(static_cast<PerfQueryType>(type));
}
}

/* Makes this backend the one VideoCommon calls */
void SW::InstallGfxOps()
{
  struct gfx_backend_ops ops = gfx_default_ops;
  ops.draw_current_batch = sw_draw_current_batch;
  ops.prepare_for_additional_data = sw_prepare_for_additional_data;
  ops.set_scissor_rect = sw_set_scissor_rect;
  ops.clear_region = sw_clear_region;
  ops.scale_texture = sw_scale_texture;
  ops.bind_backbuffer = sw_bind_backbuffer;
  ops.show_image = sw_show_image;
  ops.get_surface_info = sw_get_surface_info;
  ops.is_headless = sw_is_headless;
  ops.supports_utility_drawing = sw_supports_utility_drawing;
  ops.create_texture = sw_create_texture;
  ops.create_staging_texture = sw_create_staging_texture;
  ops.create_framebuffer = sw_create_framebuffer;
  ops.create_shader_from_source = sw_create_shader_from_source;
  ops.create_shader_from_build = sw_create_shader_from_build;
  ops.create_shader_from_binary = sw_create_shader_from_binary;
  ops.create_vertex_format = sw_create_vertex_format;
  ops.create_pipeline = sw_create_pipeline;
  ops.texture_delete = sw_texture_delete;
  ops.texture_copy_rectangle = sw_texture_copy_rectangle;
  ops.texture_resolve = sw_texture_resolve;
  ops.texture_load = sw_texture_load;
  ops.staging_delete = sw_staging_delete;
  ops.staging_copy_from_texture = sw_staging_copy_from_texture;
  ops.staging_copy_to_texture = sw_staging_copy_to_texture;
  ops.staging_map = sw_staging_map;
  ops.staging_unmap = sw_staging_unmap;
  ops.staging_flush = sw_staging_flush;
  ops.framebuffer_delete = sw_framebuffer_delete;
  ops.device_delete = sw_device_delete;
  ops.vertex_manager_delete = sw_vertex_manager_delete;
  ops.bounding_box_delete = sw_bounding_box_delete;
  ops.bounding_box_read = sw_bounding_box_read;
  ops.bounding_box_write = sw_bounding_box_write;
  ops.perf_query_delete = sw_perf_query_delete;
  ops.reset_query = sw_reset_query;
  ops.get_query_result = sw_get_query_result;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
