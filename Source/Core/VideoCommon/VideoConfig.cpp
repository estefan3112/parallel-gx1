// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoConfigC.h"

#include <algorithm>

#include <retro_atomic.h>

#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"

#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/System.h"

#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModManager.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/XFMemory.h"

VideoConfig g_Config;
VideoConfig g_ActiveConfig;
BackendInfo g_backend_info;
static size_t s_config_changed_callback_id = COMMON_CONFIG_NO_CALLBACK;
static event_hook_t s_check_config_event;
// The settings changed while the game runs: the video side takes them after its next frame.
static retro_atomic_int_t s_config_refresh_wanted;

void UpdateActiveConfig()
{
  g_ActiveConfig = g_Config;
}

void VideoConfig::Refresh()
{
  if (s_config_changed_callback_id == COMMON_CONFIG_NO_CALLBACK)
  {
    // The video side owns the settings while the game runs: it reads them and corrects them
    // itself after a frame, so they never change under it.
    const auto config_changed_callback = [](void*) {
      if (Core::IsRunning(Core::System::GetInstance()))
      {
        retro_atomic_store_release_int(&s_config_refresh_wanted, 1);
        return;
      }

      g_Config.Refresh();
      g_Config.VerifyValidity();
    };

    s_config_changed_callback_id =
        CPUThreadConfigCallback::AddConfigChangedCallback(config_changed_callback, nullptr);
  }

  iAdapter = config_get_int(&Config::GFX_ADAPTER);
  iManuallyUploadBuffers =
      static_cast<TriState>(config_get_int(&Config::GFX_MTL_MANUALLY_UPLOAD_BUFFERS));
  iUsePresentDrawable =
      static_cast<TriState>(config_get_int(&Config::GFX_MTL_USE_PRESENT_DRAWABLE));

  bWidescreenHack = config_get_bool(&Config::GFX_WIDESCREEN_HACK);
  aspect_mode = static_cast<AspectMode>(config_get_int(&Config::GFX_ASPECT_RATIO));
  custom_aspect_width = config_get_int(&Config::GFX_CUSTOM_ASPECT_RATIO_WIDTH);
  custom_aspect_height = config_get_int(&Config::GFX_CUSTOM_ASPECT_RATIO_HEIGHT);
  suggested_aspect_mode =
      static_cast<AspectMode>(config_get_int(&Config::GFX_SUGGESTED_ASPECT_RATIO));
  widescreen_heuristic_transition_threshold =
      config_get_uint(&Config::GFX_WIDESCREEN_HEURISTIC_TRANSITION_THRESHOLD);
  widescreen_heuristic_aspect_ratio_slop =
      config_get_float(&Config::GFX_WIDESCREEN_HEURISTIC_ASPECT_RATIO_SLOP);
  widescreen_heuristic_standard_ratio =
      config_get_float(&Config::GFX_WIDESCREEN_HEURISTIC_STANDARD_RATIO);
  widescreen_heuristic_widescreen_ratio =
      config_get_float(&Config::GFX_WIDESCREEN_HEURISTIC_WIDESCREEN_RATIO);
  bCropToAspectRatio = config_get_bool(&Config::GFX_CROP_TO_ASPECT_RATIO);
  bCropCustom = config_get_bool(&Config::GFX_CROP_CUSTOM);
  iCropCustomLeft = config_get_int(&Config::GFX_CROP_CUSTOM_LEFT);
  iCropCustomTop = config_get_int(&Config::GFX_CROP_CUSTOM_TOP);
  iCropCustomRight = config_get_int(&Config::GFX_CROP_CUSTOM_RIGHT);
  iCropCustomBottom = config_get_int(&Config::GFX_CROP_CUSTOM_BOTTOM);
  iSafeTextureCache_ColorSamples = config_get_int(&Config::GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES);
  bDumpTextures = config_get_bool(&Config::GFX_DUMP_TEXTURES);
  bDumpMipmapTextures = config_get_bool(&Config::GFX_DUMP_MIP_TEXTURES);
  bDumpBaseTextures = config_get_bool(&Config::GFX_DUMP_BASE_TEXTURES);
  bHiresTextures = config_get_bool(&Config::GFX_HIRES_TEXTURES);
  bCacheHiresTextures = config_get_bool(&Config::GFX_CACHE_HIRES_TEXTURES);
  bDumpEFBTarget = config_get_bool(&Config::GFX_DUMP_EFB_TARGET);
  bDumpXFBTarget = config_get_bool(&Config::GFX_DUMP_XFB_TARGET);
  bEnableGPUTextureDecoding = config_get_bool(&Config::GFX_ENABLE_GPU_TEXTURE_DECODING);
  bPreferVSForLinePointExpansion = config_get_bool(&Config::GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION);
  bEnablePixelLighting = config_get_bool(&Config::GFX_ENABLE_PIXEL_LIGHTING);
  bFastDepthCalc = config_get_bool(&Config::GFX_FAST_DEPTH_CALC);
  iMultisamples = config_get_uint(&Config::GFX_MSAA);
  bSSAA = config_get_bool(&Config::GFX_SSAA);
  iEFBScale = config_get_int(&Config::GFX_EFB_SCALE);
  bTexFmtOverlayEnable = config_get_bool(&Config::GFX_TEXFMT_OVERLAY_ENABLE);
  bTexFmtOverlayCenter = config_get_bool(&Config::GFX_TEXFMT_OVERLAY_CENTER);
  bWireFrame = config_get_bool(&Config::GFX_ENABLE_WIREFRAME);
  bBorderlessFullscreen = config_get_bool(&Config::GFX_BORDERLESS_FULLSCREEN);
  bEnableValidationLayer = config_get_bool(&Config::GFX_ENABLE_VALIDATION_LAYER);
  bBackendMultithreading = config_get_bool(&Config::GFX_BACKEND_MULTITHREADING);
  iCommandBufferExecuteInterval = config_get_int(&Config::GFX_COMMAND_BUFFER_EXECUTE_INTERVAL);
  bShaderCache = config_get_bool(&Config::GFX_SHADER_CACHE);
  bWaitForShadersBeforeStarting = config_get_bool(&Config::GFX_WAIT_FOR_SHADERS_BEFORE_STARTING);
  iShaderCompilationMode =
      static_cast<ShaderCompilationMode>(config_get_int(&Config::GFX_SHADER_COMPILATION_MODE));
  iShaderCompilerThreads = config_get_int(&Config::GFX_SHADER_COMPILER_THREADS);
  iShaderPrecompilerThreads = config_get_int(&Config::GFX_SHADER_PRECOMPILER_THREADS);
  bCPUCull = config_get_bool(&Config::GFX_CPU_CULL);

  texture_filtering_mode = static_cast<TextureFilteringMode>(
      config_get_int(&Config::GFX_ENHANCE_FORCE_TEXTURE_FILTERING));
  iMaxAnisotropy =
      static_cast<AnisotropicFilteringMode>(config_get_int(&Config::GFX_ENHANCE_MAX_ANISOTROPY));
  bForceTrueColor = config_get_bool(&Config::GFX_ENHANCE_FORCE_TRUE_COLOR);
  bDisableCopyFilter = config_get_bool(&Config::GFX_ENHANCE_DISABLE_COPY_FILTER);
  bArbitraryMipmapDetection = config_get_bool(&Config::GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION);
  fArbitraryMipmapDetectionThreshold =
      config_get_float(&Config::GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION_THRESHOLD);
  bHDR = config_get_bool(&Config::GFX_ENHANCE_HDR_OUTPUT);

  color_correction.bCorrectColorSpace = config_get_bool(&Config::GFX_CC_CORRECT_COLOR_SPACE);
  color_correction.game_color_space =
      static_cast<ColorCorrectionRegion>(config_get_int(&Config::GFX_CC_GAME_COLOR_SPACE));
  color_correction.bCorrectGamma = config_get_bool(&Config::GFX_CC_CORRECT_GAMMA);
  color_correction.fGameGamma = config_get_float(&Config::GFX_CC_GAME_GAMMA);
  color_correction.bSDRDisplayGammaSRGB = config_get_bool(&Config::GFX_CC_SDR_DISPLAY_GAMMA_SRGB);
  color_correction.fSDRDisplayCustomGamma =
      config_get_float(&Config::GFX_CC_SDR_DISPLAY_CUSTOM_GAMMA);
  color_correction.fHDRPaperWhiteNits = config_get_float(&Config::GFX_CC_HDR_PAPER_WHITE_NITS);

  stereo_mode = static_cast<StereoMode>(config_get_int(&Config::GFX_STEREO_MODE));
  stereo_per_eye_resolution_full = config_get_bool(&Config::GFX_STEREO_PER_EYE_RESOLUTION_FULL);
  stereo_depth = config_get_float(&Config::GFX_STEREO_DEPTH) *
                 config_get_float(&Config::GFX_STEREO_DEPTH_PERCENTAGE) * 0.00001f;
  stereo_convergence = config_get_float(&Config::GFX_STEREO_CONVERGENCE) *
                       config_get_float(&Config::GFX_STEREO_CONVERGENCE_PERCENTAGE) * 0.01f;
  bStereoSwapEyes = config_get_bool(&Config::GFX_STEREO_SWAP_EYES);
  bStereoEFBMonoDepth = config_get_bool(&Config::GFX_STEREO_EFB_MONO_DEPTH);

  bEFBAccessEnable = config_get_bool(&Config::GFX_HACK_EFB_ACCESS_ENABLE);
  bEFBAccessDeferInvalidation = config_get_bool(&Config::GFX_HACK_EFB_DEFER_INVALIDATION);
  bBBoxEnable = config_get_bool(&Config::GFX_HACK_BBOX_ENABLE);
  bSkipEFBCopyToRam = config_get_bool(&Config::GFX_HACK_SKIP_EFB_COPY_TO_RAM);
  bSkipXFBCopyToRam = config_get_bool(&Config::GFX_HACK_SKIP_XFB_COPY_TO_RAM);
  bDisableCopyToVRAM = config_get_bool(&Config::GFX_HACK_DISABLE_COPY_TO_VRAM);
  bDeferEFBCopies = config_get_bool(&Config::GFX_HACK_DEFER_EFB_COPIES);
  bImmediateXFB = config_get_bool(&Config::GFX_HACK_IMMEDIATE_XFB);
  bSkipPresentingDuplicateXFBs = config_get_bool(&Config::GFX_HACK_SKIP_DUPLICATE_XFBS);
  bCopyEFBScaled = config_get_bool(&Config::GFX_HACK_COPY_EFB_SCALED);
  bEFBEmulateFormatChanges = config_get_bool(&Config::GFX_HACK_EFB_EMULATE_FORMAT_CHANGES);
  bVertexRounding = config_get_bool(&Config::GFX_HACK_VERTEX_ROUNDING);
  iEFBAccessTileSize = config_get_int(&Config::GFX_HACK_EFB_ACCESS_TILE_SIZE);
  iMissingColorValue = config_get_uint(&Config::GFX_HACK_MISSING_COLOR_VALUE);
  bFastTextureSampling = config_get_bool(&Config::GFX_HACK_FAST_TEXTURE_SAMPLING);
#ifdef __APPLE__
  bNoMipmapping = config_get_bool(&Config::GFX_HACK_NO_MIPMAPPING);
#endif

  bPerfQueriesEnable = config_get_bool(&Config::GFX_PERF_QUERIES_ENABLE);

  bGraphicMods = config_get_bool(&Config::GFX_MODS_ENABLE);

  vertex_loader_type =
      static_cast<VertexLoaderType>(config_get_int(&Config::GFX_VERTEX_LOADER_TYPE));
}

