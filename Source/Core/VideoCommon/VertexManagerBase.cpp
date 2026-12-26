// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexManagerBase.h"

#include <retro_miscellaneous.h>

#include <cmath>
#include <cstring>
#include <memory>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"

#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/DataReader.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModActionData.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModManager.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexComponents.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

VertexManagerBase* g_vertex_manager = nullptr;

using OpcodeDecoder::Primitive;

// GX primitive -> RenderState primitive, no primitive restart
constexpr PrimitiveType primitive_from_gx[8] = {
    PRIMITIVE_TYPE_TRIANGLES,  // GX_DRAW_QUADS
    PRIMITIVE_TYPE_TRIANGLES,  // GX_DRAW_QUADS_2
    PRIMITIVE_TYPE_TRIANGLES,  // GX_DRAW_TRIANGLES
    PRIMITIVE_TYPE_TRIANGLES,  // GX_DRAW_TRIANGLE_STRIP
    PRIMITIVE_TYPE_TRIANGLES,  // GX_DRAW_TRIANGLE_FAN
    PRIMITIVE_TYPE_LINES,      // GX_DRAW_LINES
    PRIMITIVE_TYPE_LINES,      // GX_DRAW_LINE_STRIP
    PRIMITIVE_TYPE_POINTS,     // GX_DRAW_POINTS
};

// GX primitive -> RenderState primitive, using primitive restart
constexpr PrimitiveType primitive_from_gx_pr[8] = {
    PRIMITIVE_TYPE_TRIANGLE_STRIP,  // GX_DRAW_QUADS
    PRIMITIVE_TYPE_TRIANGLE_STRIP,  // GX_DRAW_QUADS_2
    PRIMITIVE_TYPE_TRIANGLE_STRIP,  // GX_DRAW_TRIANGLES
    PRIMITIVE_TYPE_TRIANGLE_STRIP,  // GX_DRAW_TRIANGLE_STRIP
    PRIMITIVE_TYPE_TRIANGLE_STRIP,  // GX_DRAW_TRIANGLE_FAN
    PRIMITIVE_TYPE_LINES,           // GX_DRAW_LINES
    PRIMITIVE_TYPE_LINES,           // GX_DRAW_LINE_STRIP
    PRIMITIVE_TYPE_POINTS,          // GX_DRAW_POINTS
};

// Due to the BT.601 standard which the GameCube is based on being a compromise
// between PAL and NTSC, neither standard gets square pixels. They are each off
// by ~9% in opposite directions.
// Just in case any game decides to take this into account, we do both these
// tests with a large amount of slop.

static float CalculateProjectionViewportRatio(const float* projection, const XFViewport& viewport)
{
  const float projection_ar = projection[2] / projection[0];
  const float viewport_ar = viewport.wd / viewport.ht;

  return std::abs(projection_ar / viewport_ar);
}

VertexManagerBase::VertexManagerBase()
    : m_cpu_vertex_buffer(static_cast<u8*>(common_allocate_memory_pages(MAXVBUFFERSIZE))),
      m_cpu_index_buffer(
          static_cast<u16*>(common_allocate_memory_pages(MAXIBUFFERSIZE * sizeof(u16))))
{
  // keys, compared by their bytes: padding and all
  memset(&m_current_pipeline_config, 0, sizeof(m_current_pipeline_config));
  memset(&m_current_uber_pipeline_config, 0, sizeof(m_current_uber_pipeline_config));
}

VertexManagerBase::~VertexManagerBase()
{
  event_hook_remove(&m_after_present_event);
  event_hook_remove(&m_frame_end_event);
  if (m_cpu_vertex_buffer)
    common_free_memory_pages(m_cpu_vertex_buffer, MAXVBUFFERSIZE);
  if (m_cpu_index_buffer)
    common_free_memory_pages(m_cpu_index_buffer, MAXIBUFFERSIZE * sizeof(u16));
}

bool VertexManagerBase::BaseInitialize()
{
  video_events_t& video_events = *video_events_get();

  event_hook_register(
      &m_frame_end_event, &video_events.after_frame_event,
      [](void* user, void*) { static_cast<VertexManagerBase*>(user)->OnEndFrame(); }, this);
  event_hook_register(
      &m_after_present_event, &video_events.after_present_event,
      [](void* user, void* info) {
        static_cast<VertexManagerBase*>(user)->m_ticks_elapsed =
            static_cast<const struct present_info*>(info)->emulated_timestamp;
      },
      this);
  index_generator_init(&m_index_generator, g_backend_info.bSupportsPrimitiveRestart,
                       video_config_vs_line_point_expand(&g_Config));
  m_cpu_cull.Init();
  return true;
}

u32 VertexManagerBase::GetRemainingSize() const
{
  return static_cast<u32>(m_end_buffer_pointer - m_cur_buffer_pointer);
}

void VertexManagerBase::AddIndices(OpcodeDecoder::Primitive primitive, u32 num_vertices)
{
  index_generator_add(&m_index_generator, static_cast<unsigned>(primitive), num_vertices);
}

bool VertexManagerBase::AreAllVerticesCulled(const struct gfx_vertex_decl& decl,
                                             OpcodeDecoder::Primitive primitive, const u8* src,
                                             u32 count)
{
  return m_cpu_cull.AreAllVerticesCulled(decl, primitive, src, count);
}

