/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VideoConfig.h"

#include <string.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/CPUDetect.h"
#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GraphicsMods.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoEvents.h"

/* The scale of what is drawn wide and high counts for the first frame */
video_config_t g_Config = {1.0f, 1.0f, 1, 1, TRI_STATE_AUTO, TRI_STATE_AUTO, true};
video_config_t g_ActiveConfig = {1.0f, 1.0f, 1, 1, TRI_STATE_AUTO, TRI_STATE_AUTO, true};
backend_info_t g_backend_info = {API_TYPE_NOTHING, 16384, true};

static size_t s_callback_id = COMMON_CONFIG_NO_CALLBACK;
/* The settings changed while the game runs: the video side takes them after its next frame. */
static retro_atomic_int_t s_refresh_wanted;
static event_hook_t s_after_frame_hook;
/* What the upscaler wants, and what of it g_Config has */
static retro_atomic_int_t s_upscaler_scale;
static int s_upscaler_scale_taken;
/* VIDEO_CPU_* */
static retro_atomic_int_t s_cpu_settings;

/* The settings, and what the upscaler wants instead */
static void refresh(void)
{
   const int scale = retro_atomic_load_relaxed_int(&s_upscaler_scale);
   video_config_refresh(&g_Config);
   video_config_verify_validity(&g_Config);
   g_Config.bMotionVectors = scale > 0;
   if (scale > 0)
   {
      g_Config.iMultisamples = 1;
      g_Config.iEFBScale     = scale;
   }
   s_upscaler_scale_taken = scale;
}

void video_config_set_upscaler_scale(int scale)
{
   retro_atomic_store_relaxed_int(&s_upscaler_scale, scale);
}

static void video_config_changed(void *user)
{
   (void)user;
   /* The video side owns the settings while the game runs: it reads them and corrects them itself
    * after a frame, so they never change under it. */
   if (core_is_running(core_system_instance()))
   {
      retro_atomic_store_release_int(&s_refresh_wanted, 1);
      return;
   }
   refresh();
}

static void take_changes(void)
{
   const bool is_wanted = retro_atomic_load_acquire_int(&s_refresh_wanted)
      && retro_atomic_exchange_int(&s_refresh_wanted, 0);
   if (is_wanted || retro_atomic_load_relaxed_int(&s_upscaler_scale) != s_upscaler_scale_taken)
      refresh();
}

