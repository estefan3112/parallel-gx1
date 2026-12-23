// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/GraphicsSettings.h"

#include <string>

#include "VideoCommon/VideoConfig.h"

namespace Config
{
// Configuration Information

// Graphics.Hardware

config_int_t GFX_ADAPTER = CONFIG_SETTING(GFX, "Hardware", "Adapter", 0);

// Graphics.Settings

config_bool_t GFX_WIDESCREEN_HACK = CONFIG_SETTING(GFX, "Settings", "wideScreenHack", false);
config_int_t GFX_ASPECT_RATIO =
    CONFIG_SETTING(GFX, "Settings", "AspectRatio", static_cast<int>(AspectMode::Auto));
config_int_t GFX_CUSTOM_ASPECT_RATIO_WIDTH =
    CONFIG_SETTING(GFX, "Settings", "CustomAspectRatioWidth", 1);
config_int_t GFX_CUSTOM_ASPECT_RATIO_HEIGHT =
    CONFIG_SETTING(GFX, "Settings", "CustomAspectRatioHeight", 1);
config_int_t GFX_SUGGESTED_ASPECT_RATIO =
    CONFIG_SETTING(GFX, "Settings", "SuggestedAspectRatio", static_cast<int>(AspectMode::Auto));
config_uint_t GFX_WIDESCREEN_HEURISTIC_TRANSITION_THRESHOLD =
    CONFIG_SETTING(GFX, "Settings", "WidescreenHeuristicTransitionThreshold", 3);
config_float_t GFX_WIDESCREEN_HEURISTIC_ASPECT_RATIO_SLOP =
    CONFIG_SETTING(GFX, "Settings", "WidescreenHeuristicAspectRatioSlop", 0.11f);
config_float_t GFX_WIDESCREEN_HEURISTIC_STANDARD_RATIO =
    CONFIG_SETTING(GFX, "Settings", "WidescreenHeuristicStandardRatio", 1.f);
config_float_t GFX_WIDESCREEN_HEURISTIC_WIDESCREEN_RATIO =
    CONFIG_SETTING(GFX, "Settings", "WidescreenHeuristicWidescreenRatio", (16 / 9.f) / (4 / 3.f));
config_bool_t GFX_CROP_TO_ASPECT_RATIO = CONFIG_SETTING(GFX, "Settings", "Crop", false);
config_bool_t GFX_CROP_CUSTOM = CONFIG_SETTING(GFX, "Settings", "CropCustom", false);
config_int_t GFX_CROP_CUSTOM_LEFT = CONFIG_SETTING(GFX, "Settings", "CropCustomLeft", 0);
config_int_t GFX_CROP_CUSTOM_TOP = CONFIG_SETTING(GFX, "Settings", "CropCustomTop", 0);
config_int_t GFX_CROP_CUSTOM_RIGHT = CONFIG_SETTING(GFX, "Settings", "CropCustomRight", 0);
config_int_t GFX_CROP_CUSTOM_BOTTOM = CONFIG_SETTING(GFX, "Settings", "CropCustomBottom", 0);
config_int_t GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES =
    CONFIG_SETTING(GFX, "Settings", "SafeTextureCacheColorSamples", 128);
config_bool_t GFX_DUMP_TEXTURES = CONFIG_SETTING(GFX, "Settings", "DumpTextures", false);
config_bool_t GFX_DUMP_MIP_TEXTURES = CONFIG_SETTING(GFX, "Settings", "DumpMipTextures", true);
config_bool_t GFX_DUMP_BASE_TEXTURES = CONFIG_SETTING(GFX, "Settings", "DumpBaseTextures", true);
config_bool_t GFX_HIRES_TEXTURES = CONFIG_SETTING(GFX, "Settings", "HiresTextures", false);
config_bool_t GFX_CACHE_HIRES_TEXTURES =
    CONFIG_SETTING(GFX, "Settings", "CacheHiresTextures", false);
config_bool_t GFX_DUMP_EFB_TARGET = CONFIG_SETTING(GFX, "Settings", "DumpEFBTarget", false);
config_bool_t GFX_DUMP_XFB_TARGET = CONFIG_SETTING(GFX, "Settings", "DumpXFBTarget", false);
config_bool_t GFX_ENABLE_GPU_TEXTURE_DECODING =
    CONFIG_SETTING(GFX, "Settings", "EnableGPUTextureDecoding", false);
config_bool_t GFX_ENABLE_PIXEL_LIGHTING =
    CONFIG_SETTING(GFX, "Settings", "EnablePixelLighting", false);
config_bool_t GFX_FAST_DEPTH_CALC = CONFIG_SETTING(GFX, "Settings", "FastDepthCalc", true);
config_uint_t GFX_MSAA = CONFIG_SETTING(GFX, "Settings", "MSAA", 1);
config_bool_t GFX_SSAA = CONFIG_SETTING(GFX, "Settings", "SSAA", false);
config_int_t GFX_EFB_SCALE = CONFIG_SETTING(GFX, "Settings", "InternalResolution", 1);
config_int_t GFX_MAX_EFB_SCALE = CONFIG_SETTING(GFX, "Settings", "MaxInternalResolution", 12);
config_bool_t GFX_TEXFMT_OVERLAY_ENABLE =
    CONFIG_SETTING(GFX, "Settings", "TexFmtOverlayEnable", false);
config_bool_t GFX_TEXFMT_OVERLAY_CENTER =
    CONFIG_SETTING(GFX, "Settings", "TexFmtOverlayCenter", false);
config_bool_t GFX_ENABLE_WIREFRAME = CONFIG_SETTING(GFX, "Settings", "WireFrame", false);
config_bool_t GFX_BORDERLESS_FULLSCREEN =
    CONFIG_SETTING(GFX, "Settings", "BorderlessFullscreen", false);
config_bool_t GFX_ENABLE_VALIDATION_LAYER =
    CONFIG_SETTING(GFX, "Settings", "EnableValidationLayer", false);

config_bool_t GFX_BACKEND_MULTITHREADING =
    CONFIG_SETTING(GFX, "Settings", "BackendMultithreading", true);
config_int_t GFX_COMMAND_BUFFER_EXECUTE_INTERVAL =
    CONFIG_SETTING(GFX, "Settings", "CommandBufferExecuteInterval", 100);

config_bool_t GFX_SHADER_CACHE = CONFIG_SETTING(GFX, "Settings", "ShaderCache", true);
config_bool_t GFX_WAIT_FOR_SHADERS_BEFORE_STARTING =
    CONFIG_SETTING(GFX, "Settings", "WaitForShadersBeforeStarting", false);
config_int_t GFX_SHADER_COMPILATION_MODE = CONFIG_SETTING(
    GFX, "Settings", "ShaderCompilationMode", static_cast<int>(ShaderCompilationMode::Synchronous));
config_int_t GFX_SHADER_COMPILER_THREADS =
    CONFIG_SETTING(GFX, "Settings", "ShaderCompilerThreads", 1);
config_int_t GFX_SHADER_PRECOMPILER_THREADS =
    CONFIG_SETTING(GFX, "Settings", "ShaderPrecompilerThreads", -1);
config_bool_t GFX_SAVE_TEXTURE_CACHE_TO_STATE =
    CONFIG_SETTING(GFX, "Settings", "SaveTextureCacheToState", true);
config_bool_t GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION =
    CONFIG_SETTING(GFX, "Settings", "PreferVSForLinePointExpansion", false);
config_bool_t GFX_CPU_CULL = CONFIG_SETTING(GFX, "Settings", "CPUCull", false);

config_int_t GFX_MTL_MANUALLY_UPLOAD_BUFFERS =
    CONFIG_SETTING(GFX, "Settings", "ManuallyUploadBuffers", static_cast<int>(TriState::Auto));
config_int_t GFX_MTL_USE_PRESENT_DRAWABLE =
    CONFIG_SETTING(GFX, "Settings", "MTLUsePresentDrawable", static_cast<int>(TriState::Auto));

config_bool_t GFX_MODS_ENABLE = CONFIG_SETTING(GFX, "Settings", "EnableMods", false);

config_int_t GFX_VERTEX_LOADER_TYPE =
    CONFIG_SETTING(GFX, "Settings", "VertexLoaderType", static_cast<int>(VertexLoaderType::Native));

// Graphics.Enhancements

config_int_t GFX_ENHANCE_FORCE_TEXTURE_FILTERING = CONFIG_SETTING(
    GFX, "Enhancements", "ForceTextureFiltering", static_cast<int>(TextureFilteringMode::Default));
config_int_t GFX_ENHANCE_MAX_ANISOTROPY = CONFIG_SETTING(
    GFX, "Enhancements", "MaxAnisotropy", static_cast<int>(AnisotropicFilteringMode::Default));
config_bool_t GFX_ENHANCE_FORCE_TRUE_COLOR =
    CONFIG_SETTING(GFX, "Enhancements", "ForceTrueColor", true);
config_bool_t GFX_ENHANCE_DISABLE_COPY_FILTER =
    CONFIG_SETTING(GFX, "Enhancements", "DisableCopyFilter", true);
config_bool_t GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION =
    CONFIG_SETTING(GFX, "Enhancements", "ArbitraryMipmapDetection", false);
config_float_t GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION_THRESHOLD =
    CONFIG_SETTING(GFX, "Enhancements", "ArbitraryMipmapDetectionThreshold", 14.0f);
config_bool_t GFX_ENHANCE_HDR_OUTPUT = CONFIG_SETTING(GFX, "Enhancements", "HDROutput", false);

// Color.Correction

config_bool_t GFX_CC_CORRECT_COLOR_SPACE =
    CONFIG_SETTING(GFX, "ColorCorrection", "CorrectColorSpace", false);
config_int_t GFX_CC_GAME_COLOR_SPACE = CONFIG_SETTING(
    GFX, "ColorCorrection", "GameColorSpace", static_cast<int>(ColorCorrectionRegion::SMPTE_NTSCM));
config_bool_t GFX_CC_CORRECT_GAMMA = CONFIG_SETTING(GFX, "ColorCorrection", "CorrectGamma", false);
config_float_t GFX_CC_GAME_GAMMA = CONFIG_SETTING(GFX, "ColorCorrection", "GameGamma", 2.35f);
config_bool_t GFX_CC_SDR_DISPLAY_GAMMA_SRGB =
    CONFIG_SETTING(GFX, "ColorCorrection", "SDRDisplayGammaSRGB", true);
config_float_t GFX_CC_SDR_DISPLAY_CUSTOM_GAMMA =
    CONFIG_SETTING(GFX, "ColorCorrection", "SDRDisplayCustomGamma", 2.2f);
config_float_t GFX_CC_HDR_PAPER_WHITE_NITS =
    CONFIG_SETTING(GFX, "ColorCorrection", "HDRPaperWhiteNits", 203.f);

// Graphics.Stereoscopy

config_int_t GFX_STEREO_MODE =
    CONFIG_SETTING(GFX, "Stereoscopy", "StereoMode", static_cast<int>(StereoMode::Off));
config_bool_t GFX_STEREO_PER_EYE_RESOLUTION_FULL =
    CONFIG_SETTING(GFX, "Stereoscopy", "StereoPerEyeResolutionFull", false);
config_float_t GFX_STEREO_DEPTH = CONFIG_SETTING(GFX, "Stereoscopy", "StereoDepth", 20);
config_float_t GFX_STEREO_CONVERGENCE_PERCENTAGE =
    CONFIG_SETTING(GFX, "Stereoscopy", "StereoConvergencePercentage", 100);
config_bool_t GFX_STEREO_SWAP_EYES = CONFIG_SETTING(GFX, "Stereoscopy", "StereoSwapEyes", false);
config_float_t GFX_STEREO_CONVERGENCE = CONFIG_SETTING(GFX, "Stereoscopy", "StereoConvergence", 20);
config_bool_t GFX_STEREO_EFB_MONO_DEPTH =
    CONFIG_SETTING(GFX, "Stereoscopy", "StereoEFBMonoDepth", false);
config_float_t GFX_STEREO_DEPTH_PERCENTAGE =
    CONFIG_SETTING(GFX, "Stereoscopy", "StereoDepthPercentage", 100);

// Graphics.Hacks

config_bool_t GFX_HACK_EFB_ACCESS_ENABLE = CONFIG_SETTING(GFX, "Hacks", "EFBAccessEnable", false);
config_bool_t GFX_HACK_EFB_DEFER_INVALIDATION =
    CONFIG_SETTING(GFX, "Hacks", "EFBAccessDeferInvalidation", false);
config_int_t GFX_HACK_EFB_ACCESS_TILE_SIZE = CONFIG_SETTING(GFX, "Hacks", "EFBAccessTileSize", 64);
config_bool_t GFX_HACK_BBOX_ENABLE = CONFIG_SETTING(GFX, "Hacks", "BBoxEnable", false);
config_bool_t GFX_HACK_FORCE_PROGRESSIVE = CONFIG_SETTING(GFX, "Hacks", "ForceProgressive", true);
config_bool_t GFX_HACK_SKIP_EFB_COPY_TO_RAM =
    CONFIG_SETTING(GFX, "Hacks", "EFBToTextureEnable", true);
config_bool_t GFX_HACK_SKIP_XFB_COPY_TO_RAM =
    CONFIG_SETTING(GFX, "Hacks", "XFBToTextureEnable", true);
config_bool_t GFX_HACK_DISABLE_COPY_TO_VRAM =
    CONFIG_SETTING(GFX, "Hacks", "DisableCopyToVRAM", false);
config_bool_t GFX_HACK_DEFER_EFB_COPIES = CONFIG_SETTING(GFX, "Hacks", "DeferEFBCopies", true);
config_bool_t GFX_HACK_IMMEDIATE_XFB = CONFIG_SETTING(GFX, "Hacks", "ImmediateXFBEnable", false);
config_bool_t GFX_HACK_CAP_IMMEDIATE_XFB = CONFIG_SETTING(GFX, "Hacks", "CapImmediateXFB", false);
config_bool_t GFX_HACK_SKIP_DUPLICATE_XFBS =
    CONFIG_SETTING(GFX, "Hacks", "SkipDuplicateXFBs", true);
config_bool_t GFX_HACK_EARLY_XFB_OUTPUT = CONFIG_SETTING(GFX, "Hacks", "EarlyXFBOutput", true);
config_bool_t GFX_HACK_COPY_EFB_SCALED = CONFIG_SETTING(GFX, "Hacks", "EFBScaledCopy", true);
config_bool_t GFX_HACK_EFB_EMULATE_FORMAT_CHANGES =
    CONFIG_SETTING(GFX, "Hacks", "EFBEmulateFormatChanges", false);
config_bool_t GFX_HACK_VERTEX_ROUNDING = CONFIG_SETTING(GFX, "Hacks", "VertexRounding", false);
config_uint_t GFX_HACK_MISSING_COLOR_VALUE =
    CONFIG_SETTING(GFX, "Hacks", "MissingColorValue", 0xFFFFFFFF);
config_bool_t GFX_HACK_FAST_TEXTURE_SAMPLING =
    CONFIG_SETTING(GFX, "Hacks", "FastTextureSampling", true);
#ifdef __APPLE__
config_bool_t GFX_HACK_NO_MIPMAPPING = CONFIG_SETTING(GFX, "Hacks", "NoMipmapping", false);
#endif

// Graphics.GameSpecific

config_bool_t GFX_PERF_QUERIES_ENABLE =
    CONFIG_SETTING(GFX, "GameSpecific", "PerfQueriesEnable", false);

}  // namespace Config