DataReader VertexManagerBase::BasePrepareForAdditionalData(OpcodeDecoder::Primitive primitive,
                                                           u32 count, u32 stride, bool cullall)
{
  // Flush all EFB pokes. Since the buffer is shared, we can't draw pokes+primitives concurrently.
  fbm_flush_pokes();

  // The SSE vertex loader can write up to 4 bytes past the end
  u32 const needed_vertex_bytes = count * stride + 4;

  // We can't merge different kinds of primitives, so we have to flush here
  PrimitiveType new_primitive_type = g_backend_info.bSupportsPrimitiveRestart ?
                                         primitive_from_gx_pr[u8(primitive)] :
                                         primitive_from_gx[u8(primitive)];
  if (m_current_primitive_type != new_primitive_type) [[unlikely]]
  {
    Flush();

    // Have to update the rasterization state for point/line cull modes.
    m_current_primitive_type = new_primitive_type;
    SetRasterizationStateChanged();
  }

  u32 remaining_indices = GetRemainingIndices(primitive);
  u32 remaining_index_generator_indices = index_generator_remaining(&m_index_generator, static_cast<unsigned>(primitive));

  // Check for size in buffer, if the buffer gets full, call Flush()
  if (!m_is_flushed && (count > remaining_index_generator_indices || count > remaining_indices ||
                        needed_vertex_bytes > GetRemainingSize())) [[unlikely]]
  {
    Flush();
  }

  m_cull_all = cullall;

  // need to alloc new buffer
  if (m_is_flushed) [[unlikely]]
  {
    if (cullall)
    {
      // This buffer isn't getting sent to the GPU. Just allocate it on the cpu.
      m_cur_buffer_pointer = m_base_buffer_pointer = m_cpu_vertex_buffer;
      m_end_buffer_pointer = m_base_buffer_pointer + MAXVBUFFERSIZE;
      index_generator_start(&m_index_generator, m_cpu_index_buffer);
    }
    else
    {
      ResetBuffer(stride);
    }

    remaining_index_generator_indices = index_generator_remaining(&m_index_generator, static_cast<unsigned>(primitive));
    remaining_indices = GetRemainingIndices(primitive);
    m_is_flushed = false;
  }

  // Now that we've reset the buffer, there should be enough space. It's possible that we still
  // won't have enough space in a few rare cases, such as vertex shader line/point expansion with a
  // ton of lines in one draw command, in which case we will either need to add support for
  // splitting a single draw command into multiple draws or using bigger indices.
  ASSERT_MSG(VIDEO, count <= remaining_index_generator_indices,
             "VertexManager: Too few remaining index values (%u > %u). "
             "32-bit indices or primitive breaking needed.",
             count, remaining_index_generator_indices);
  ASSERT_MSG(VIDEO, count <= remaining_indices,
             "VertexManager: Buffer not large enough for all indices! (%u > %u) "
             "Increase MAXIBUFFERSIZE or we need primitive breaking after all.",
             count, remaining_indices);
  ASSERT_MSG(VIDEO, needed_vertex_bytes <= GetRemainingSize(),
             "VertexManager: Buffer not large enough for all vertices! (%u > %u) "
             "Increase MAXVBUFFERSIZE or we need primitive breaking after all.",
             needed_vertex_bytes, GetRemainingSize());

  return DataReader(m_cur_buffer_pointer, m_end_buffer_pointer);
}

DataReader VertexManagerBase::DisableCullAll(u32 stride)
{
  if (m_cull_all)
  {
    m_cull_all = false;
    ResetBuffer(stride);
  }
  return DataReader(m_cur_buffer_pointer, m_end_buffer_pointer);
}

void VertexManagerBase::FlushData(u32 count, u32 stride)
{
  m_cur_buffer_pointer += count * stride;
}

u32 VertexManagerBase::GetRemainingIndices(OpcodeDecoder::Primitive primitive) const
{
  const u32 index_len = MAXIBUFFERSIZE - index_generator_index_len(&m_index_generator);

  if (primitive >= Primitive::GX_DRAW_LINES)
  {
    if (video_config_vs_line_point_expand(&g_Config))
    {
      if (g_backend_info.bSupportsPrimitiveRestart)
      {
        switch (primitive)
        {
        case Primitive::GX_DRAW_LINES:
          return index_len / 5 * 2;
        case Primitive::GX_DRAW_LINE_STRIP:
          return index_len / 5 + 1;
        case Primitive::GX_DRAW_POINTS:
          return index_len / 5;
        default:
          return 0;
        }
      }
      else
      {
        switch (primitive)
        {
        case Primitive::GX_DRAW_LINES:
          return index_len / 6 * 2;
        case Primitive::GX_DRAW_LINE_STRIP:
          return index_len / 6 + 1;
        case Primitive::GX_DRAW_POINTS:
          return index_len / 6;
        default:
          return 0;
        }
      }
    }
    else
    {
      switch (primitive)
      {
      case Primitive::GX_DRAW_LINES:
        return index_len;
      case Primitive::GX_DRAW_LINE_STRIP:
        return index_len / 2 + 1;
      case Primitive::GX_DRAW_POINTS:
        return index_len;
      default:
        return 0;
      }
    }
  }
  else if (g_backend_info.bSupportsPrimitiveRestart)
  {
    switch (primitive)
    {
    case Primitive::GX_DRAW_QUADS:
    case Primitive::GX_DRAW_QUADS_2:
      return index_len / 5 * 4;
    case Primitive::GX_DRAW_TRIANGLES:
      return index_len / 4 * 3;
    case Primitive::GX_DRAW_TRIANGLE_STRIP:
      return index_len / 1 - 1;
    case Primitive::GX_DRAW_TRIANGLE_FAN:
      return index_len / 6 * 4 + 1;
    default:
      return 0;
    }
  }
  else
  {
    switch (primitive)
    {
    case Primitive::GX_DRAW_QUADS:
    case Primitive::GX_DRAW_QUADS_2:
      return index_len / 6 * 4;
    case Primitive::GX_DRAW_TRIANGLES:
      return index_len;
    case Primitive::GX_DRAW_TRIANGLE_STRIP:
      return index_len / 3 + 2;
    case Primitive::GX_DRAW_TRIANGLE_FAN:
      return index_len / 3 + 2;
    default:
      return 0;
    }
  }
}

auto VertexManagerBase::ResetFlushAspectRatioCount() -> FlushStatistics
{
  const auto result = m_flush_statistics;
  m_flush_statistics = {};
  return result;
}

void VertexManagerBase::BaseResetBuffer(u32 vertex_stride)
{
  m_base_buffer_pointer = m_cpu_vertex_buffer;
  m_cur_buffer_pointer = m_cpu_vertex_buffer;
  m_end_buffer_pointer = m_base_buffer_pointer + MAXVBUFFERSIZE;
  index_generator_start(&m_index_generator, m_cpu_index_buffer);
}

void VertexManagerBase::BaseDrawCurrentBatch(u32 base_index, u32 num_indices, u32 base_vertex)
{
  // If bounding box is enabled, we need to flush any changes first, then invalidate what we have.
  if (g_bounding_box->active && g_ActiveConfig.bBBoxEnable && g_backend_info.bSupportsBBox)
  {
    bounding_box_flush();
  }

  gfx_draw_indexed(base_index, num_indices, base_vertex);
}

void VertexManagerBase::InvalidateConstants()
{
  auto& system = Core::System::GetInstance();
  auto& vertex_shader_manager = system.GetVertexShaderManager();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();
  auto& pixel_shader_manager = system.GetPixelShaderManager();
  vertex_shader_manager.dirty = true;
  geometry_shader_manager.dirty = true;
  pixel_shader_manager.dirty = true;
}