void video_config_refresh(video_config_t *config)
{
   if (s_callback_id == COMMON_CONFIG_NO_CALLBACK)
      s_callback_id = cpu_config_add_callback(video_config_changed, NULL);

   config->iAdapter = config_get_int(&GFX_ADAPTER);
   config->iManuallyUploadBuffers = (tri_state_t)config_get_int(&GFX_MTL_MANUALLY_UPLOAD_BUFFERS);
   config->iUsePresentDrawable = (tri_state_t)config_get_int(&GFX_MTL_USE_PRESENT_DRAWABLE);

   config->bWidescreenHack = config_get_bool(&GFX_WIDESCREEN_HACK);
   config->aspect_mode = (aspect_mode_t)config_get_int(&GFX_ASPECT_RATIO);
   config->custom_aspect_width = config_get_int(&GFX_CUSTOM_ASPECT_RATIO_WIDTH);
   config->custom_aspect_height = config_get_int(&GFX_CUSTOM_ASPECT_RATIO_HEIGHT);
   config->suggested_aspect_mode = (aspect_mode_t)config_get_int(&GFX_SUGGESTED_ASPECT_RATIO);
   config->widescreen_heuristic_transition_threshold =
         config_get_uint(&GFX_WIDESCREEN_HEURISTIC_TRANSITION_THRESHOLD);
   config->widescreen_heuristic_aspect_ratio_slop =
         config_get_float(&GFX_WIDESCREEN_HEURISTIC_ASPECT_RATIO_SLOP);
   config->widescreen_heuristic_standard_ratio =
         config_get_float(&GFX_WIDESCREEN_HEURISTIC_STANDARD_RATIO);
   config->widescreen_heuristic_widescreen_ratio =
         config_get_float(&GFX_WIDESCREEN_HEURISTIC_WIDESCREEN_RATIO);
   config->bCropToAspectRatio = config_get_bool(&GFX_CROP_TO_ASPECT_RATIO);
   config->bCropCustom = config_get_bool(&GFX_CROP_CUSTOM);
   config->iCropCustomLeft = config_get_int(&GFX_CROP_CUSTOM_LEFT);
   config->iCropCustomTop = config_get_int(&GFX_CROP_CUSTOM_TOP);
   config->iCropCustomRight = config_get_int(&GFX_CROP_CUSTOM_RIGHT);
   config->iCropCustomBottom = config_get_int(&GFX_CROP_CUSTOM_BOTTOM);
   config->iSafeTextureCache_ColorSamples = config_get_int(&GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES);
   config->bDumpTextures = config_get_bool(&GFX_DUMP_TEXTURES);
   config->bDumpMipmapTextures = config_get_bool(&GFX_DUMP_MIP_TEXTURES);
   config->bDumpBaseTextures = config_get_bool(&GFX_DUMP_BASE_TEXTURES);
   config->bHiresTextures = config_get_bool(&GFX_HIRES_TEXTURES);
   config->bCacheHiresTextures = config_get_bool(&GFX_CACHE_HIRES_TEXTURES);
   config->bDumpEFBTarget = config_get_bool(&GFX_DUMP_EFB_TARGET);
   config->bDumpXFBTarget = config_get_bool(&GFX_DUMP_XFB_TARGET);
   config->bEnableGPUTextureDecoding = config_get_bool(&GFX_ENABLE_GPU_TEXTURE_DECODING);
   config->bPreferVSForLinePointExpansion =
         config_get_bool(&GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION);
   config->bEnablePixelLighting = config_get_bool(&GFX_ENABLE_PIXEL_LIGHTING);
   config->bFastDepthCalc = config_get_bool(&GFX_FAST_DEPTH_CALC);
   config->iMultisamples = config_get_uint(&GFX_MSAA);
   config->bSSAA = config_get_bool(&GFX_SSAA);
   config->iEFBScale = config_get_int(&GFX_EFB_SCALE);
   config->bTexFmtOverlayEnable = config_get_bool(&GFX_TEXFMT_OVERLAY_ENABLE);
   config->bTexFmtOverlayCenter = config_get_bool(&GFX_TEXFMT_OVERLAY_CENTER);
   config->bWireFrame = config_get_bool(&GFX_ENABLE_WIREFRAME);
   config->bBorderlessFullscreen = config_get_bool(&GFX_BORDERLESS_FULLSCREEN);
   config->bEnableValidationLayer = config_get_bool(&GFX_ENABLE_VALIDATION_LAYER);
   config->bBackendMultithreading = config_get_bool(&GFX_BACKEND_MULTITHREADING);
   config->iCommandBufferExecuteInterval = config_get_int(&GFX_COMMAND_BUFFER_EXECUTE_INTERVAL);
   config->bShaderCache = config_get_bool(&GFX_SHADER_CACHE);
   config->bWaitForShadersBeforeStarting = config_get_bool(&GFX_WAIT_FOR_SHADERS_BEFORE_STARTING);
   config->iShaderCompilationMode =
         (shader_compilation_mode_t)config_get_int(&GFX_SHADER_COMPILATION_MODE);
   config->iShaderCompilerThreads = config_get_int(&GFX_SHADER_COMPILER_THREADS);
   config->iShaderPrecompilerThreads = config_get_int(&GFX_SHADER_PRECOMPILER_THREADS);
   config->bCPUCull = config_get_bool(&GFX_CPU_CULL);

   config->texture_filtering_mode =
         (texture_filtering_mode_t)config_get_int(&GFX_ENHANCE_FORCE_TEXTURE_FILTERING);
   config->iMaxAnisotropy =
         (anisotropic_filtering_mode_t)config_get_int(&GFX_ENHANCE_MAX_ANISOTROPY);
   config->bForceTrueColor = config_get_bool(&GFX_ENHANCE_FORCE_TRUE_COLOR);
   config->bDisableCopyFilter = config_get_bool(&GFX_ENHANCE_DISABLE_COPY_FILTER);
   config->bArbitraryMipmapDetection = config_get_bool(&GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION);
   config->fArbitraryMipmapDetectionThreshold =
         config_get_float(&GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION_THRESHOLD);
   config->bHDR = config_get_bool(&GFX_ENHANCE_HDR_OUTPUT);

   config->color_correction.bCorrectColorSpace = config_get_bool(&GFX_CC_CORRECT_COLOR_SPACE);
   config->color_correction.game_color_space =
         (color_correction_region_t)config_get_int(&GFX_CC_GAME_COLOR_SPACE);
   config->color_correction.bCorrectGamma = config_get_bool(&GFX_CC_CORRECT_GAMMA);
   config->color_correction.fGameGamma = config_get_float(&GFX_CC_GAME_GAMMA);
   config->color_correction.bSDRDisplayGammaSRGB = config_get_bool(&GFX_CC_SDR_DISPLAY_GAMMA_SRGB);
   config->color_correction.fSDRDisplayCustomGamma =
         config_get_float(&GFX_CC_SDR_DISPLAY_CUSTOM_GAMMA);
   config->color_correction.fHDRPaperWhiteNits = config_get_float(&GFX_CC_HDR_PAPER_WHITE_NITS);

   config->stereo_mode = (stereo_mode_t)config_get_int(&GFX_STEREO_MODE);
   config->stereo_per_eye_resolution_full = config_get_bool(&GFX_STEREO_PER_EYE_RESOLUTION_FULL);
   config->stereo_depth = config_get_float(&GFX_STEREO_DEPTH)
         * config_get_float(&GFX_STEREO_DEPTH_PERCENTAGE) * 0.00001f;
   config->stereo_convergence = config_get_float(&GFX_STEREO_CONVERGENCE)
         * config_get_float(&GFX_STEREO_CONVERGENCE_PERCENTAGE) * 0.01f;
   config->bStereoSwapEyes = config_get_bool(&GFX_STEREO_SWAP_EYES);
   config->bStereoEFBMonoDepth = config_get_bool(&GFX_STEREO_EFB_MONO_DEPTH);

   config->bEFBAccessEnable = config_get_bool(&GFX_HACK_EFB_ACCESS_ENABLE);
   config->bEFBAccessDeferInvalidation = config_get_bool(&GFX_HACK_EFB_DEFER_INVALIDATION);
   config->bBBoxEnable = config_get_bool(&GFX_HACK_BBOX_ENABLE);
   config->bSkipEFBCopyToRam = config_get_bool(&GFX_HACK_SKIP_EFB_COPY_TO_RAM);
   config->bSkipXFBCopyToRam = config_get_bool(&GFX_HACK_SKIP_XFB_COPY_TO_RAM);
   config->bDisableCopyToVRAM = config_get_bool(&GFX_HACK_DISABLE_COPY_TO_VRAM);
   config->bDeferEFBCopies = config_get_bool(&GFX_HACK_DEFER_EFB_COPIES);
   config->bImmediateXFB = config_get_bool(&GFX_HACK_IMMEDIATE_XFB);
   config->bSkipPresentingDuplicateXFBs = config_get_bool(&GFX_HACK_SKIP_DUPLICATE_XFBS);
   config->bCopyEFBScaled = config_get_bool(&GFX_HACK_COPY_EFB_SCALED);
   config->bEFBEmulateFormatChanges = config_get_bool(&GFX_HACK_EFB_EMULATE_FORMAT_CHANGES);
   config->bVertexRounding = config_get_bool(&GFX_HACK_VERTEX_ROUNDING);
   config->iEFBAccessTileSize = config_get_int(&GFX_HACK_EFB_ACCESS_TILE_SIZE);
   config->iMissingColorValue = config_get_uint(&GFX_HACK_MISSING_COLOR_VALUE);
   config->bFastTextureSampling = config_get_bool(&GFX_HACK_FAST_TEXTURE_SAMPLING);
#ifdef __APPLE__
   config->bNoMipmapping = config_get_bool(&GFX_HACK_NO_MIPMAPPING);
#endif

   config->bPerfQueriesEnable = config_get_bool(&GFX_PERF_QUERIES_ENABLE);

   config->bGraphicMods = config_get_bool(&GFX_MODS_ENABLE);

   config->vertex_loader_type = (vertex_loader_type_t)config_get_int(&GFX_VERTEX_LOADER_TYPE);
}

