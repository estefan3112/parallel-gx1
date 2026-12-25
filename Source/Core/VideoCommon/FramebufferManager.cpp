// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/FramebufferManagerC.h"

#include <retro_miscellaneous.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/System.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

// Maximum number of pixels poked in one batch * 6
constexpr size_t MAX_POKE_VERTICES = 32768;

FramebufferManager* g_framebuffer_manager = nullptr;

FramebufferManager::FramebufferManager() : m_prev_efb_format(PIXEL_FORMAT_NONE)
{
}

FramebufferManager::~FramebufferManager()
{
  event_hook_remove(&m_end_of_frame_event);
  free(m_color_poke_vertices);
  free(m_depth_poke_vertices);
  DestroyClearPipelines();
  DestroyPokePipelines();
  DestroyConversionPipelines();
  DestroyReadbackPipelines();
  DestroyReadbackFramebuffer();
  DestroyEFBFramebuffer();
  free(m_efb_color_cache.tiles);
  free(m_efb_depth_cache.tiles);
}

bool FramebufferManager::Initialize(int efb_scale)
{
  if (!CreateEFBFramebuffer(efb_scale))
  {
    PanicAlert("Failed to create EFB framebuffer");
    return false;
  }

  m_efb_cache_tile_size = static_cast<u32>(MAX(g_ActiveConfig.iEFBAccessTileSize, 0));
  if (!CreateReadbackFramebuffer())
  {
    PanicAlert("Failed to create EFB readback framebuffer");
    return false;
  }

  if (!CompileReadbackPipelines())
  {
    PanicAlert("Failed to compile EFB readback pipelines");
    return false;
  }

  if (!CompileConversionPipelines())
  {
    PanicAlert("Failed to compile EFB conversion pipelines");
    return false;
  }

  if (!CompileClearPipelines())
  {
    PanicAlert("Failed to compile EFB clear pipelines");
    return false;
  }

  if (!CompilePokePipelines())
  {
    PanicAlert("Failed to compile EFB poke pipelines");
    return false;
  }

  event_hook_register(
      &m_end_of_frame_event, &video_events_get()->after_frame_event,
      [](void* user, void*) { static_cast<FramebufferManager*>(user)->EndOfFrame(); }, this);

  return true;
}

void FramebufferManager::RecreateEFBFramebuffer(int efb_scale)
{
  FlushEFBPokes();
  InvalidatePeekCache(true);

  DestroyReadbackFramebuffer();
  DestroyEFBFramebuffer();
  if (!CreateEFBFramebuffer(efb_scale) || !CreateReadbackFramebuffer())
    PanicAlert("Failed to recreate EFB framebuffer");
}

void FramebufferManager::RecompileShaders()
{
  DestroyPokePipelines();
  DestroyClearPipelines();
  DestroyConversionPipelines();
  DestroyReadbackPipelines();
  if (!CompileReadbackPipelines() || !CompileConversionPipelines() || !CompileClearPipelines() ||
      !CompilePokePipelines())
  {
    PanicAlert("Failed to recompile EFB pipelines");
  }
}

u32 FramebufferManager::GetEFBColorFormat()
{
  // The EFB can be set to different pixel formats by the game through the
  // BPMEM_ZCOMPARE register (which should probably have a different name).
  // They are:
  // - 24-bit RGB (8-bit components) with 24-bit Z
  // - 24-bit RGBA (6-bit components) with 24-bit Z
  // - Multisampled 16-bit RGB (5-6-5 format) with 16-bit Z
  // We only use one EFB format here: 32-bit ARGB with 32-bit Z.
  // Multisampling depends on user settings.
  // The distinction becomes important for certain operations, i.e. the
  // alpha channel should be ignored if the EFB does not have one.
  return GFX_TEXFMT_RGBA8;
}

u32 FramebufferManager::GetEFBDepthFormat()
{
  // 32-bit depth clears are broken in the Adreno Vulkan driver, and have no effect.
  // To work around this, we use a D24_S8 buffer instead, which results in a loss of accuracy.
  // We still resolve this to a R32F texture, as there is no 24-bit format.
  if (driver_has_bug(DRIVER_BUG_BROKEN_D32F_CLEAR))
    return GFX_TEXFMT_D24_S8;
  else
    return GFX_TEXFMT_D32F;
}

u32 FramebufferManager::GetEFBDepthCopyFormat()
{
  return GFX_TEXFMT_R32F;
}

static u32 CalculateEFBLayers()
{
  return (g_ActiveConfig.stereo_mode != STEREO_MODE_OFF) ? 2 : 1;
}