void VertexManagerBase::UploadUtilityVertices(const void* vertices, u32 vertex_stride,
                                              u32 num_vertices, const u16* indices, u32 num_indices,
                                              u32* out_base_vertex, u32* out_base_index)
{
  // The GX vertex list should be flushed before any utility draws occur.
  ASSERT(m_is_flushed);

  // Copy into the buffers usually used for GX drawing.
  ResetBuffer(MAX(vertex_stride, 1u));
  if (vertices)
  {
    const u32 copy_size = vertex_stride * num_vertices;
    ASSERT((m_cur_buffer_pointer + copy_size) <= m_end_buffer_pointer);
    std::memcpy(m_cur_buffer_pointer, vertices, copy_size);
    m_cur_buffer_pointer += copy_size;
  }
  if (indices)
    index_generator_add_external(&m_index_generator, indices, num_indices, num_vertices);

  CommitBuffer(num_vertices, vertex_stride, num_indices, out_base_vertex, out_base_index);
}

u32 VertexManagerBase::GetTexelBufferElementSize(TexelBufferFormat buffer_format)
{
  // R8 - 1, R16 - 2, RGBA8 - 4, R32G32 - 8
  return 1u << static_cast<u32>(buffer_format);
}

u32 VertexManagerBase::UsedTextures() const
{
  u32 usedtextures = 0;
  for (u32 i = 0; i < bpmem.genMode.numtevstages + 1u; ++i)
    if (tev_order_enable(bpmem.tevorders[i / 2], i & 1))
      usedtextures |= COMMON_BIT(tev_order_texmap(bpmem.tevorders[i / 2], i & 1));

  if (bpmem.genMode.numindstages > 0)
    for (unsigned int i = 0; i < bpmem.genMode.numtevstages + 1u; ++i)
      if (tev_indirect_is_active(bpmem.tevind[i]) &&
          bpmem.tevind[i].bt < bpmem.genMode.numindstages)
        usedtextures |= COMMON_BIT(iref_texmap(bpmem.tevindref, bpmem.tevind[i].bt));

  return usedtextures;
}