void video_config_verify_validity(video_config_t *config)
{
   /* TODO: Check iMaxAnisotropy value */
   if (config->iAdapter < 0 || config->iAdapter >= (int)g_backend_info.num_adapters)
      config->iAdapter = 0;

   if (config->iMultisamples < 1
         || !(g_backend_info.AAModes & backend_aa_mode_bit(config->iMultisamples)))
      config->iMultisamples = 1;

   if (config->stereo_mode != STEREO_MODE_OFF && !g_backend_info.bSupportsGeometryShaders)
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Stereoscopic 3D isn't supported by your GPU, support for OpenGL 3.2 is required.");
      config->stereo_mode = STEREO_MODE_OFF;
   }
}

bool video_config_using_uber_shaders(const video_config_t *config)
{
   return config->iShaderCompilationMode == SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS
      || config->iShaderCompilationMode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS;
}

uint32_t video_config_shader_compiler_threads(const video_config_t *config)
{
   int threads = config->iShaderCompilerThreads;
   if (!g_backend_info.bSupportsBackgroundCompiling)
      return 0;
   if (threads < 0)
   {
      threads = cpu_info.num_cores - 3;
      threads = threads < 1 ? 1 : threads > 4 ? 4 : threads;
   }
   return (uint32_t)threads;
}