void VideoConfig::VerifyValidity()
{
  // TODO: Check iMaxAnisotropy value
  if (iAdapter < 0 || iAdapter > ((int)g_backend_info.Adapters.size() - 1))
    iAdapter = 0;

  if (iMultisamples < 1 || !(g_backend_info.AAModes & AAModeBit(iMultisamples)))
    iMultisamples = 1;

  if (stereo_mode != StereoMode::Off)
  {
    if (!g_backend_info.bSupportsGeometryShaders)
    {
      Core::DisplayMessage(
          "Stereoscopic 3D isn't supported by your GPU, support for OpenGL 3.2 is required.");
      stereo_mode = StereoMode::Off;
    }
  }
}

static void CheckConfigAfterFrame(void*, void*)
{
  CheckForConfigChanges();
}

void VideoConfig::Init()
{
  event_hook_register(&s_check_config_event, &GetVideoEvents().after_frame_event,
                      CheckConfigAfterFrame, nullptr);
}

void VideoConfig::Shutdown()
{
  event_hook_remove(&s_check_config_event);

  if (s_config_changed_callback_id == COMMON_CONFIG_NO_CALLBACK)
    return;

  CPUThreadConfigCallback::RemoveConfigChangedCallback(s_config_changed_callback_id);
  s_config_changed_callback_id = COMMON_CONFIG_NO_CALLBACK;
}