void VertexManagerBase::Flush()
{
  if (m_is_flushed)
    return;

  m_is_flushed = true;

  if (xfmem.numTexGen.numTexGens != bpmem.genMode.numtexgens ||
      xfmem.numChan.numColorChans != bpmem.genMode.numcolchans)
  {
    ERROR_LOG(VIDEO,
              "Mismatched configuration between XF and BP stages - %u/%u texgens, %u/%u colors. "
              "Skipping draw. Please report on the issue tracker.",
              xfmem.numTexGen.numTexGens, bpmem.genMode.numtexgens, xfmem.numChan.numColorChans,
              bpmem.genMode.numcolchans);

    return;
  }

#if defined(_DEBUG) || defined(DEBUGFAST)
  DEBUG_LOG(VIDEO, "frame%d:\n texgen=%u, numchan=%u, dualtex=%u, ztex=%u, cole=%u, alpe=%u, ze=%u",
            g_ActiveConfig.iSaveTargetId, static_cast<unsigned>(xfmem.numTexGen.numTexGens),
            static_cast<unsigned>(xfmem.numChan.numColorChans),
            static_cast<unsigned>(xfmem.dualTexTrans.enabled),
            static_cast<unsigned>(bpmem.ztex2.op),
            static_cast<unsigned>(bpmem.blendmode.color_update),
            static_cast<unsigned>(bpmem.blendmode.alpha_update),
            static_cast<unsigned>(bpmem.zmode.update_enable));

  for (u32 i = 0; i < xfmem.numChan.numColorChans; ++i)
  {
    LitChannel* ch = &xfmem.color[i];
    DEBUG_LOG(VIDEO, "colchan%u: matsrc=%u, light=%#x, ambsrc=%u, diffunc=%u, attfunc=%u", i,
              static_cast<unsigned>(ch->matsource), ch->GetFullLightMask(),
              static_cast<unsigned>(ch->ambsource), static_cast<unsigned>(ch->diffusefunc),
              static_cast<unsigned>(ch->attnfunc));
    ch = &xfmem.alpha[i];
    DEBUG_LOG(VIDEO, "alpchan%u: matsrc=%u, light=%#x, ambsrc=%u, diffunc=%u, attfunc=%u", i,
              static_cast<unsigned>(ch->matsource), ch->GetFullLightMask(),
              static_cast<unsigned>(ch->ambsource), static_cast<unsigned>(ch->diffusefunc),
              static_cast<unsigned>(ch->attnfunc));
  }

  for (u32 i = 0; i < xfmem.numTexGen.numTexGens; ++i)
  {
    TexMtxInfo tinfo = xfmem.texMtxInfo[i];
    if (tinfo.texgentype != TEX_GEN_TYPE_EMBOSS_MAP)
      tinfo.hex &= 0x7ff;
    if (tinfo.texgentype != TEX_GEN_TYPE_REGULAR)
      tinfo.projection = TEX_SIZE_ST;

    DEBUG_LOG(VIDEO,
              "txgen%u: proj=%u, input=%u, gentype=%u, srcrow=%u, embsrc=%u, emblght=%u, "
              "postmtx=%u, postnorm=%u",
              i, static_cast<unsigned>(tinfo.projection), static_cast<unsigned>(tinfo.inputform),
              static_cast<unsigned>(tinfo.texgentype), static_cast<unsigned>(tinfo.sourcerow),
              static_cast<unsigned>(tinfo.embosssourceshift),
              static_cast<unsigned>(tinfo.embosslightshift),
              static_cast<unsigned>(xfmem.postMtxInfo[i].index),
              static_cast<unsigned>(xfmem.postMtxInfo[i].normalize));
  }

  DEBUG_LOG(VIDEO, "pixel: tev=%u, ind=%u, texgen=%u, dstalpha=%u, alphatest=%#x",
            static_cast<unsigned>(bpmem.genMode.numtevstages) + 1,
            static_cast<unsigned>(bpmem.genMode.numindstages),
            static_cast<unsigned>(bpmem.genMode.numtexgens),
            static_cast<unsigned>(bpmem.dstalpha.enable), (bpmem.alpha_test.hex >> 16) & 0xff);
#endif

  // Track some stats used elsewhere by the anamorphic widescreen heuristic.
  auto& system = Core::System::GetInstance();
  if (!system.IsWii())
  {
    const bool is_perspective = xfmem.projection.type == PROJECTION_TYPE_PERSPECTIVE;

    auto& counts =
        is_perspective ? m_flush_statistics.perspective : m_flush_statistics.orthographic;

    const auto& projection = xfmem.projection.rawProjection;
    const auto& viewport = xfmem.viewport;

    // A projection whose aspect ratio is the viewport's times about 16:9 / 4:3 is anamorphic,
    // about 1 normal (a GameINI can override both). Cheats that change the aspect ratio to
    // natively unsupported ones won't be recognized here.
    const float ratio = CalculateProjectionViewportRatio(projection, viewport);
    const float slop = g_ActiveConfig.widescreen_heuristic_aspect_ratio_slop;
    const u32 num_indices = index_generator_index_len(&m_index_generator);
    if (std::abs(ratio - g_ActiveConfig.widescreen_heuristic_widescreen_ratio) < slop)
      counts.anamorphic_vertex_count += num_indices;
    else if (std::abs(ratio - g_ActiveConfig.widescreen_heuristic_standard_ratio) < slop)
      counts.normal_vertex_count += num_indices;
  }

  auto& pixel_shader_manager = system.GetPixelShaderManager();
  auto& geometry_shader_manager = system.GetGeometryShaderManager();
  auto& vertex_shader_manager = system.GetVertexShaderManager();
  xf_state_t* const xf_state = &system.GetXFState();

  if (g_ActiveConfig.bGraphicMods)
  {
    const double seconds_elapsed =
        static_cast<double>(m_ticks_elapsed) / st_ticks_per_second(&system.GetSystemTimers());
    pixel_shader_manager.constants.time_ms = seconds_elapsed * 1000;
  }

  CalculateNormals(vlm_get_current_vertex_format());
  // Calculate ZSlope for zfreeze
  const auto used_textures = UsedTextures();
  bool vr_textured = false;
  bool vr_samples_copy = false;
  // the names the bound cache entries hold, lent: they stay bound until BindTextures
  const char* texture_names[8];
  u32 num_texture_names = 0;
  SamplerState samplers[8] = {};
  if (!m_cull_all)
  {
    if (!g_ActiveConfig.bGraphicMods)
    {
      for (u32 left = used_textures; left != 0; left &= left - 1)
      {
        const u32 i = compat_ctz(left);
        const struct tcache_entry* const cache_entry = texture_cache_load(i);
        if (!cache_entry)
          continue;
        vr_textured = true;
        vr_samples_copy |= tcache_entry_is_copy(cache_entry);
        samplers[i] = texture_cache_sampler_state(i, cache_entry);
      }
    }
    else
    {
      for (u32 left = used_textures; left != 0; left &= left - 1)
      {
        const u32 i = compat_ctz(left);
        const struct tcache_entry* const cache_entry = texture_cache_load(i);
        if (cache_entry)
        {
          vr_textured = true;
          vr_samples_copy |= tcache_entry_is_copy(cache_entry);
          bool named = false;
          for (u32 n = 0; n < num_texture_names; n++)
            named = named || !strcmp(texture_names[n], cache_entry->name);
          if (!named)
            texture_names[num_texture_names++] = cache_entry->name;

          samplers[i] = texture_cache_sampler_state(i, cache_entry);
        }
      }
    }
  }
  g_libretro_vr_camera.draw_textured = vr_textured;
  g_libretro_vr_camera.draw_samples_copy = vr_samples_copy;
  vsm_set_constants(&vertex_shader_manager, texture_names, num_texture_names, xf_state);
  if (!bpmem.genMode.zfreeze)
  {
    // Must be done after vsm_set_constants()
    CalculateZSlope(vlm_get_current_vertex_format());
  }
  else if (m_zslope.dirty && !m_cull_all)  // or apply any dirty ZSlopes
  {
    psm_set_zslope(&pixel_shader_manager, m_zslope.dfdx, m_zslope.dfdy, m_zslope.f0);
    m_zslope.dirty = false;
  }

  if (!m_cull_all)
  {
    bool skip = false;
    for (u32 i = 0; i < num_texture_names; i++)
    {
      GraphicsModActionData::DrawStarted draw_started{&skip};
      const GraphicsModActionList actions =
          g_graphics_mod_manager->GetDrawStartedActions(texture_names[i]);
      for (u32 a = 0; a < actions.count; a++)
        actions.actions[a]->OnDrawStarted(&draw_started);
    }

    // Now the vertices can be flushed to the GPU. Everything following the CommitBuffer() call
    // must be careful to not upload any utility vertices, as the binding will be lost otherwise.
    const u32 num_indices = index_generator_index_len(&m_index_generator);
    if (num_indices == 0)
      return;

    // Texture loading can cause palettes to be applied (-> uniforms -> draws).
    // Palette application does not use vertices, only a full-screen quad, so this is okay.
    // Same with GPU texture decoding, which uses compute shaders.
    texture_cache_bind(used_textures, samplers);

    if (!skip)
    {
      UpdatePipelineConfig();
      UpdatePipelineObject();
      if (m_current_pipeline_object)
      {
        RenderDrawCall(pixel_shader_manager, geometry_shader_manager, m_current_primitive_type,
                       m_current_pipeline_object);
      }
    }

    // Even if we skip the draw, emulated state should still be impacted
    OnDraw();

    // The EFB cache is now potentially stale.
    fbm_flag_peeks_out_of_date();
  }

  if (xfmem.numTexGen.numTexGens != bpmem.genMode.numtexgens)
  {
    ERROR_LOG(VIDEO,
              "xf.numtexgens (%u) does not match bp.numtexgens (%u). Error in command stream.",
              xfmem.numTexGen.numTexGens, bpmem.genMode.numtexgens);
  }
}

void VertexManagerBase::DoState(pointer_wrap_t* p)
{
  if (pointer_wrap_is_read(p))
  {
    // Flush old vertex data before loading state.
    Flush();
  }

  POINTER_WRAP_DO(p, m_zslope);
  pointer_wrap_do(p, vlm_normal_cache, sizeof(vlm_normal_cache));
  pointer_wrap_do(p, vlm_tangent_cache,
                  sizeof(vlm_tangent_cache));
  pointer_wrap_do(p, vlm_binormal_cache,
                  sizeof(vlm_binormal_cache));
}