uint32_t video_config_shader_precompiler_threads(const video_config_t *config)
{
   int threads = config->iShaderPrecompilerThreads;
   /* Nothing waited for before the game starts: the same threads as while it runs. The ubershader
    * pipelines are always waited for. */
   if (!config->bWaitForShadersBeforeStarting && !video_config_using_uber_shaders(config))
      return video_config_shader_compiler_threads(config);

   if (!g_backend_info.bSupportsBackgroundCompiling)
      return 0;
   if (threads < 0)
   {
      if (driver_has_bug(DRIVER_BUG_BROKEN_MULTITHREADED_SHADER_PRECOMPILATION))
         return 1;
      /* All but two, which are for the frontend and the rest of the system */
      threads = cpu_info.num_cores - 2;
      if (threads < 1)
         threads = 1;
   }
   return (uint32_t)threads;
}

bool video_config_active_side_by_side(void)
{
   return g_ActiveConfig.stereo_mode == STEREO_MODE_SIDE_BY_SIDE;
}

void video_config_activate(void)
{
   const video_config_t *const now = &g_Config;
   /* byte for byte, as check_changes compares them */
   memcpy(&g_ActiveConfig, now, sizeof(g_ActiveConfig));
   retro_atomic_store_relaxed_int(&s_cpu_settings,
         (now->bImmediateXFB ? VIDEO_CPU_IMMEDIATE_XFB : 0)
         | (now->bPerfQueriesEnable ? VIDEO_CPU_PERF_QUERIES : 0)
         | (now->bBBoxEnable ? VIDEO_CPU_BBOX : 0)
         | (now->bEFBAccessEnable ? VIDEO_CPU_EFB_ACCESS : 0));
}

bool video_config_cpu_has(int setting)
{
   return (retro_atomic_load_relaxed_int(&s_cpu_settings) & setting) != 0;
}

static u32 changed_bit(bool changed, u32 bit)
{
   return changed ? bit : 0;
}

