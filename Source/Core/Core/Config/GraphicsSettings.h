// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/Config/Config.h"

enum class AspectMode : int;
enum class ShaderCompilationMode : int;
enum class StereoMode : int;
enum class StereoPerEyeResolution : int;
enum class TextureFilteringMode : int;
enum class AnisotropicFilteringMode : int;
enum class ColorCorrectionRegion : int;
enum class TriState : int;
enum class VertexLoaderType : int;

namespace Config
{
// Configuration Information

// Graphics.Hardware

extern config_int_t GFX_ADAPTER;

// Graphics.Settings

extern config_bool_t GFX_WIDESCREEN_HACK;
extern config_int_t GFX_ASPECT_RATIO;
extern config_int_t GFX_CUSTOM_ASPECT_RATIO_WIDTH;
extern config_int_t GFX_CUSTOM_ASPECT_RATIO_HEIGHT;
extern config_int_t GFX_SUGGESTED_ASPECT_RATIO;
extern config_uint_t GFX_WIDESCREEN_HEURISTIC_TRANSITION_THRESHOLD;
extern config_float_t GFX_WIDESCREEN_HEURISTIC_ASPECT_RATIO_SLOP;
extern config_float_t GFX_WIDESCREEN_HEURISTIC_STANDARD_RATIO;
extern config_float_t GFX_WIDESCREEN_HEURISTIC_WIDESCREEN_RATIO;
extern config_bool_t GFX_CROP_TO_ASPECT_RATIO;
extern config_bool_t GFX_CROP_CUSTOM;
extern config_int_t GFX_CROP_CUSTOM_LEFT;
extern config_int_t GFX_CROP_CUSTOM_TOP;
extern config_int_t GFX_CROP_CUSTOM_RIGHT;
extern config_int_t GFX_CROP_CUSTOM_BOTTOM;
extern config_int_t GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES;
extern config_bool_t GFX_DUMP_TEXTURES;
extern config_bool_t GFX_DUMP_MIP_TEXTURES;
extern config_bool_t GFX_DUMP_BASE_TEXTURES;
extern config_bool_t GFX_HIRES_TEXTURES;
extern config_bool_t GFX_CACHE_HIRES_TEXTURES;
extern config_bool_t GFX_DUMP_EFB_TARGET;
extern config_bool_t GFX_DUMP_XFB_TARGET;
extern config_bool_t GFX_ENABLE_GPU_TEXTURE_DECODING;
extern config_bool_t GFX_ENABLE_PIXEL_LIGHTING;
extern config_bool_t GFX_FAST_DEPTH_CALC;
extern config_uint_t GFX_MSAA;
extern config_bool_t GFX_SSAA;
extern config_int_t GFX_EFB_SCALE;
extern config_int_t GFX_MAX_EFB_SCALE;
extern config_bool_t GFX_TEXFMT_OVERLAY_ENABLE;
extern config_bool_t GFX_TEXFMT_OVERLAY_CENTER;
extern config_bool_t GFX_ENABLE_WIREFRAME;
extern config_bool_t GFX_BORDERLESS_FULLSCREEN;
extern config_bool_t GFX_ENABLE_VALIDATION_LAYER;
extern config_bool_t GFX_BACKEND_MULTITHREADING;
extern config_int_t GFX_COMMAND_BUFFER_EXECUTE_INTERVAL;
extern config_bool_t GFX_SHADER_CACHE;
extern config_bool_t GFX_WAIT_FOR_SHADERS_BEFORE_STARTING;
extern config_int_t GFX_SHADER_COMPILATION_MODE;
extern config_int_t GFX_SHADER_COMPILER_THREADS;
extern config_int_t GFX_SHADER_PRECOMPILER_THREADS;
extern config_bool_t GFX_SAVE_TEXTURE_CACHE_TO_STATE;
extern config_bool_t GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION;
extern config_bool_t GFX_CPU_CULL;

extern config_int_t GFX_MTL_MANUALLY_UPLOAD_BUFFERS;
extern config_int_t GFX_MTL_USE_PRESENT_DRAWABLE;

extern config_bool_t GFX_MODS_ENABLE;

// Graphics.Enhancements

extern config_int_t GFX_ENHANCE_FORCE_TEXTURE_FILTERING;
// NOTE - this is x in (1 << x)
extern config_int_t GFX_ENHANCE_MAX_ANISOTROPY;
extern config_bool_t GFX_ENHANCE_FORCE_TRUE_COLOR;
extern config_bool_t GFX_ENHANCE_DISABLE_COPY_FILTER;
extern config_bool_t GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION;
extern config_float_t GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION_THRESHOLD;
extern config_bool_t GFX_ENHANCE_HDR_OUTPUT;

// Color.Correction

static constexpr float GFX_CC_GAME_GAMMA_MIN = 2.2f;
static constexpr float GFX_CC_GAME_GAMMA_MAX = 2.8f;

static constexpr float GFX_CC_DISPLAY_GAMMA_MIN = 2.2f;
static constexpr float GFX_CC_DISPLAY_GAMMA_MAX = 2.4f;

static constexpr float GFX_CC_HDR_PAPER_WHITE_NITS_MIN = 80.f;
static constexpr float GFX_CC_HDR_PAPER_WHITE_NITS_MAX = 500.f;

extern config_bool_t GFX_CC_CORRECT_COLOR_SPACE;
extern config_int_t GFX_CC_GAME_COLOR_SPACE;
extern config_bool_t GFX_CC_CORRECT_GAMMA;
extern config_float_t GFX_CC_GAME_GAMMA;
extern config_bool_t GFX_CC_SDR_DISPLAY_GAMMA_SRGB;
extern config_float_t GFX_CC_SDR_DISPLAY_CUSTOM_GAMMA;
extern config_float_t GFX_CC_HDR_PAPER_WHITE_NITS;

// Graphics.Stereoscopy

extern config_int_t GFX_STEREO_MODE;
extern config_bool_t GFX_STEREO_PER_EYE_RESOLUTION_FULL;
extern config_float_t GFX_STEREO_DEPTH;
extern config_float_t GFX_STEREO_CONVERGENCE_PERCENTAGE;
extern config_bool_t GFX_STEREO_SWAP_EYES;
extern config_float_t GFX_STEREO_CONVERGENCE;
extern config_bool_t GFX_STEREO_EFB_MONO_DEPTH;
extern config_float_t GFX_STEREO_DEPTH_PERCENTAGE;

// Stereoscopy pseudo-limits for consistent behavior between enhancements tab and hotkeys.
static constexpr float GFX_STEREO_DEPTH_MAXIMUM = 100;
static constexpr float GFX_STEREO_CONVERGENCE_MAXIMUM = 200;

// Graphics.Hacks

extern config_bool_t GFX_HACK_EFB_ACCESS_ENABLE;
extern config_bool_t GFX_HACK_EFB_DEFER_INVALIDATION;
extern config_int_t GFX_HACK_EFB_ACCESS_TILE_SIZE;
extern config_bool_t GFX_HACK_BBOX_ENABLE;
extern config_bool_t GFX_HACK_FORCE_PROGRESSIVE;
extern config_bool_t GFX_HACK_SKIP_EFB_COPY_TO_RAM;
extern config_bool_t GFX_HACK_SKIP_XFB_COPY_TO_RAM;
extern config_bool_t GFX_HACK_DISABLE_COPY_TO_VRAM;
extern config_bool_t GFX_HACK_DEFER_EFB_COPIES;
extern config_bool_t GFX_HACK_IMMEDIATE_XFB;
extern config_bool_t GFX_HACK_CAP_IMMEDIATE_XFB;
extern config_bool_t GFX_HACK_SKIP_DUPLICATE_XFBS;
extern config_bool_t GFX_HACK_EARLY_XFB_OUTPUT;
extern config_bool_t GFX_HACK_COPY_EFB_SCALED;
extern config_bool_t GFX_HACK_EFB_EMULATE_FORMAT_CHANGES;
extern config_bool_t GFX_HACK_VERTEX_ROUNDING;
extern config_uint_t GFX_HACK_MISSING_COLOR_VALUE;
extern config_bool_t GFX_HACK_FAST_TEXTURE_SAMPLING;
#ifdef __APPLE__
extern config_bool_t GFX_HACK_NO_MIPMAPPING;
#endif

// Graphics.GameSpecific

extern config_bool_t GFX_PERF_QUERIES_ENABLE;

// Vertex loader

extern config_int_t GFX_VERTEX_LOADER_TYPE;

}  // namespace Config