void VertexManagerBase::CalculateZSlope(struct gfx_vertex_format* format)
{
  float out[12];
  float viewOffset[2] = {xfmem.viewport.xOrig - bpmem.scissorOffset.x * 2,
                         xfmem.viewport.yOrig - bpmem.scissorOffset.y * 2};

  if (m_current_primitive_type != PRIMITIVE_TYPE_TRIANGLES &&
      m_current_primitive_type != PRIMITIVE_TYPE_TRIANGLE_STRIP)
  {
    return;
  }

  // Global matrix ID.
  u32 mtxIdx = g_main_cp_state.matrix_index_a.PosNormalMtxIdx;
  const struct gfx_vertex_decl vert_decl = format->decl;

  // Make sure the buffer contains at least 3 vertices.
  if ((m_cur_buffer_pointer - m_base_buffer_pointer) < (vert_decl.stride * 3))
    return;

  // Lookup vertices of the last rendered triangle and software-transform them
  // This allows us to determine the depth slope, which will be used if z-freeze
  // is enabled in the following flush.
  auto& system = Core::System::GetInstance();
  auto& vertex_shader_manager = system.GetVertexShaderManager();
  for (unsigned int i = 0; i < 3; ++i)
  {
    // If this vertex format has per-vertex position matrix IDs, look it up.
    if (vert_decl.posmtx.enable)
      mtxIdx = vlm_position_matrix_index_cache[2 - i];

    if (vert_decl.position.components == 2)
      vlm_position_cache[2 - i][2] = 0;

    vsm_transform_to_clip_space(&vertex_shader_manager,
                                &vlm_position_cache[2 - i][0], &out[i * 4],
                                mtxIdx);

    // Transform to Screenspace
    float inv_w = 1.0f / out[3 + i * 4];

    out[0 + i * 4] = out[0 + i * 4] * inv_w * xfmem.viewport.wd + viewOffset[0];
    out[1 + i * 4] = out[1 + i * 4] * inv_w * xfmem.viewport.ht + viewOffset[1];
    out[2 + i * 4] = out[2 + i * 4] * inv_w * xfmem.viewport.zRange + xfmem.viewport.farZ;
  }

  float dx31 = out[8] - out[0];
  float dx12 = out[0] - out[4];
  float dy12 = out[1] - out[5];
  float dy31 = out[9] - out[1];

  float DF31 = out[10] - out[2];
  float DF21 = out[6] - out[2];
  float a = DF31 * -dy12 - DF21 * dy31;
  float b = dx31 * DF21 + dx12 * DF31;
  float c = -dx12 * dy31 - dx31 * -dy12;

  // Sometimes we process de-generate triangles. Stop any divide by zeros
  if (c == 0)
    return;

  m_zslope.dfdx = -a / c;
  m_zslope.dfdy = -b / c;
  m_zslope.f0 = out[2] - (out[0] * m_zslope.dfdx + out[1] * m_zslope.dfdy);
  m_zslope.dirty = true;
}

void VertexManagerBase::CalculateNormals(struct gfx_vertex_format* format)
{
  const struct gfx_vertex_decl vert_decl = format->decl;

  // Only update the binormal/tangent vertex shader constants if the vertex format lacks binormals
  // (vlm_binormal_cache gets updated by the vertex loader when binormals are
  // present, though)
  if (vert_decl.normals[1].enable)
    return;

  vlm_tangent_cache[3] = 0;
  vlm_binormal_cache[3] = 0;

  auto& system = Core::System::GetInstance();
  auto& vertex_shader_manager = system.GetVertexShaderManager();
  if (memcmp(vertex_shader_manager.constants.cached_tangent, vlm_tangent_cache,
             sizeof(vlm_tangent_cache)))
  {
    memcpy(vertex_shader_manager.constants.cached_tangent, vlm_tangent_cache,
           sizeof(vlm_tangent_cache));
    vertex_shader_manager.dirty = true;
  }
  if (memcmp(vertex_shader_manager.constants.cached_binormal, vlm_binormal_cache,
             sizeof(vlm_binormal_cache)))
  {
    memcpy(vertex_shader_manager.constants.cached_binormal, vlm_binormal_cache,
           sizeof(vlm_binormal_cache));
    vertex_shader_manager.dirty = true;
  }

  if (vert_decl.normals[0].enable)
    return;

  vlm_normal_cache[3] = 0;
  if (memcmp(vertex_shader_manager.constants.cached_normal, vlm_normal_cache,
             sizeof(vlm_normal_cache)))
  {
    memcpy(vertex_shader_manager.constants.cached_normal, vlm_normal_cache,
           sizeof(vlm_normal_cache));
    vertex_shader_manager.dirty = true;
  }
}

void VertexManagerBase::UpdatePipelineConfig()
{
  struct gfx_vertex_format* vertex_format = vlm_get_current_vertex_format();
  if (vertex_format != m_current_pipeline_config.vertex_format)
  {
    m_current_pipeline_config.vertex_format = vertex_format;
    m_current_uber_pipeline_config.vertex_format =
        vlm_get_uber_vertex_format(&vertex_format->decl);
    m_pipeline_config_changed = true;
  }

  struct vertex_shader_uid_data vs_uid;
  memset(&vs_uid, 0, sizeof(vs_uid));
  vertex_shader_uid_get(&vs_uid, vlm_current_components);
  if (memcmp(&vs_uid, &m_current_pipeline_config.vs_uid, sizeof(vs_uid)))
  {
    m_current_pipeline_config.vs_uid = vs_uid;
    uber_vertex_shader_uid_get(&m_current_uber_pipeline_config.vs_uid);
    m_pipeline_config_changed = true;
  }

  struct pixel_shader_uid_data ps_uid;
  memset(&ps_uid, 0, sizeof(ps_uid));
  pixel_shader_uid_get(&ps_uid, g_bounding_box->active);
  if (memcmp(&ps_uid, &m_current_pipeline_config.ps_uid, sizeof(ps_uid)))
  {
    m_current_pipeline_config.ps_uid = ps_uid;
    uber_pixel_shader_uid_get(&m_current_uber_pipeline_config.ps_uid);
    m_pipeline_config_changed = true;
  }

  struct geometry_shader_uid_data gs_uid;
  memset(&gs_uid, 0, sizeof(gs_uid));
  geometry_shader_uid_get(&gs_uid, GetCurrentPrimitiveType());
  if (memcmp(&gs_uid, &m_current_pipeline_config.gs_uid, sizeof(gs_uid)))
  {
    m_current_pipeline_config.gs_uid = gs_uid;
    m_current_uber_pipeline_config.gs_uid = gs_uid;
    m_pipeline_config_changed = true;
  }

  if (m_rasterization_state_changed)
  {
    m_rasterization_state_changed = false;

    const RasterizationState new_rs = rasterization_state_from_bp(&bpmem, m_current_primitive_type);
    if (new_rs.hex != m_current_pipeline_config.rasterization_state.hex)
    {
      m_current_pipeline_config.rasterization_state = new_rs;
      m_current_uber_pipeline_config.rasterization_state = new_rs;
      m_pipeline_config_changed = true;
    }
  }

  if (m_depth_state_changed)
  {
    m_depth_state_changed = false;

    const DepthState new_ds = depth_state_from_bp(&bpmem);
    if (new_ds.hex != m_current_pipeline_config.depth_state.hex)
    {
      m_current_pipeline_config.depth_state = new_ds;
      m_current_uber_pipeline_config.depth_state = new_ds;
      m_pipeline_config_changed = true;
    }
  }

  if (m_blending_state_changed)
  {
    m_blending_state_changed = false;

    const BlendingState new_bs = blending_state_from_bp(&bpmem);
    if (new_bs.hex != m_current_pipeline_config.blending_state.hex)
    {
      m_current_pipeline_config.blending_state = new_bs;
      m_current_uber_pipeline_config.blending_state = new_bs;
      m_pipeline_config_changed = true;
    }
  }
}