/* The settings that matter to what was made with those before (CONFIG_CHANGE_BIT_*) */
static u32 changed_bits_since(const video_config_t *old, u32 old_host_bits, u32 host_bits)
{
   const video_config_t *const now = &g_ActiveConfig;
   /* mono depth is in the EFB copies' shaders, which are made again with the others */
   return changed_bit(old_host_bits != host_bits
                     || old->bStereoEFBMonoDepth != now->bStereoEFBMonoDepth,
               CONFIG_CHANGE_BIT_HOST_CONFIG)
         | changed_bit(old->stereo_mode != now->stereo_mode, CONFIG_CHANGE_BIT_STEREO_MODE)
         | changed_bit(old->iMultisamples != now->iMultisamples, CONFIG_CHANGE_BIT_MULTISAMPLES)
         | changed_bit(old->iMaxAnisotropy != now->iMaxAnisotropy, CONFIG_CHANGE_BIT_ANISOTROPY)
         | changed_bit(old->texture_filtering_mode != now->texture_filtering_mode,
               CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING)
         | changed_bit(old->bBBoxEnable != now->bBBoxEnable, CONFIG_CHANGE_BIT_BBOX)
         /* with motion vectors the EFB has another target: made again before its pipelines are */
         | changed_bit(old->iEFBScale != now->iEFBScale
                     || old->bMotionVectors != now->bMotionVectors,
               CONFIG_CHANGE_BIT_TARGET_SIZE)
         | changed_bit(old->aspect_mode != now->aspect_mode
                     || old->suggested_aspect_mode != now->suggested_aspect_mode
                     || old->bWidescreenHack != now->bWidescreenHack,
               CONFIG_CHANGE_BIT_ASPECT_RATIO)
         | changed_bit(old->bHDR != now->bHDR, CONFIG_CHANGE_BIT_HDR);
}

/* After every frame */
static void check_changes(void *user, void *data)
{
   ShaderHostConfig old_host_config, host_config;
   video_config_t old;
   float old_scale;
   u32 changed_bits;

   (void)user;
   (void)data;

   take_changes();
   if (!memcmp(&g_ActiveConfig, &g_Config, sizeof(g_Config)))
      return;
   old_host_config = shader_host_config_current();
   old = g_ActiveConfig;
   video_config_activate();
   vertex_manager_on_config_change();

   if (g_ActiveConfig.bGraphicMods && !old.bGraphicMods)
      graphics_mods_load();
   texture_cache_on_config_changed(&g_ActiveConfig);
   /* the backend need not know */
   if (old.iEFBAccessTileSize != g_ActiveConfig.iEFBAccessTileSize)
      fbm_set_tile_size(MAX(g_ActiveConfig.iEFBAccessTileSize, 0));

   host_config = shader_host_config_current();
   changed_bits = changed_bits_since(&old, old_host_config.bits, host_config.bits);
   if (changed_bits == 0)
      return;
   old_scale = g_fbm.scale;

   /* What the compiler workers have in hand is made with the shaders and framebuffers it was
    * queued for: done before either changes under it */
   if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
      shader_cache_wait();

   if (changed_bits
         & (CONFIG_CHANGE_BIT_MULTISAMPLES | CONFIG_CHANGE_BIT_STEREO_MODE
               | CONFIG_CHANGE_BIT_TARGET_SIZE | CONFIG_CHANGE_BIT_HDR))
      fbm_recreate(g_ActiveConfig.iEFBScale);
   if (old_scale != g_fbm.scale)
      psm_redo(core_system_pixel_shader_manager(core_system_instance()));

   if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
   {
      core_display_message("Video config changed, reloading shaders.");
      gfx_wait_for_gpu_idle();
      vertex_manager_invalidate_pipeline();
      shader_cache_set_host_config(&host_config);
      shader_cache_reload();
      fbm_recompile_shaders();
   }

   /* they scale with the EFB */
   if (changed_bits & CONFIG_CHANGE_BIT_TARGET_SIZE)
      bp_set_scissor_and_viewport();

   hookable_event_trigger(&video_events_get()->config_changed_event, &changed_bits);
}

void video_config_init(void)
{
   event_hook_register(
         &s_after_frame_hook, &video_events_get()->after_frame_event, check_changes, NULL);
}

void video_config_shutdown(void)
{
   event_hook_remove(&s_after_frame_hook);
   if (s_callback_id != COMMON_CONFIG_NO_CALLBACK)
      cpu_config_remove_callback(s_callback_id);
   s_callback_id = COMMON_CONFIG_NO_CALLBACK;
}