bool VideoConfig::UsingUberShaders() const
{
  return iShaderCompilationMode == ShaderCompilationMode::SynchronousUberShaders ||
         iShaderCompilationMode == ShaderCompilationMode::AsynchronousUberShaders;
}

static u32 GetNumAutoShaderCompilerThreads()
{
  // Automatic number.
  return static_cast<u32>(std::clamp(cpu_info.num_cores - 3, 1, 4));
}

static u32 GetNumAutoShaderPreCompilerThreads()
{
  // Automatic number. We use clamp(cpus - 2, 1, infty) here.
  // We chose this because we don't want to limit our speed-up
  // and at the same time leave two logical cores for the dolphin UI and the rest of the OS.
  return static_cast<u32>(std::max(cpu_info.num_cores - 2, 1));
}

u32 VideoConfig::GetShaderCompilerThreads() const
{
  if (!g_backend_info.bSupportsBackgroundCompiling)
    return 0;

  if (iShaderCompilerThreads >= 0)
    return static_cast<u32>(iShaderCompilerThreads);
  else
    return GetNumAutoShaderCompilerThreads();
}

u32 VideoConfig::GetShaderPrecompilerThreads() const
{
  /* Nothing waited for before the game starts: the same threads as while
   * it runs. The ubershader pipelines are always waited for. */
  if (!bWaitForShadersBeforeStarting && !UsingUberShaders())
    return GetShaderCompilerThreads();

  if (!g_backend_info.bSupportsBackgroundCompiling)
    return 0;

  if (iShaderPrecompilerThreads >= 0)
    return static_cast<u32>(iShaderPrecompilerThreads);
  else if (!DriverDetails::HasBug(DriverDetails::BUG_BROKEN_MULTITHREADED_SHADER_PRECOMPILATION))
    return GetNumAutoShaderPreCompilerThreads();
  else
    return 1;
}