struct gfx_texture_config FramebufferManager::GetEFBColorTextureConfig(u32 width, u32 height)
{
  return gfx_texture_config_make(width, height, 1, CalculateEFBLayers(),
                                 g_ActiveConfig.iMultisamples, GetEFBColorFormat(),
                                 GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
}

struct gfx_texture_config FramebufferManager::GetEFBDepthTextureConfig(u32 width, u32 height)
{
  return gfx_texture_config_make(width, height, 1, CalculateEFBLayers(),
                                 g_ActiveConfig.iMultisamples, GetEFBDepthFormat(),
                                 GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
}

FramebufferState FramebufferManager::GetEFBFramebufferState() const
{
  FramebufferState ret = {};
  ret.color_texture_format = m_efb_color_texture->config.format;
  ret.depth_texture_format = m_efb_depth_texture->config.format;
  ret.per_sample_shading = IsEFBMultisampled() && g_ActiveConfig.bSSAA;
  ret.samples = m_efb_color_texture->config.samples;
  ret.motion_vectors = m_efb_mv_texture != nullptr;
  return ret;
}

struct gfx_rect FramebufferManager::ConvertEFBRectangle(const struct gfx_rect& rc) const
{
  struct gfx_rect result;
  result.left = EFBToScaledX(rc.left);
  result.top = EFBToScaledY(rc.top);
  result.right = EFBToScaledX(rc.right);
  result.bottom = EFBToScaledY(rc.bottom);
  return result;
}

unsigned int FramebufferManager::GetEFBScale() const
{
  return m_efb_scale;
}

int FramebufferManager::EFBToScaledX(int x) const
{
  return x * static_cast<int>(m_efb_scale);
}

int FramebufferManager::EFBToScaledY(int y) const
{
  return y * static_cast<int>(m_efb_scale);
}

float FramebufferManager::EFBToScaledXf(float x) const
{
  return x * ((float)GetEFBWidth() / (float)EFB_WIDTH);
}

float FramebufferManager::EFBToScaledYf(float y) const
{
  return y * ((float)GetEFBHeight() / (float)EFB_HEIGHT);
}

void FramebufferManager::CalculateTargetSize(int efb_scale, u32* width, u32* height)
{
  if (efb_scale == EFB_SCALE_AUTO_INTEGRAL)
    m_efb_scale = g_presenter->AutoIntegralScale();
  else
    m_efb_scale = efb_scale;

  const u32 max_size = g_backend_info.MaxTextureSize;
  if (max_size < EFB_WIDTH * m_efb_scale)
    m_efb_scale = max_size / EFB_WIDTH;

  *width = MAX(EFB_WIDTH * static_cast<int>(m_efb_scale), 1u);
  *height = MAX(EFB_HEIGHT * static_cast<int>(m_efb_scale), 1u);
}

bool FramebufferManager::CreateEFBFramebuffer(int efb_scale)
{
  u32 width, height;
  CalculateTargetSize(efb_scale, &width, &height);

  const struct gfx_texture_config efb_color_texture_config =
      GetEFBColorTextureConfig(width, height);
  const struct gfx_texture_config efb_depth_texture_config =
      GetEFBDepthTextureConfig(width, height);

  // We need a second texture to swap with for changing pixel formats
  m_efb_color_texture = gfx_create_texture(&efb_color_texture_config, "EFB color texture");
  m_efb_depth_texture = gfx_create_texture(&efb_depth_texture_config, "EFB depth texture");
  m_efb_convert_color_texture =
      gfx_create_texture(&efb_color_texture_config, "EFB convert color texture");
  if (!m_efb_color_texture || !m_efb_depth_texture || !m_efb_convert_color_texture)
    return false;

  // Drawn for the temporal upscaler: its motion vectors beside the colour, in both framebuffers
  // as the depth is (Upscaler.h)
  if (shader_host_config_current().motion_vectors)
  {
    const struct gfx_texture_config mv_config = gfx_texture_config_make(
        width, height, 1, efb_color_texture_config.layers, efb_color_texture_config.samples,
        GFX_TEXFMT_RG16F, GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
    m_efb_mv_texture = gfx_create_texture(&mv_config, "EFB motion vector texture");
    if (m_efb_mv_texture)
    {
      m_efb_framebuffer =
          gfx_create_framebuffer_mv(m_efb_color_texture, m_efb_depth_texture, m_efb_mv_texture);
      m_efb_convert_framebuffer = gfx_create_framebuffer_mv(m_efb_convert_color_texture,
                                                            m_efb_depth_texture, m_efb_mv_texture);
    }
    if (!m_efb_framebuffer || !m_efb_convert_framebuffer)
    {
      /* none: the frames are drawn as they always are */
      gfx_framebuffer_delete(m_efb_framebuffer);
      gfx_framebuffer_delete(m_efb_convert_framebuffer);
      m_efb_framebuffer = m_efb_convert_framebuffer = nullptr;
      gfx_texture_delete(m_efb_mv_texture);
      m_efb_mv_texture = nullptr;
    }
    else
    {
      /* the ring they are lent from, this pair its first; as many more as there are */
      m_lend[0].depth = m_efb_depth_texture;
      m_lend[0].motion_vectors = m_efb_mv_texture;
      m_lend[0].framebuffers[0] = m_efb_framebuffer;
      m_lend[0].framebuffers[1] = m_efb_convert_framebuffer;
      for (m_lend_slots = 1; m_lend_slots < LEND_SLOTS; m_lend_slots++)
      {
        LendSlot* const slot = &m_lend[m_lend_slots];
        slot->depth = gfx_create_texture(&efb_depth_texture_config, "EFB depth texture");
        slot->motion_vectors =
            gfx_create_texture(&m_efb_mv_texture->config, "EFB motion vector texture");
        if (slot->depth && slot->motion_vectors)
        {
          slot->framebuffers[0] =
              gfx_create_framebuffer_mv(m_efb_color_texture, slot->depth, slot->motion_vectors);
          slot->framebuffers[1] = gfx_create_framebuffer_mv(m_efb_convert_color_texture,
                                                            slot->depth, slot->motion_vectors);
        }
        if (!slot->framebuffers[0] || !slot->framebuffers[1])
        {
          gfx_framebuffer_delete(slot->framebuffers[0]);
          gfx_framebuffer_delete(slot->framebuffers[1]);
          gfx_texture_delete(slot->depth);
          gfx_texture_delete(slot->motion_vectors);
          *slot = LendSlot{};
          break;
        }
        /* drawn over first by the copy that lends to it, which clears the depth and motion */
      }
      m_lend_current = 0;
      m_efb_color_swapped = false;
    }
  }
  if (!m_efb_framebuffer)
  {
    m_efb_framebuffer = gfx_create_framebuffer(m_efb_color_texture, m_efb_depth_texture);
    m_efb_convert_framebuffer =
        gfx_create_framebuffer(m_efb_convert_color_texture, m_efb_depth_texture);
  }
  if (!m_efb_framebuffer || !m_efb_convert_framebuffer)
    return false;

  // Create resolved textures if MSAA is on
  if ((g_ActiveConfig.iMultisamples > 1))
  {
    u32 flags = 0;
    if (!g_backend_info.bSupportsPartialMultisampleResolve)
      flags |= GFX_TEXFLAG_RENDER_TARGET;
    const struct gfx_texture_config color_resolve_config =
        gfx_texture_config_make(efb_color_texture_config.width, efb_color_texture_config.height, 1,
                                efb_color_texture_config.layers, 1, efb_color_texture_config.format,
                                flags, GFX_TEXTYPE_2D_ARRAY);
    m_efb_resolve_color_texture =
        gfx_create_texture(&color_resolve_config, "EFB color resolve texture");
    if (!m_efb_resolve_color_texture)
      return false;

    if (!g_backend_info.bSupportsPartialMultisampleResolve)
    {
      m_efb_color_resolve_framebuffer =
          gfx_create_framebuffer(m_efb_resolve_color_texture, nullptr);
      if (!m_efb_color_resolve_framebuffer)
        return false;
    }
  }

  // We also need one to convert the D24S8 to R32F if that is being used (Adreno).
  if ((g_ActiveConfig.iMultisamples > 1) || GetEFBDepthFormat() != GFX_TEXFMT_R32F)
  {
    const struct gfx_texture_config depth_resolve_config =
        gfx_texture_config_make(efb_depth_texture_config.width, efb_depth_texture_config.height, 1,
                                efb_depth_texture_config.layers, 1, GetEFBDepthCopyFormat(),
                                GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
    m_efb_depth_resolve_texture =
        gfx_create_texture(&depth_resolve_config, "EFB depth resolve texture");
    if (!m_efb_depth_resolve_texture)
      return false;

    m_efb_depth_resolve_framebuffer = gfx_create_framebuffer(m_efb_depth_resolve_texture, nullptr);
    if (!m_efb_depth_resolve_framebuffer)
      return false;
  }

  // Clear the renderable textures out.
  gfx_set_and_clear_framebuffer(m_efb_framebuffer, nullptr,
                                g_backend_info.bSupportsReversedDepthRange ? 1.0f : 0.0f);

  // Pixel Shader uses EFB scale as a constant, dirty that in case it changed
  psm_redo(&Core::System::GetInstance().GetPixelShaderManager());

  return true;
}

void FramebufferManager::DestroyEFBFramebuffer()
{
  /* the ring but the EFB's own, deleted below */
  for (u32 i = 0; i < m_lend_slots; i++)
  {
    LendSlot* const slot = &m_lend[i];
    if (slot->depth == m_efb_depth_texture)
    {
      *slot = LendSlot{};
      continue;
    }
    gfx_framebuffer_delete(slot->framebuffers[0]);
    gfx_framebuffer_delete(slot->framebuffers[1]);
    gfx_texture_delete(slot->depth);
    gfx_texture_delete(slot->motion_vectors);
    *slot = LendSlot{};
  }
  m_lend_slots = 0;
  m_lend_current = 0;
  m_efb_color_swapped = false;
  gfx_framebuffer_delete(m_efb_framebuffer);
  m_efb_framebuffer = nullptr;
  gfx_framebuffer_delete(m_efb_convert_framebuffer);
  m_efb_convert_framebuffer = nullptr;
  gfx_framebuffer_delete(m_efb_color_resolve_framebuffer);
  m_efb_color_resolve_framebuffer = nullptr;
  gfx_framebuffer_delete(m_efb_depth_resolve_framebuffer);
  m_efb_depth_resolve_framebuffer = nullptr;
  gfx_texture_delete(m_efb_color_texture);
  m_efb_color_texture = nullptr;
  gfx_texture_delete(m_efb_convert_color_texture);
  m_efb_convert_color_texture = nullptr;
  gfx_texture_delete(m_efb_depth_texture);
  m_efb_depth_texture = nullptr;
  gfx_texture_delete(m_efb_mv_texture);
  m_efb_mv_texture = nullptr;
  gfx_texture_delete(m_efb_resolve_color_texture);
  m_efb_resolve_color_texture = nullptr;
  gfx_texture_delete(m_efb_depth_resolve_texture);
  m_efb_depth_resolve_texture = nullptr;
}

bool FramebufferManager::LendEFB(const struct gfx_rect& srcRect, bool depth_cleared, u32 busy,
                                 s8* slot, u32* generation)
{
  u32 next = m_lend_current;
  u32 i;

  if (m_lend_slots < 2)
    return false;
  /* the free one lent longest ago: the copies not shown yet keep theirs longest */
  for (i = 1; i < m_lend_slots; i++)
  {
    next = (m_lend_current + i) % m_lend_slots;
    if (!(busy & (1u << next)))
      break;
  }
  if (i == m_lend_slots)
    return false;

  *slot = static_cast<s8>(m_lend_current);
  *generation = m_lend[m_lend_current].generation;

  {
    const LendSlot* const from = &m_lend[m_lend_current];
    LendSlot* const to = &m_lend[next];
    const struct gfx_rect copied = ConvertEFBRectangle(srcRect);
    const int width = static_cast<int>(GetEFBWidth());
    const int height = static_cast<int>(GetEFBHeight());
    struct gfx_rect kept[2];
    u32 num_kept = 0;
    u32 k, layer;

    /* what is not cleared keeps its depth: everything, or what the copy leaves out, to the
     * right of it, then below; Direct3D copies a depth texture only whole */
    if (!depth_cleared || g_backend_info.api_type == API_TYPE_D3D)
    {
      kept[num_kept++] = gfx_rect_make(0, 0, width, height);
    }
    else
    {
      if (copied.right < width)
        kept[num_kept++] = gfx_rect_make(copied.right, 0, width, copied.bottom);
      if (copied.bottom < height)
        kept[num_kept++] = gfx_rect_make(0, copied.bottom, width, height);
    }
    if (num_kept)
    {
      FlushEFBPokes();
      gfx_texture_finished_rendering(from->depth);
      for (k = 0; k < num_kept; k++)
      {
        for (layer = 0; layer < GetEFBLayers(); layer++)
          gfx_texture_copy_rectangle(to->depth, from->depth, &kept[k], layer, 0, &kept[k], layer,
                                     0);
      }
    }

    to->generation++;
    m_lend_current = next;
    m_efb_depth_texture = to->depth;
    m_efb_mv_texture = to->motion_vectors;
    m_efb_framebuffer = to->framebuffers[m_efb_color_swapped ? 1 : 0];
    m_efb_convert_framebuffer = to->framebuffers[m_efb_color_swapped ? 0 : 1];
  }
  gfx_set_framebuffer(m_efb_framebuffer);
  FlagPeekCacheAsOutOfDate();
  return true;
}

bool FramebufferManager::GetLent(s8 slot, u32 generation, struct gfx_texture** depth,
                                 struct gfx_texture** motion_vectors) const
{
  const LendSlot* lent;
  if (slot < 0 || static_cast<u32>(slot) >= m_lend_slots)
    return false;
  lent = &m_lend[slot];
  if (lent->generation != generation || static_cast<u32>(slot) == m_lend_current)
    return false;
  *depth = lent->depth;
  *motion_vectors = lent->motion_vectors;
  return true;
}

void FramebufferManager::BindEFBFramebuffer()
{
  gfx_set_framebuffer(m_efb_framebuffer);
}

struct gfx_texture* FramebufferManager::ResolveEFBColorTexture(const struct gfx_rect& region)
{
  // Return the normal EFB texture if multisampling is off.
  if (!IsEFBMultisampled())
    return m_efb_color_texture;

  // It's not valid to resolve an out-of-range rectangle.
  struct gfx_rect clamped_region = region;
  gfx_rect_clamp(&clamped_region, 0, 0, GetEFBWidth(), GetEFBHeight());

  // Resolve to our already-created texture.
  if (g_backend_info.bSupportsPartialMultisampleResolve)
  {
    for (u32 layer = 0; layer < GetEFBLayers(); layer++)
    {
      gfx_texture_resolve(m_efb_resolve_color_texture, m_efb_color_texture, &clamped_region, layer,
                          0);
    }
  }
  else
  {
    gfx_begin_utility_drawing();
    gfx_texture_finished_rendering(m_efb_color_texture);
    gfx_set_and_discard_framebuffer(m_efb_color_resolve_framebuffer);
    gfx_set_pipeline(m_efb_color_resolve_pipeline);
    gfx_set_texture(0, m_efb_color_texture);
    gfx_set_sampler_state(0, sampler_state_point());
    gfx_set_viewport_and_scissor(clamped_region);
    gfx_draw(0, 3);
    gfx_texture_finished_rendering(m_efb_resolve_color_texture);
    gfx_end_utility_drawing();
  }
  gfx_texture_finished_rendering(m_efb_resolve_color_texture);
  return m_efb_resolve_color_texture;
}

struct gfx_texture* FramebufferManager::ResolveEFBDepthTexture(const struct gfx_rect& region,
                                                               bool force_r32f)
{
  if (!IsEFBMultisampled() &&
      (!force_r32f || m_efb_depth_texture->config.format == GFX_TEXFMT_D32F))
  {
    return m_efb_depth_texture;
  }

  // It's not valid to resolve an out-of-range rectangle.
  struct gfx_rect clamped_region = region;
  gfx_rect_clamp(&clamped_region, 0, 0, GetEFBWidth(), GetEFBHeight());

  gfx_begin_utility_drawing();
  gfx_texture_finished_rendering(m_efb_depth_texture);
  gfx_set_and_discard_framebuffer(m_efb_depth_resolve_framebuffer);
  gfx_set_pipeline(IsEFBMultisampled() ? m_efb_depth_resolve_pipeline :
                                         m_efb_depth_cache.copy_pipeline);
  gfx_set_texture(0, m_efb_depth_texture);
  gfx_set_sampler_state(0, sampler_state_point());
  gfx_set_viewport_and_scissor(clamped_region);
  gfx_draw(0, 3);
  gfx_texture_finished_rendering(m_efb_depth_resolve_texture);
  gfx_end_utility_drawing();

  return m_efb_depth_resolve_texture;
}

bool FramebufferManager::ReinterpretPixelData(EFBReinterpretType convtype)
{
  if (!m_format_conversion_pipelines[static_cast<u32>(convtype)])
    return false;

  // Draw to the secondary framebuffer.
  // We don't discard here because discarding the framebuffer also throws away the depth
  // buffer, which we want to preserve. If we find this to be hindering performance in the
  // future (e.g. on mobile/tilers), it may be worth discarding only the color buffer.
  gfx_begin_utility_drawing();
  gfx_texture_finished_rendering(m_efb_color_texture);
  gfx_set_framebuffer(m_efb_convert_framebuffer);
  gfx_set_viewport_and_scissor(gfx_framebuffer_rect(m_efb_framebuffer));
  gfx_set_pipeline(m_format_conversion_pipelines[static_cast<u32>(convtype)]);
  gfx_set_texture(0, m_efb_color_texture);
  gfx_draw(0, 3);

  // And swap the framebuffers around, so we do new drawing to the converted framebuffer.
  struct gfx_texture* const color_texture = m_efb_color_texture;
  m_efb_color_texture = m_efb_convert_color_texture;
  m_efb_convert_color_texture = color_texture;
  struct gfx_framebuffer* const framebuffer = m_efb_framebuffer;
  m_efb_framebuffer = m_efb_convert_framebuffer;
  m_efb_convert_framebuffer = framebuffer;
  m_efb_color_swapped = !m_efb_color_swapped;
  gfx_end_utility_drawing();
  InvalidatePeekCache(true);
  return true;
}

bool FramebufferManager::CompileConversionPipelines()
{
  for (u32 i = 0; i < NUM_EFB_REINTERPRET_TYPES; i++)
  {
    EFBReinterpretType convtype = static_cast<EFBReinterpretType>(i);
    const fb_format_conversion_args args = {convtype, GetEFBSamples()};
    char shader_name[64];
    snprintf(shader_name, sizeof(shader_name), "Framebuffer conversion pixel shader %u",
             static_cast<unsigned>(convtype));
    struct gfx_shader* const pixel_shader = gfx_create_shader_from_build(
        GFX_STAGE_PIXEL, fb_format_conversion_build, &args, shader_name);
    if (!pixel_shader)
      return false;

    struct gfx_pipeline_config config = {};
    config.vertex_shader = g_shader_cache->GetScreenQuadVertexShader();
    config.geometry_shader = IsEFBStereo() ? g_shader_cache->GetTexcoordGeometryShader() : nullptr;
    config.pixel_shader = pixel_shader;
    config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
    config.depth = depth_state_no_test().hex;
    config.blending = blending_state_no_blend().hex;
    config.framebuffer = GetEFBFramebufferState().hex;
    config.usage = GFX_PIPELINE_UTILITY;
    m_format_conversion_pipelines[i] = gfx_create_pipeline(&config, nullptr, 0);
    gfx_shader_delete(pixel_shader);
    if (!m_format_conversion_pipelines[i])
      return false;
  }

  return true;
}

void FramebufferManager::DestroyConversionPipelines()
{
  for (struct gfx_pipeline*& pipeline : m_format_conversion_pipelines)
  {
    gfx_pipeline_delete(pipeline);
    pipeline = nullptr;
  }
}

bool FramebufferManager::IsUsingTiledEFBCache() const
{
  return m_efb_cache_tile_size > 0;
}

bool FramebufferManager::IsEFBCacheTilePresent(bool depth, u32 x, u32 y, u32* tile_index) const
{
  const EFBCacheData& data = depth ? m_efb_depth_cache : m_efb_color_cache;
  if (!IsUsingTiledEFBCache())
  {
    *tile_index = 0;
  }
  else
  {
    const u32 tile_x = x / m_efb_cache_tile_size;
    const u32 tile_y = y / m_efb_cache_tile_size;
    *tile_index = (tile_y * m_efb_cache_tile_row_stride) + tile_x;
  }
  return data.tiles[*tile_index].present;
}

struct gfx_rect FramebufferManager::GetEFBCacheTileRect(u32 tile_index) const
{
  if (!IsUsingTiledEFBCache())
    return gfx_rect_make(0, 0, EFB_WIDTH, EFB_HEIGHT);

  const u32 tile_y = tile_index / m_efb_cache_tile_row_stride;
  const u32 tile_x = tile_index % m_efb_cache_tile_row_stride;
  const u32 start_y = tile_y * m_efb_cache_tile_size;
  const u32 start_x = tile_x * m_efb_cache_tile_size;
  return gfx_rect_make(start_x, start_y,
                       MIN(start_x + m_efb_cache_tile_size, static_cast<u32>(EFB_WIDTH)),
                       MIN(start_y + m_efb_cache_tile_size, static_cast<u32>(EFB_HEIGHT)));
}

u32 FramebufferManager::PeekEFBColor(u32 x, u32 y)
{
  // The y coordinate here assumes upper-left origin, but the readback texture is lower-left in GL.
  if (g_backend_info.bUsesLowerLeftOrigin)
    y = EFB_HEIGHT - 1 - y;

  u32 tile_index;
  if (!IsEFBCacheTilePresent(false, x, y, &tile_index))
    PopulateEFBCache(false, tile_index);

  m_efb_color_cache.tiles[tile_index].frame_access_mask |= 1;

  if (m_efb_color_cache.needs_flush)
  {
    gfx_staging_flush(m_efb_color_cache.readback_texture);
    m_efb_color_cache.needs_flush = false;
  }

  u32 value;
  gfx_staging_read_texel(m_efb_color_cache.readback_texture, x, y, &value);
  return value;
}

float FramebufferManager::PeekEFBDepth(u32 x, u32 y)
{
  // The y coordinate here assumes upper-left origin, but the readback texture is lower-left in GL.
  if (g_backend_info.bUsesLowerLeftOrigin)
    y = EFB_HEIGHT - 1 - y;

  u32 tile_index;
  if (!IsEFBCacheTilePresent(true, x, y, &tile_index))
    PopulateEFBCache(true, tile_index);

  m_efb_depth_cache.tiles[tile_index].frame_access_mask |= 1;

  if (m_efb_depth_cache.needs_flush)
  {
    gfx_staging_flush(m_efb_depth_cache.readback_texture);
    m_efb_depth_cache.needs_flush = false;
  }

  float value;
  gfx_staging_read_texel(m_efb_depth_cache.readback_texture, x, y, &value);
  return value;
}

void FramebufferManager::SetEFBCacheTileSize(u32 size)
{
  if (m_efb_cache_tile_size == size)
    return;

  InvalidatePeekCache(true);
  m_efb_cache_tile_size = size;
  DestroyReadbackFramebuffer();
  if (!CreateReadbackFramebuffer())
    PanicAlert("Failed to create EFB readback framebuffers");
}

void FramebufferManager::RefreshPeekCache()
{
  if (!m_efb_color_cache.needs_refresh && !m_efb_depth_cache.needs_refresh)
  {
    // The cache has already been refreshed.
    return;
  }

  bool flush_command_buffer = false;
  for (u32 i = 0; i < m_efb_color_cache.num_tiles; i++)
  {
    if (m_efb_color_cache.tiles[i].frame_access_mask != 0 && !m_efb_color_cache.tiles[i].present)
    {
      PopulateEFBCache(false, i, true);
      flush_command_buffer = true;
    }
    if (m_efb_depth_cache.tiles[i].frame_access_mask != 0 && !m_efb_depth_cache.tiles[i].present)
    {
      PopulateEFBCache(true, i, true);
      flush_command_buffer = true;
    }
  }

  m_efb_depth_cache.needs_refresh = false;
  m_efb_color_cache.needs_refresh = false;

  if (flush_command_buffer)
  {
    gfx_flush();
  }
}

void FramebufferManager::InvalidatePeekCache(bool forced)
{
  if (forced || m_efb_color_cache.out_of_date)
  {
    if (m_efb_color_cache.has_active_tiles)
    {
      for (u32 i = 0; i < m_efb_color_cache.num_tiles; i++)
      {
        m_efb_color_cache.tiles[i].present = false;
      }

      m_efb_color_cache.needs_refresh = true;
    }

    m_efb_color_cache.has_active_tiles = false;
    m_efb_color_cache.out_of_date = false;
  }
  if (forced || m_efb_depth_cache.out_of_date)
  {
    if (m_efb_depth_cache.has_active_tiles)
    {
      for (u32 i = 0; i < m_efb_depth_cache.num_tiles; i++)
      {
        m_efb_depth_cache.tiles[i].present = false;
      }

      m_efb_depth_cache.needs_refresh = true;
    }

    m_efb_depth_cache.has_active_tiles = false;
    m_efb_depth_cache.out_of_date = false;
  }
}

void FramebufferManager::FlagPeekCacheAsOutOfDate()
{
  if (m_efb_color_cache.has_active_tiles)
    m_efb_color_cache.out_of_date = true;
  if (m_efb_depth_cache.has_active_tiles)
    m_efb_depth_cache.out_of_date = true;

  if (!g_ActiveConfig.bEFBAccessDeferInvalidation)
    InvalidatePeekCache();
}

void FramebufferManager::EndOfFrame()
{
  for (u32 i = 0; i < m_efb_color_cache.num_tiles; i++)
  {
    m_efb_color_cache.tiles[i].frame_access_mask <<= 1;
    m_efb_depth_cache.tiles[i].frame_access_mask <<= 1;
  }
}

bool FramebufferManager::CompileReadbackPipelines()
{
  struct gfx_pipeline_config config = {};
  config.vertex_shader = g_shader_cache->GetTextureCopyVertexShader();
  config.geometry_shader = IsEFBStereo() ? g_shader_cache->GetTexcoordGeometryShader() : nullptr;
  config.pixel_shader = g_shader_cache->GetTextureCopyPixelShader();
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = framebuffer_state_color(GetEFBColorFormat()).hex;
  config.usage = GFX_PIPELINE_UTILITY;
  m_efb_color_cache.copy_pipeline = gfx_create_pipeline(&config, nullptr, 0);
  if (!m_efb_color_cache.copy_pipeline)
    return false;

  // same for depth, except different format
  config.framebuffer = framebuffer_state_color(GetEFBDepthCopyFormat()).hex;
  m_efb_depth_cache.copy_pipeline = gfx_create_pipeline(&config, nullptr, 0);
  if (!m_efb_depth_cache.copy_pipeline)
    return false;

  if (IsEFBMultisampled())
  {
    const u32 samples = GetEFBSamples();
    struct gfx_shader* const depth_resolve_shader = gfx_create_shader_from_build(
        GFX_STAGE_PIXEL, fb_resolve_depth_pixel_build, &samples, "Depth resolve pixel shader");
    if (!depth_resolve_shader)
      return false;

    config.pixel_shader = depth_resolve_shader;
    m_efb_depth_resolve_pipeline = gfx_create_pipeline(&config, nullptr, 0);
    gfx_shader_delete(depth_resolve_shader);
    if (!m_efb_depth_resolve_pipeline)
      return false;

    if (!g_backend_info.bSupportsPartialMultisampleResolve)
    {
      config.framebuffer = framebuffer_state_color(GetEFBColorFormat()).hex;
      struct gfx_shader* const color_resolve_shader = gfx_create_shader_from_build(
          GFX_STAGE_PIXEL, fb_resolve_color_pixel_build, &samples, "Color resolve pixel shader");
      if (!color_resolve_shader)
        return false;

      config.pixel_shader = color_resolve_shader;
      m_efb_color_resolve_pipeline = gfx_create_pipeline(&config, nullptr, 0);
      gfx_shader_delete(color_resolve_shader);
      if (!m_efb_color_resolve_pipeline)
        return false;
    }
  }

  // EFB restore pipeline
  struct gfx_shader* const restore_shader = gfx_create_shader_from_build(
      GFX_STAGE_PIXEL, fb_efb_restore_pixel_build, nullptr, "EFB restore pixel shader");
  if (!restore_shader)
    return false;

  config.depth = depth_state_always_write().hex;
  FramebufferState framebuffer_state = GetEFBFramebufferState();
  framebuffer_state.per_sample_shading = false;
  config.framebuffer = framebuffer_state.hex;
  config.vertex_shader = g_shader_cache->GetScreenQuadVertexShader();
  config.pixel_shader = restore_shader;
  m_efb_restore_pipeline = gfx_create_pipeline(&config, nullptr, 0);
  gfx_shader_delete(restore_shader);
  if (!m_efb_restore_pipeline)
    return false;

  return true;
}

void FramebufferManager::DestroyReadbackPipelines()
{
  gfx_pipeline_delete(m_efb_restore_pipeline);
  m_efb_restore_pipeline = nullptr;
  gfx_pipeline_delete(m_efb_color_resolve_pipeline);
  m_efb_color_resolve_pipeline = nullptr;
  gfx_pipeline_delete(m_efb_depth_resolve_pipeline);
  m_efb_depth_resolve_pipeline = nullptr;
  gfx_pipeline_delete(m_efb_depth_cache.copy_pipeline);
  m_efb_depth_cache.copy_pipeline = nullptr;
  gfx_pipeline_delete(m_efb_color_cache.copy_pipeline);
  m_efb_color_cache.copy_pipeline = nullptr;
}

bool FramebufferManager::CreateReadbackFramebuffer()
{
  if (GetEFBScale() != 1)
  {
    const struct gfx_texture_config color_config(
        IsUsingTiledEFBCache() ? m_efb_cache_tile_size : EFB_WIDTH,
        IsUsingTiledEFBCache() ? m_efb_cache_tile_size : EFB_HEIGHT, 1, 1, 1, GetEFBColorFormat(),
        GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
    m_efb_color_cache.texture = gfx_create_texture(&color_config, "EFB color cache");
    if (!m_efb_color_cache.texture)
      return false;

    m_efb_color_cache.framebuffer = gfx_create_framebuffer(m_efb_color_cache.texture, nullptr);
    if (!m_efb_color_cache.framebuffer)
      return false;
  }

  // Since we can't partially copy from a depth buffer directly to the staging texture in D3D, we
  // use an intermediate buffer to avoid copying the whole texture.
  if (!g_backend_info.bSupportsDepthReadback ||
      (IsUsingTiledEFBCache() && !g_backend_info.bSupportsPartialDepthCopies) ||
      !gfx_format_depth_matches_color(m_efb_depth_texture->config.format,
                                      GetEFBDepthCopyFormat()) ||
      GetEFBScale() != 1)
  {
    const struct gfx_texture_config depth_config(
        IsUsingTiledEFBCache() ? m_efb_cache_tile_size : EFB_WIDTH,
        IsUsingTiledEFBCache() ? m_efb_cache_tile_size : EFB_HEIGHT, 1, 1, 1,
        GetEFBDepthCopyFormat(), GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
    m_efb_depth_cache.texture = gfx_create_texture(&depth_config, "EFB depth cache");
    if (!m_efb_depth_cache.texture)
      return false;

    m_efb_depth_cache.framebuffer = gfx_create_framebuffer(m_efb_depth_cache.texture, nullptr);
    if (!m_efb_depth_cache.framebuffer)
      return false;
  }

  // Staging texture use the full EFB dimensions, as this is the buffer for the whole cache.
  struct gfx_texture_config staging_config = gfx_texture_config_make(
      EFB_WIDTH, EFB_HEIGHT, 1, 1, 1, GetEFBColorFormat(), 0, GFX_TEXTYPE_2D_ARRAY);
  m_efb_color_cache.readback_texture =
      gfx_create_staging_texture(GFX_STAGING_MUTABLE, &staging_config);
  staging_config.format = GetEFBDepthCopyFormat();
  m_efb_depth_cache.readback_texture =
      gfx_create_staging_texture(GFX_STAGING_MUTABLE, &staging_config);
  if (!m_efb_color_cache.readback_texture || !m_efb_depth_cache.readback_texture)
    return false;

  u32 total_tiles = 1;
  if (IsUsingTiledEFBCache())
  {
    const u32 tiles_wide = ((EFB_WIDTH + (m_efb_cache_tile_size - 1)) / m_efb_cache_tile_size);
    const u32 tiles_high = ((EFB_HEIGHT + (m_efb_cache_tile_size - 1)) / m_efb_cache_tile_size);
    total_tiles = tiles_wide * tiles_high;
    m_efb_cache_tile_row_stride = tiles_wide;
  }
  else
  {
    m_efb_cache_tile_row_stride = 1;
  }

  EFBCacheData* const caches[2] = {&m_efb_color_cache, &m_efb_depth_cache};
  for (EFBCacheData* const data : caches)
  {
    if (total_tiles > data->tiles_capacity)
    {
      EFBCacheTile* const tiles =
          static_cast<EFBCacheTile*>(realloc(data->tiles, total_tiles * sizeof(EFBCacheTile)));
      if (!tiles)
        return false;
      data->tiles = tiles;
      data->tiles_capacity = total_tiles;
    }
    memset(data->tiles, 0, total_tiles * sizeof(EFBCacheTile));
    data->num_tiles = total_tiles;
  }

  return true;
}

void FramebufferManager::DestroyReadbackFramebuffer()
{
  auto DestroyCache = [](EFBCacheData& data) {
    gfx_staging_delete(data.readback_texture);
    data.readback_texture = nullptr;
    gfx_framebuffer_delete(data.framebuffer);
    data.framebuffer = nullptr;
    gfx_texture_delete(data.texture);
    data.texture = nullptr;
    data.needs_refresh = false;
    data.has_active_tiles = false;
  };
  DestroyCache(m_efb_color_cache);
  DestroyCache(m_efb_depth_cache);
}

void FramebufferManager::PopulateEFBCache(bool depth, u32 tile_index, bool async)
{
  FlushEFBPokes();
  g_vertex_manager->OnCPUEFBAccess();

  // Force the path through the intermediate texture, as we can't do an image copy from a depth
  // buffer directly to a staging texture (must be the whole resource).
  const bool force_intermediate_copy =
      depth && (!g_backend_info.bSupportsDepthReadback ||
                (!g_backend_info.bSupportsPartialDepthCopies && IsUsingTiledEFBCache()) ||
                !gfx_format_depth_matches_color(m_efb_depth_texture->config.format,
                                                GetEFBDepthCopyFormat()));

  // Issue a copy from framebuffer -> copy texture if we have >1xIR or MSAA on.
  EFBCacheData& data = depth ? m_efb_depth_cache : m_efb_color_cache;
  const struct gfx_rect rect = GetEFBCacheTileRect(tile_index);
  const struct gfx_rect native_rect = ConvertEFBRectangle(rect);
  struct gfx_texture* src_texture =
      depth ? ResolveEFBDepthTexture(native_rect) : ResolveEFBColorTexture(native_rect);
  if (GetEFBScale() != 1 || force_intermediate_copy)
  {
    // Downsample from internal resolution to 1x.
    // TODO: This won't produce correct results at IRs above 2x. More samples are required.
    // This is the same issue as with EFB copies.
    gfx_begin_utility_drawing();
    gfx_texture_finished_rendering(src_texture);

    const float rcp_src_width = 1.0f / m_efb_framebuffer->width;
    const float rcp_src_height = 1.0f / m_efb_framebuffer->height;
    const float uniforms[4] = {native_rect.left * rcp_src_width, native_rect.top * rcp_src_height,
                               gfx_rect_width(&native_rect) * rcp_src_width,
                               gfx_rect_height(&native_rect) * rcp_src_height};
    g_vertex_manager->UploadUtilityUniforms(uniforms, sizeof(uniforms));

    // Viewport will not be TILE_SIZExTILE_SIZE for the last row of tiles, assuming a tile size of
    // 64, because 528 is not evenly divisible by 64.
    gfx_set_and_discard_framebuffer(data.framebuffer);
    gfx_set_viewport_and_scissor(
        gfx_rect_make(0, 0, gfx_rect_width(&rect), gfx_rect_height(&rect)));
    gfx_set_pipeline(data.copy_pipeline);
    gfx_set_texture(0, src_texture);
    gfx_set_sampler_state(0, depth ? sampler_state_point() : sampler_state_linear());
    gfx_draw(0, 3);

    // Copy from EFB or copy texture to staging texture.
    // No need to call FinishedRendering() here because CopyFromTexture() transitions.
    const struct gfx_rect tile_rect =
        gfx_rect_make(0, 0, gfx_rect_width(&rect), gfx_rect_height(&rect));
    gfx_staging_copy_from_texture(data.readback_texture, data.texture, &tile_rect, 0, 0, &rect);

    gfx_end_utility_drawing();
  }
  else
  {
    gfx_staging_copy_from_texture(data.readback_texture, src_texture, &rect, 0, 0, &rect);
  }

  // Wait until the copy is complete.
  if (!async)
  {
    gfx_staging_flush(data.readback_texture);
    data.needs_flush = false;
  }
  else
  {
    data.needs_flush = true;
  }
  data.has_active_tiles = true;
  data.out_of_date = false;
  data.tiles[tile_index].present = true;
}

void FramebufferManager::ClearEFB(const struct gfx_rect& rc, bool color_enable, bool alpha_enable,
                                  bool z_enable, u32 color, u32 z, PixelFormat pixel_format)
{
  FlushEFBPokes();
  FlagPeekCacheAsOutOfDate();

  // Native -> EFB coordinates
  struct gfx_rect target_rc = ConvertEFBRectangle(rc);
  target_rc = gfx_framebuffer_rect_native(&target_rc, m_efb_framebuffer->height);
  gfx_rect_clamp(&target_rc, 0, 0, m_efb_framebuffer->width, m_efb_framebuffer->height);

  // Determine whether the EFB has an alpha channel. If it doesn't, we can clear the alpha
  // channel to 0xFF.
  // On backends that don't allow masking Alpha clears, this allows us to use the fast path
  // almost all the time
  if (pixel_format == PIXEL_FORMAT_RGB565_Z16 || pixel_format == PIXEL_FORMAT_RGB8_Z24 ||
      pixel_format == PIXEL_FORMAT_Z24)
  {
    // Force alpha writes, and clear the alpha channel.
    alpha_enable = true;
    color &= 0x00FFFFFF;
  }

  gfx_clear_region(&target_rc, color_enable, alpha_enable, z_enable, color, z);
}

bool FramebufferManager::CompileClearPipelines()
{
  struct gfx_shader* const vertex_shader = gfx_create_shader_from_build(
      GFX_STAGE_VERTEX, fb_clear_vertex_build, nullptr, "Clear vertex shader");
  if (!vertex_shader)
    return false;

  struct gfx_pipeline_config config;
  config.vertex_format = nullptr;
  config.vertex_shader = vertex_shader;
  config.geometry_shader = IsEFBStereo() ? g_shader_cache->GetColorGeometryShader() : nullptr;
  config.pixel_shader = g_shader_cache->GetColorPixelShader();
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_always_write().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = GetEFBFramebufferState().hex;
  config.usage = GFX_PIPELINE_UTILITY;

  BlendingState blending_state = blending_state_no_blend();
  DepthState depth_state = depth_state_always_write();
  for (u32 color_enable = 0; color_enable < 2; color_enable++)
  {
    blending_state.color_update = color_enable;
    for (u32 alpha_enable = 0; alpha_enable < 2; alpha_enable++)
    {
      blending_state.alpha_update = alpha_enable;
      config.blending = blending_state.hex;
      for (u32 depth_enable = 0; depth_enable < 2; depth_enable++)
      {
        depth_state.test_enable = depth_enable;
        depth_state.update_enable = depth_enable;
        config.depth = depth_state.hex;

        m_clear_pipelines[color_enable][alpha_enable][depth_enable] =
            gfx_create_pipeline(&config, nullptr, 0);
        if (!m_clear_pipelines[color_enable][alpha_enable][depth_enable])
        {
          gfx_shader_delete(vertex_shader);
          return false;
        }
      }
    }
  }

  gfx_shader_delete(vertex_shader);
  return true;
}

void FramebufferManager::DestroyClearPipelines()
{
  for (u32 color_enable = 0; color_enable < 2; color_enable++)
  {
    for (u32 alpha_enable = 0; alpha_enable < 2; alpha_enable++)
    {
      for (u32 depth_enable = 0; depth_enable < 2; depth_enable++)
      {
        gfx_pipeline_delete(m_clear_pipelines[color_enable][alpha_enable][depth_enable]);
        m_clear_pipelines[color_enable][alpha_enable][depth_enable] = nullptr;
      }
    }
  }
}

struct gfx_pipeline* FramebufferManager::GetClearPipeline(bool colorEnable, bool alphaEnable,
                                                          bool zEnable) const
{
  return m_clear_pipelines[colorEnable][alphaEnable][zEnable];
}

void FramebufferManager::PokeEFBColor(u32 x, u32 y, u32 color)
{
  // Flush if we exceeded the number of vertices per batch.
  if ((m_num_color_poke_vertices + 6) > MAX_POKE_VERTICES)
    FlushEFBPokes();

  CreatePokeVertices(&m_color_poke_vertices, &m_num_color_poke_vertices, x, y, 0.0f, color);

  // See comment above for reasoning for lower-left coordinates.
  if (g_backend_info.bUsesLowerLeftOrigin)
    y = EFB_HEIGHT - 1 - y;

  // Update the peek cache if it's valid, since we know the color of the pixel now.
  u32 tile_index;
  if (IsEFBCacheTilePresent(false, x, y, &tile_index))
    gfx_staging_write_texel(m_efb_color_cache.readback_texture, x, y, &color);
}

void FramebufferManager::PokeEFBDepth(u32 x, u32 y, float depth)
{
  // Flush if we exceeded the number of vertices per batch.
  if ((m_num_depth_poke_vertices + 6) > MAX_POKE_VERTICES)
    FlushEFBPokes();

  CreatePokeVertices(&m_depth_poke_vertices, &m_num_depth_poke_vertices, x, y, depth, 0);

  // See comment above for reasoning for lower-left coordinates.
  if (g_backend_info.bUsesLowerLeftOrigin)
    y = EFB_HEIGHT - 1 - y;

  // Update the peek cache if it's valid, since we know the color of the pixel now.
  u32 tile_index;
  if (IsEFBCacheTilePresent(true, x, y, &tile_index))
    gfx_staging_write_texel(m_efb_depth_cache.readback_texture, x, y, &depth);
}

void FramebufferManager::CreatePokeVertices(EFBPokeVertex** list, size_t* count, u32 x, u32 y,
                                            float z, u32 color)
{
  EFBPokeVertex* out;
  /* the batch's room, taken when the game first pokes */
  if (!*list)
  {
    *list = static_cast<EFBPokeVertex*>(malloc(MAX_POKE_VERTICES * sizeof(EFBPokeVertex)));
    if (!*list)
      return;
  }
  out = *list + *count;
  const float cs_pixel_width = 1.0f / EFB_WIDTH * 2.0f;
  const float cs_pixel_height = 1.0f / EFB_HEIGHT * 2.0f;
  if (g_backend_info.bSupportsLargePoints)
  {
    // GPU will expand the point to a quad.
    const float cs_x = (static_cast<float>(x) + 0.5f) * cs_pixel_width - 1.0f;
    const float cs_y = 1.0f - (static_cast<float>(y) + 0.5f) * cs_pixel_height;
    const float point_size = static_cast<float>(GetEFBScale());
    out[0] = {{cs_x, cs_y, z, point_size}, color};
    *count += 1;
    return;
  }

  // Generate quad from the single point (clip-space coordinates).
  const float x1 = static_cast<float>(x) * cs_pixel_width - 1.0f;
  const float y1 = 1.0f - static_cast<float>(y) * cs_pixel_height;
  const float x2 = x1 + cs_pixel_width;
  const float y2 = y1 - cs_pixel_height;
  out[0] = {{x1, y1, z, 1.0f}, color};
  out[1] = {{x2, y1, z, 1.0f}, color};
  out[2] = {{x1, y2, z, 1.0f}, color};
  out[3] = {{x1, y2, z, 1.0f}, color};
  out[4] = {{x2, y1, z, 1.0f}, color};
  out[5] = {{x2, y2, z, 1.0f}, color};
  *count += 6;
}

void FramebufferManager::FlushEFBPokes()
{
  if (m_num_color_poke_vertices)
  {
    DrawPokeVertices(m_color_poke_vertices, static_cast<u32>(m_num_color_poke_vertices),
                     m_color_poke_pipeline);
    m_num_color_poke_vertices = 0;
  }

  if (m_num_depth_poke_vertices)
  {
    DrawPokeVertices(m_depth_poke_vertices, static_cast<u32>(m_num_depth_poke_vertices),
                     m_depth_poke_pipeline);
    m_num_depth_poke_vertices = 0;
  }
}

void FramebufferManager::DrawPokeVertices(const EFBPokeVertex* vertices, u32 vertex_count,
                                          const struct gfx_pipeline* pipeline)
{
  // Copy to vertex buffer.
  gfx_begin_utility_drawing();
  u32 base_vertex, base_index;
  g_vertex_manager->UploadUtilityVertices(vertices, sizeof(EFBPokeVertex),
                                          static_cast<u32>(vertex_count), nullptr, 0, &base_vertex,
                                          &base_index);

  // Now we can draw.
  gfx_set_viewport_and_scissor(gfx_framebuffer_rect(m_efb_framebuffer));
  gfx_set_pipeline(pipeline);
  gfx_draw(base_vertex, vertex_count);
  gfx_end_utility_drawing();
}

bool FramebufferManager::CompilePokePipelines()
{
  struct gfx_vertex_decl vtx_decl = {};
  vtx_decl.position.enable = true;
  vtx_decl.position.type = COMPONENT_FORMAT_FLOAT;
  vtx_decl.position.components = 4;
  vtx_decl.position.integer = false;
  vtx_decl.position.offset = offsetof(EFBPokeVertex, position);
  vtx_decl.colors[0].enable = true;
  vtx_decl.colors[0].type = COMPONENT_FORMAT_UBYTE;
  vtx_decl.colors[0].components = 4;
  vtx_decl.colors[0].integer = false;
  vtx_decl.colors[0].offset = offsetof(EFBPokeVertex, color);
  vtx_decl.stride = sizeof(EFBPokeVertex);

  m_poke_vertex_format = gfx_create_vertex_format(&vtx_decl);
  if (!m_poke_vertex_format)
    return false;

  struct gfx_shader* const poke_vertex_shader = gfx_create_shader_from_build(
      GFX_STAGE_VERTEX, fb_efb_poke_vertex_build, nullptr, "EFB poke vertex shader");
  if (!poke_vertex_shader)
    return false;

  struct gfx_pipeline_config config = {};
  config.vertex_format = m_poke_vertex_format;
  config.vertex_shader = poke_vertex_shader;
  config.geometry_shader = IsEFBStereo() ? g_shader_cache->GetColorGeometryShader() : nullptr;
  config.pixel_shader = g_shader_cache->GetColorPixelShader();
  config.rasterization =
      rasterization_state_no_cull(g_backend_info.bSupportsLargePoints ? PRIMITIVE_TYPE_POINTS :
                                                                        PRIMITIVE_TYPE_TRIANGLES)
          .hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = GetEFBFramebufferState().hex;
  config.usage = GFX_PIPELINE_UTILITY;
  m_color_poke_pipeline = gfx_create_pipeline(&config, nullptr, 0);

  // Turn off color writes, depth writes on for depth pokes.
  config.depth = depth_state_always_write().hex;
  config.blending = blending_state_no_color_write().hex;
  if (m_color_poke_pipeline)
    m_depth_poke_pipeline = gfx_create_pipeline(&config, nullptr, 0);
  gfx_shader_delete(poke_vertex_shader);
  return m_color_poke_pipeline && m_depth_poke_pipeline;
}

void FramebufferManager::DestroyPokePipelines()
{
  gfx_pipeline_delete(m_depth_poke_pipeline);
  m_depth_poke_pipeline = nullptr;
  gfx_pipeline_delete(m_color_poke_pipeline);
  m_color_poke_pipeline = nullptr;
  gfx_vertex_format_delete(m_poke_vertex_format);
  m_poke_vertex_format = nullptr;
}

void FramebufferManager::DoState(pointer_wrap_t* p)
{
  FlushEFBPokes();
  POINTER_WRAP_DO(p, m_prev_efb_format);

  bool save_efb_state = config_get_bool(&GFX_SAVE_TEXTURE_CACHE_TO_STATE);
  pointer_wrap_do_bool(p, &save_efb_state);
  if (!save_efb_state)
    return;

  if (p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_MEASURE)
    DoSaveState(p);
  else
    DoLoadState(p);
}

void FramebufferManager::DoSaveState(pointer_wrap_t* p)
{
  // For multisampling, we need to resolve first before we can save.
  // This won't be bit-exact when loading, which could cause interesting rendering side-effects for
  // a frame. But whatever, MSAA doesn't exactly behave that well anyway.
  // Measuring takes the sizes alone, which the resolved textures share with the EFB's: nothing is
  // drawn for it.
  struct gfx_texture* color_texture =
      p->mode == POINTER_WRAP_MEASURE ?
          m_efb_color_texture :
          ResolveEFBColorTexture(gfx_texture_config_rect(&m_efb_color_texture->config, 0));
  struct gfx_texture* depth_texture =
      p->mode == POINTER_WRAP_MEASURE ?
          m_efb_depth_texture :
          ResolveEFBDepthTexture(gfx_texture_config_rect(&m_efb_depth_texture->config, 0), true);

  // We don't want to save these as rendertarget textures, just the data itself when deserializing.
  const struct gfx_texture_config color_texture_config = gfx_texture_config_make(
      color_texture->config.width, color_texture->config.height, color_texture->config.levels,
      color_texture->config.layers, 1, GetEFBColorFormat(), 0, GFX_TEXTYPE_2D_ARRAY);
  g_texture_cache->SerializeTexture(color_texture, color_texture_config, p);

  const struct gfx_texture_config depth_texture_config = gfx_texture_config_make(
      depth_texture->config.width, depth_texture->config.height, depth_texture->config.levels,
      depth_texture->config.layers, 1, GetEFBDepthCopyFormat(), 0, GFX_TEXTYPE_2D_ARRAY);
  g_texture_cache->SerializeTexture(depth_texture, depth_texture_config, p);
}

/* the textures a savestate brought, once drawn: the backend keeps them until the GPU is done */
static void FreeDeserialized(const TextureCacheBase::TexPoolEntry& tex)
{
  gfx_framebuffer_delete(tex.framebuffer);
  gfx_texture_delete(tex.texture);
}

void FramebufferManager::DoLoadState(pointer_wrap_t* p)
{
  // Invalidate any peek cache tiles.
  InvalidatePeekCache(true);

  // Deserialize the color and depth textures. This could fail.
  const TextureCacheBase::TexPoolEntry color_tex = g_texture_cache->DeserializeTexture(p);
  const TextureCacheBase::TexPoolEntry depth_tex = g_texture_cache->DeserializeTexture(p);

  // If the stereo mode is different in the save state, throw it away.
  if (!color_tex.texture || !depth_tex.texture ||
      color_tex.texture->config.layers != m_efb_color_texture->config.layers)
  {
    WARN_LOG(VIDEO, "Failed to deserialize EFB contents. Clearing instead.");
    gfx_set_and_clear_framebuffer(m_efb_framebuffer, nullptr,
                                  g_backend_info.bSupportsReversedDepthRange ? 1.0f : 0.0f);
    FreeDeserialized(color_tex);
    FreeDeserialized(depth_tex);
    return;
  }

  // Size differences are okay here, since the linear filtering will downscale/upscale it.
  // Depth buffer is always point sampled, since we don't want to interpolate depth values.
  const bool rescale = color_tex.texture->config.width != m_efb_color_texture->config.width ||
                       color_tex.texture->config.height != m_efb_color_texture->config.height;

  // Draw the deserialized textures over the EFB.
  gfx_begin_utility_drawing();
  gfx_set_and_discard_framebuffer(m_efb_framebuffer);
  gfx_set_viewport_and_scissor(gfx_framebuffer_rect(m_efb_framebuffer));
  gfx_set_pipeline(m_efb_restore_pipeline);
  gfx_set_texture(0, color_tex.texture);
  gfx_set_texture(1, depth_tex.texture);
  gfx_set_sampler_state(0, rescale ? sampler_state_linear() : sampler_state_point());
  gfx_set_sampler_state(1, sampler_state_point());
  gfx_draw(0, 3);
  gfx_end_utility_drawing();
  FreeDeserialized(color_tex);
  FreeDeserialized(depth_tex);
}

/* For C (VideoCommon/FramebufferManagerC.h) */
void fbm_bind_efb(void)
{
  g_framebuffer_manager->BindEFBFramebuffer();
}

void fbm_efb_size(uint32_t* width, uint32_t* height)
{
  *width = g_framebuffer_manager->GetEFBWidth();
  *height = g_framebuffer_manager->GetEFBHeight();
}

const struct gfx_pipeline* fbm_clear_pipeline(bool color, bool alpha, bool z)
{
  return g_framebuffer_manager->GetClearPipeline(color, alpha, z);
}