void VertexManagerBase::UpdatePipelineObject()
{
  if (!m_pipeline_config_changed)
    return;

  m_current_pipeline_object = nullptr;
  m_current_draw_state_set = false;
  m_pipeline_config_changed = false;

  switch (g_ActiveConfig.iShaderCompilationMode)
  {
  case SHADER_COMPILATION_SYNCHRONOUS:
  {
    // Ubershaders disabled? Block and compile the specialized shader.
    m_current_pipeline_object =
        g_shader_cache->GetPipelineForUid(m_current_pipeline_config, &m_current_draw_state);
    m_current_draw_state_set = true;
  }
  break;

  case SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS:
  {
    // Exclusive ubershader mode, always use ubershaders.
    m_current_pipeline_object =
        g_shader_cache->GetUberPipelineForUid(m_current_uber_pipeline_config, &m_current_draw_state);
    m_current_draw_state_set = true;
  }
  break;

  case SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS:
  case SHADER_COMPILATION_ASYNCHRONOUS_SKIP_RENDERING:
  {
    /* no threads to build on: asking for the pipeline in the background
     * would build it on the spot, then an ubershader one besides */
    if (!g_shader_cache->CanCompileInBackground())
    {
      m_current_pipeline_object =
          g_shader_cache->GetPipelineForUid(m_current_pipeline_config, &m_current_draw_state);
      m_current_draw_state_set = true;
      return;
    }
    // Can we background compile shaders? If so, get the pipeline asynchronously.
    const struct gfx_pipeline* pipeline = nullptr;
    const bool built = g_shader_cache->GetPipelineForUidAsync(m_current_pipeline_config,
                                                              &m_current_draw_state, &pipeline);
    if (built && (!pipeline || gfx_pipeline_is_ready(pipeline)))
    {
      // Specialized shaders are ready, prefer these.
      m_current_pipeline_object = pipeline;
      m_current_draw_state_set = true;
      return;
    }
    /* built and still compiling on the driver's threads: asked again
     * next draw, until it is ready */
    if (built)
      m_pipeline_config_changed = true;

    if (g_ActiveConfig.iShaderCompilationMode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS)
    {
      // Specialized shaders not ready, use the ubershaders.
      m_current_pipeline_object = g_shader_cache->GetUberPipelineForUid(
          m_current_uber_pipeline_config, &m_current_draw_state);
      m_current_draw_state_set = true;
    }
    else
    {
      // Ensure we try again next draw. Otherwise, if no registers change between frames, the
      // object will never be drawn, even when the shader is ready.
      m_pipeline_config_changed = true;
    }
  }
  break;
  }
}

void VertexManagerBase::OnConfigChange()
{
  // Reload index generator function tables in case VS expand config changed
  index_generator_init(&m_index_generator, g_backend_info.bSupportsPrimitiveRestart,
                       video_config_vs_line_point_expand(&g_Config));
}

void VertexManagerBase::OnDraw()
{
  m_draw_counter++;

  // If the last efb copy was too close to the one before it, don't forget about it until the next
  // efb copy happens (which might not be for a long time)
  u32 diff = m_draw_counter - m_last_efb_copy_draw_counter;
  if (m_unflushed_efb_copy && diff > MINIMUM_DRAW_CALLS_PER_COMMAND_BUFFER_FOR_READBACK)
  {
    gfx_flush();
    m_unflushed_efb_copy = false;
    m_last_efb_copy_draw_counter = m_draw_counter;
  }

  // If we didn't have any CPU access last frame, do nothing.
  if (m_next_command_buffer_kick == m_num_command_buffer_kicks || !m_allow_background_execution)
    return;

  // Check if this draw is scheduled to kick a command buffer: the kicks rise, as the draw
  // counter does, so only the next one can match.
  while (m_next_command_buffer_kick < m_num_command_buffer_kicks &&
         m_scheduled_command_buffer_kicks[m_next_command_buffer_kick] < m_draw_counter)
  {
    m_next_command_buffer_kick++;
  }
  if (m_next_command_buffer_kick < m_num_command_buffer_kicks &&
      m_scheduled_command_buffer_kicks[m_next_command_buffer_kick] == m_draw_counter)
  {
    m_next_command_buffer_kick++;
    // Kick a command buffer on the background thread.
    gfx_flush();
    m_unflushed_efb_copy = false;
    m_last_efb_copy_draw_counter = m_draw_counter;
  }
}

void VertexManagerBase::OnCPUEFBAccess()
{
  // Check this isn't another access without any draws in between.
  if (m_num_cpu_accesses != 0 &&
      m_cpu_accesses_this_frame[m_num_cpu_accesses - 1] == m_draw_counter)
    return;

  // Store the current draw counter for scheduling in OnEndFrame.
  if (m_num_cpu_accesses < MAX_CPU_ACCESSES)
    m_cpu_accesses_this_frame[m_num_cpu_accesses++] = m_draw_counter;
}