void CheckForConfigChanges()
{
  if (retro_atomic_load_acquire_int(&s_config_refresh_wanted) &&
      retro_atomic_exchange_int(&s_config_refresh_wanted, 0))
  {
    g_Config.Refresh();
    g_Config.VerifyValidity();
  }

  const ShaderHostConfig old_shader_host_config = ShaderHostConfig::GetCurrent();
  const StereoMode old_stereo = g_ActiveConfig.stereo_mode;
  const u32 old_multisamples = g_ActiveConfig.iMultisamples;
  const auto old_anisotropy = g_ActiveConfig.iMaxAnisotropy;
  const int old_efb_access_tile_size = g_ActiveConfig.iEFBAccessTileSize;
  const auto old_texture_filtering_mode = g_ActiveConfig.texture_filtering_mode;
  const bool old_bbox = g_ActiveConfig.bBBoxEnable;
  const int old_efb_scale = g_ActiveConfig.iEFBScale;
  const bool old_graphics_mods_enabled = g_ActiveConfig.bGraphicMods;
  const AspectMode old_aspect_mode = g_ActiveConfig.aspect_mode;
  const AspectMode old_suggested_aspect_mode = g_ActiveConfig.suggested_aspect_mode;
  const bool old_widescreen_hack = g_ActiveConfig.bWidescreenHack;
  const auto old_hdr = g_ActiveConfig.bHDR;
  const bool old_motion_vectors = g_ActiveConfig.bMotionVectors;

  UpdateActiveConfig();
  g_vertex_manager->OnConfigChange();


  if (g_ActiveConfig.bGraphicMods && !old_graphics_mods_enabled)
    g_graphics_mod_manager->LoadGameMods();

  // Update texture cache settings with any changed options.
  g_texture_cache->OnConfigChanged(g_ActiveConfig);

  // EFB tile cache doesn't need to notify the backend.
  if (old_efb_access_tile_size != g_ActiveConfig.iEFBAccessTileSize)
    g_framebuffer_manager->SetEFBCacheTileSize(std::max(g_ActiveConfig.iEFBAccessTileSize, 0));

  // Determine which (if any) settings have changed.
  ShaderHostConfig new_host_config = ShaderHostConfig::GetCurrent();
  u32 changed_bits = 0;
  if (old_shader_host_config.bits != new_host_config.bits)
    changed_bits |= CONFIG_CHANGE_BIT_HOST_CONFIG;
  if (old_stereo != g_ActiveConfig.stereo_mode)
    changed_bits |= CONFIG_CHANGE_BIT_STEREO_MODE;
  if (old_multisamples != g_ActiveConfig.iMultisamples)
    changed_bits |= CONFIG_CHANGE_BIT_MULTISAMPLES;
  if (old_anisotropy != g_ActiveConfig.iMaxAnisotropy)
    changed_bits |= CONFIG_CHANGE_BIT_ANISOTROPY;
  if (old_texture_filtering_mode != g_ActiveConfig.texture_filtering_mode)
    changed_bits |= CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING;
  if (old_bbox != g_ActiveConfig.bBBoxEnable)
    changed_bits |= CONFIG_CHANGE_BIT_BBOX;
  if (old_efb_scale != g_ActiveConfig.iEFBScale)
    changed_bits |= CONFIG_CHANGE_BIT_TARGET_SIZE;
  // the EFB gains or loses its motion vector target: made again before its pipelines are
  if (old_motion_vectors != g_ActiveConfig.bMotionVectors)
    changed_bits |= CONFIG_CHANGE_BIT_TARGET_SIZE;
  if (old_aspect_mode != g_ActiveConfig.aspect_mode)
    changed_bits |= CONFIG_CHANGE_BIT_ASPECT_RATIO;
  if (old_suggested_aspect_mode != g_ActiveConfig.suggested_aspect_mode)
    changed_bits |= CONFIG_CHANGE_BIT_ASPECT_RATIO;
  if (old_widescreen_hack != g_ActiveConfig.bWidescreenHack)
    changed_bits |= CONFIG_CHANGE_BIT_ASPECT_RATIO;
  if (old_hdr != g_ActiveConfig.bHDR)
    changed_bits |= CONFIG_CHANGE_BIT_HDR;

  // No changes?
  if (changed_bits == 0)
    return;

  float old_scale = g_framebuffer_manager->GetEFBScale();

  // What the compiler workers have in hand is made with the shaders and framebuffers it was
  // queued for: done before either changes under it
  if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
    g_shader_cache->WaitForAsyncCompiler();

  // Framebuffer changed?
  if (changed_bits & (CONFIG_CHANGE_BIT_MULTISAMPLES | CONFIG_CHANGE_BIT_STEREO_MODE |
                      CONFIG_CHANGE_BIT_TARGET_SIZE | CONFIG_CHANGE_BIT_HDR))
  {
    g_framebuffer_manager->RecreateEFBFramebuffer(g_ActiveConfig.iEFBScale);
  }

  if (old_scale != g_framebuffer_manager->GetEFBScale())
  {
    auto& system = Core::System::GetInstance();
    auto& pixel_shader_manager = system.GetPixelShaderManager();
    psm_redo(&pixel_shader_manager);
  }

  // Reload shaders if host config has changed.
  if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
  {
    Core::DisplayMessage("Video config changed, reloading shaders.");
    g_gfx->WaitForGPUIdle();
    g_vertex_manager->InvalidatePipelineObject();
    g_shader_cache->SetHostConfig(new_host_config);
    g_shader_cache->Reload();
    g_framebuffer_manager->RecompileShaders();
  }

  // Viewport and scissor rect have to be reset since they will be scaled differently.
  if (changed_bits & CONFIG_CHANGE_BIT_TARGET_SIZE)
  {
    BPFunctions::SetScissorAndViewport(g_framebuffer_manager, bpmem.scissorTL,
                                       bpmem.scissorBR, bpmem.scissorOffset, xfmem.viewport);
  }

  // Notify all listeners
  hookable_event_trigger(&GetVideoEvents().config_changed_event, &changed_bits);

  // TODO: Move everything else to the ConfigChanged event
}

static_assert(static_cast<int>(AspectMode::Stretch) == VIDEO_ASPECT_STRETCH);
static_assert(static_cast<int>(StereoMode::Off) == VIDEO_STEREO_OFF);
static_assert(static_cast<int>(StereoMode::SideBySide) == VIDEO_STEREO_SIDE_BY_SIDE);

bool video_config_active_side_by_side(void)
{
  return g_ActiveConfig.stereo_mode == StereoMode::SideBySide;
}