void VertexManagerBase::OnEFBCopyToRAM()
{
  // If we're not deferring, try to preempt it next frame.
  if (!g_ActiveConfig.bDeferEFBCopies)
  {
    OnCPUEFBAccess();
    return;
  }

  // Otherwise, only execute if we have at least 10 objects between us and the last copy.
  const u32 diff = m_draw_counter - m_last_efb_copy_draw_counter;
  m_last_efb_copy_draw_counter = m_draw_counter;
  if (diff < MINIMUM_DRAW_CALLS_PER_COMMAND_BUFFER_FOR_READBACK)
  {
    m_unflushed_efb_copy = true;
    return;
  }

  m_unflushed_efb_copy = false;
  gfx_flush();
}

void VertexManagerBase::OnEndFrame()
{
  m_draw_counter = 0;
  m_last_efb_copy_draw_counter = 0;
  m_num_command_buffer_kicks = 0;
  m_next_command_buffer_kick = 0;

  // If we have no CPU access at all, leave everything in the one command buffer for maximum
  // parallelism between CPU/GPU, at the cost of slightly higher latency.
  if (m_num_cpu_accesses == 0)
    return;

  // In order to reduce CPU readback latency, we want to kick a command buffer roughly halfway
  // between the draw counters that invoked the readback, or every 250 draws, whichever is
  // smaller.
  if (g_ActiveConfig.iCommandBufferExecuteInterval > 0)
  {
    u32 last_draw_counter = 0;
    u32 interval = static_cast<u32>(g_ActiveConfig.iCommandBufferExecuteInterval);
    for (u32 i = 0; i < m_num_cpu_accesses; i++)
    {
      const u32 draw_counter = m_cpu_accesses_this_frame[i];
      // We don't want to waste executing command buffers for only a few draws, so set a minimum.
      // Leave last_draw_counter as-is, so we get the correct number of draws between submissions.
      u32 draw_count = draw_counter - last_draw_counter;
      if (draw_count < MINIMUM_DRAW_CALLS_PER_COMMAND_BUFFER_FOR_READBACK)
        continue;

      if (draw_count <= interval)
      {
        u32 mid_point = draw_count / 2;
        if (m_num_command_buffer_kicks < MAX_COMMAND_BUFFER_KICKS)
          m_scheduled_command_buffer_kicks[m_num_command_buffer_kicks++] =
              last_draw_counter + mid_point;
      }
      else
      {
        u32 counter = interval;
        while (counter < draw_count && m_num_command_buffer_kicks < MAX_COMMAND_BUFFER_KICKS)
        {
          m_scheduled_command_buffer_kicks[m_num_command_buffer_kicks++] =
              last_draw_counter + counter;
          counter += interval;
        }
      }

      last_draw_counter = draw_counter;
    }
  }

  m_num_cpu_accesses = 0;

  // We invalidate the pipeline object at the start of the frame.
  // This is for the rare case where only a single pipeline configuration is used,
  // and hybrid ubershaders have compiled the specialized shader, but without any
  // state changes the specialized shader will not take over.
  InvalidatePipelineObject();
}

void VertexManagerBase::UploadMotionVectors(PrimitiveType primitive_type, bool gx)
{
  static_assert(UPSCALER_PREV_ROWS == MV_BLOCK_ROWS &&
                    UPSCALER_PREV_SHORT_ROWS == MV_BLOCK_SHORT_ROWS,
                "the shaders' block of the frame before's matrices is the upscaler's");
  const VertexShaderConstants& c = Core::System::GetInstance().GetVertexShaderManager().constants;
  const bool indices = gx && (c.components & VB_HAS_POSMTXIDX) != 0;
  const u32 size = 16 * (1 + (indices ? MV_BLOCK_ROWS : MV_BLOCK_SHORT_ROWS));
  float(*const block)[4] =
      g_gfx_ops->map_motion_vectors(reinterpret_cast<struct gfx_vertex_manager*>(this), size);
  if (!block)
    return;

  // mv_scale: half the viewport in pixels, y down
  block[0][0] = 0.5f * std::fabs(fbm_scale_xf(2.f * xfmem.viewport.wd));
  block[0][1] = -0.5f * std::fabs(fbm_scale_xf(2.f * xfmem.viewport.ht));
  // the jitter, in clip space: a pixel is 1 / mv_scale
  {
    float jitter_x, jitter_y;
    upscaler_jitter(&jitter_x, &jitter_y);
    block[0][2] = block[0][0] != 0.0f ? jitter_x / block[0][0] : 0.0f;
    block[0][3] = block[0][1] != 0.0f ? jitter_y / block[0][1] : 0.0f;
  }

  // mv_prev: the matrices of the frame before's draw sent alike, written in place (the
  // ubershaders read none)
  if (gx)
  {
    const u32 words[7] = {c.components,
                          static_cast<u32>(primitive_type),
                          index_generator_num_verts(&m_index_generator),
                          index_generator_index_len(&m_index_generator),
                          g_main_cp_state.matrix_index_a.PosNormalMtxIdx,
                          bpmem.genMode.numtexgens != 0 ?
                              static_cast<u32>(tex_unit(&bpmem.tex, 0)->texImage3.image_base) :
                              0u,
                          bpmem.genMode.numtevstages};
    upscaler_match(upscaler_signature(words, 7), &c.projection[0][0], &c.posnormalmatrix[0][0],
                   indices ? &c.transformmatrices[0][0] : nullptr, block + 1);
  }
  g_gfx_ops->commit_motion_vectors(reinterpret_cast<struct gfx_vertex_manager*>(this), size);
}

void VertexManagerBase::RenderDrawCall(pixel_shader_manager_t& pixel_shader_manager,
                                       geometry_shader_manager_t& geometry_shader_manager,
                                       PrimitiveType primitive_type,
                                       const struct gfx_pipeline* current_pipeline)
{
  // Now we can upload uniforms, as nothing else will override them.
  gsm_set_constants(&geometry_shader_manager, primitive_type);
  psm_set_constants(&pixel_shader_manager);
  UploadUniforms();
  // the draw's motion vectors (a GX pipeline's specialized shaders) and jitter (the ubershaders')
  if (FB_MOTION(current_pipeline->config.framebuffer) &&
      current_pipeline->config.usage != GFX_PIPELINE_UTILITY)
  {
    UploadMotionVectors(primitive_type, current_pipeline->config.usage == GFX_PIPELINE_GX);
  }

  gfx_set_pipeline(current_pipeline);
  if (m_current_draw_state_set &&
      (g_backend_info.uDrawStateRasterizationBits | g_backend_info.uDrawStateDepthBits |
       g_backend_info.uDrawStateBlendingBits))
  {
    gfx_set_draw_state(m_current_draw_state.rasterization, m_current_draw_state.depth,
                       m_current_draw_state.blending);
  }

  u32 base_vertex, base_index;
  CommitBuffer(index_generator_num_verts(&m_index_generator),
               vlm_get_current_vertex_format()->decl.stride,
               index_generator_index_len(&m_index_generator), &base_vertex, &base_index);

  if (g_backend_info.api_type != API_TYPE_D3D &&
      video_config_vs_line_point_expand(&g_ActiveConfig) &&
      (primitive_type == PRIMITIVE_TYPE_POINTS || primitive_type == PRIMITIVE_TYPE_LINES))
  {
    // VS point/line expansion puts the vertex id at gl_VertexID << 2
    // That means the base vertex has to be adjusted to match
    // (The shader adds this after shifting right on D3D, so no need to do this)
    base_vertex <<= 2;
  }

  if (g_ActiveConfig.bPerfQueriesEnable)
    gfx_enable_query(bpmem.zcontrol.early_ztest ? GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC :
                                                  GFX_QUERY_GROUP_ZCOMP);

  DrawCurrentBatch(base_index, index_generator_index_len(&m_index_generator), base_vertex);

  // Track the total emulated state draws

  if (g_ActiveConfig.bPerfQueriesEnable)
    gfx_disable_query(bpmem.zcontrol.early_ztest ? GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC :
                                                   GFX_QUERY_GROUP_ZCOMP);
}

/* The backend interface's view of the vertex manager (VideoCommon/GfxBackend.h) */
extern "C" void gfx_vertex_manager_set_buffer(struct gfx_vertex_manager* self, uint8_t* base,
                                              uint8_t* cur, uint8_t* end, uint16_t* indices)
{
  VertexManagerBase* const vm = reinterpret_cast<VertexManagerBase*>(self);
  vm->m_base_buffer_pointer = base;
  vm->m_cur_buffer_pointer = cur;
  vm->m_end_buffer_pointer = end;
  index_generator_start(&vm->m_index_generator, indices);
}

extern "C" bool gfx_vertex_manager_waits(const struct gfx_vertex_manager* self)
{
  return reinterpret_cast<const VertexManagerBase*>(self)->TexelUploadWaits();
}

extern "C" void gfx_vertex_manager_invalidate_constants(void)
{
  VertexManagerBase::InvalidateConstants();
}

/* For C (VideoCommon/VideoC.h) */
void vertex_manager_flush(void)
{
  g_vertex_manager->Flush();
}

u8* vertex_manager_prepare_for_vertices(u32 primitive, u32 count, u32 stride, bool cull_all)
{
  return g_vertex_manager
      ->PrepareForAdditionalData(static_cast<Primitive>(primitive), count, stride, cull_all)
      .GetPointer();
}

u8* vertex_manager_disable_cull_all(u32 stride)
{
  return g_vertex_manager->DisableCullAll(stride).GetPointer();
}

void vertex_manager_add_vertices(u32 primitive, u32 count, u32 stride)
{
  g_vertex_manager->AddIndices(static_cast<Primitive>(primitive), count);
  g_vertex_manager->FlushData(count, stride);
}

bool vertex_manager_has_sendable_vertices(void)
{
  return g_vertex_manager->HasSendableVertices();
}

bool vertex_manager_are_all_vertices_culled(const struct gfx_vertex_decl* decl, u32 primitive,
                                            const u8* vertices, u32 count)
{
  return g_vertex_manager->AreAllVerticesCulled(*decl, static_cast<Primitive>(primitive), vertices,
                                                count);
}

void vertex_manager_on_cpu_efb_access(void)
{
  g_vertex_manager->OnCPUEFBAccess();
}

void vertex_manager_upload_utility_uniforms(const void* uniforms, u32 size)
{
  g_vertex_manager->UploadUtilityUniforms(uniforms, size);
}

void vertex_manager_upload_utility_vertices(const void* vertices, u32 stride, u32 num_vertices,
                                            const u16* indices, u32 num_indices,
                                            u32* out_base_vertex, u32* out_base_index)
{
  g_vertex_manager->UploadUtilityVertices(vertices, stride, num_vertices, indices, num_indices,
                                          out_base_vertex, out_base_index);
}

bool vertex_manager_upload_texel_buffer(const void* data, u32 size, u32 format, u32* out_offset)
{
  return g_vertex_manager->UploadTexelBuffer(data, size, format, out_offset);
}

bool vertex_manager_upload_texel_buffer_palette(const void* data, u32 size, u32 format,
                                                u32* out_offset, const void* palette,
                                                u32 palette_size, u32 palette_format,
                                                u32* out_palette_offset)
{
  return g_vertex_manager->UploadTexelBuffer(data, size, format, out_offset, palette, palette_size,
                                             palette_format, out_palette_offset);
}

void vertex_manager_set_texel_upload_waits(bool waits)
{
  g_vertex_manager->SetTexelUploadWaits(waits);
}

void vertex_manager_on_efb_copy_to_ram(void)
{
  g_vertex_manager->OnEFBCopyToRAM();
}

static_assert(VERTEX_MANAGER_MAX_VERTEX_BYTES == VertexManagerBase::MAXVBUFFERSIZE);
static_assert(VERTEX_MANAGER_MAX_INDICES == VertexManagerBase::MAXIBUFFERSIZE);

void vertex_manager_default_draw_current_batch(struct gfx_vertex_manager* self, uint32_t base_index,
                                               uint32_t num_indices, uint32_t base_vertex)
{
  reinterpret_cast<VertexManagerBase*>(self)->BaseDrawCurrentBatch(base_index, num_indices,
                                                                   base_vertex);
}

void vertex_manager_default_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  reinterpret_cast<VertexManagerBase*>(self)->BaseResetBuffer(vertex_stride);
}

struct gfx_data_reader
vertex_manager_default_prepare_for_additional_data(struct gfx_vertex_manager* self,
                                                   uint32_t primitive, uint32_t count,
                                                   uint32_t stride, bool cullall)
{
  return GfxDataReader(reinterpret_cast<VertexManagerBase*>(self)->BasePrepareForAdditionalData(
      static_cast<OpcodeDecoder::Primitive>(primitive), count, stride, cullall));
}

void vertex_manager_default_delete(struct gfx_vertex_manager* self)
{
  delete reinterpret_cast<VertexManagerBase*>(self);
}

bool vertex_manager_default_initialize(struct gfx_vertex_manager* self)
{
  return reinterpret_cast<VertexManagerBase*>(self)->BaseInitialize();
}
