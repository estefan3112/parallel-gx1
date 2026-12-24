/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_CONFIG_C_H
#define VIDEOCOMMON_VIDEO_CONFIG_C_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <stddef.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* What the video settings can be, which keep the numbers */

typedef enum aspect_mode
{
   ASPECT_MODE_AUTO = 0,        /* ~4:3 or ~16:9, detected */
   ASPECT_MODE_FORCE_WIDE,      /* ~16:9 */
   ASPECT_MODE_FORCE_STANDARD,  /* ~4:3 */
   ASPECT_MODE_STRETCH,
   ASPECT_MODE_CUSTOM,          /* the custom one, relative */
   ASPECT_MODE_CUSTOM_STRETCH,  /* the custom one, absolute */
   ASPECT_MODE_RAW              /* square pixels */
} aspect_mode_t;

typedef enum stereo_mode
{
   STEREO_MODE_OFF = 0,
   STEREO_MODE_SIDE_BY_SIDE,
   STEREO_MODE_TOP_AND_BOTTOM,
   STEREO_MODE_ANAGLYPH,
   STEREO_MODE_QUAD_BUFFER,
   STEREO_MODE_PASSIVE
} stereo_mode_t;

typedef enum shader_compilation_mode
{
   SHADER_COMPILATION_SYNCHRONOUS = 0,
   SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS,
   SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS,
   SHADER_COMPILATION_ASYNCHRONOUS_SKIP_RENDERING
} shader_compilation_mode_t;

typedef enum texture_filtering_mode
{
   TEXTURE_FILTERING_DEFAULT = 0,
   TEXTURE_FILTERING_NEAREST,
   TEXTURE_FILTERING_LINEAR
} texture_filtering_mode_t;

/* The samples are 1 << mode */
typedef enum anisotropic_filtering_mode
{
   ANISOTROPIC_FILTERING_DEFAULT = -1,
   ANISOTROPIC_FILTERING_1X = 0,
   ANISOTROPIC_FILTERING_2X,
   ANISOTROPIC_FILTERING_4X,
   ANISOTROPIC_FILTERING_8X,
   ANISOTROPIC_FILTERING_16X
} anisotropic_filtering_mode_t;

typedef enum color_correction_region
{
   COLOR_CORRECTION_SMPTE_NTSCM = 0,
   COLOR_CORRECTION_SYSTEMJ_NTSCJ,
   COLOR_CORRECTION_EBU_PAL
} color_correction_region_t;

typedef enum tri_state
{
   TRI_STATE_OFF = 0,
   TRI_STATE_ON,
   TRI_STATE_AUTO
} tri_state_t;

typedef enum vertex_loader_type
{
   VERTEX_LOADER_NATIVE = 0,
   VERTEX_LOADER_SOFTWARE
} vertex_loader_type_t;

typedef enum api_type
{
   API_TYPE_OPENGL = 0,
   API_TYPE_D3D,
   API_TYPE_VULKAN,
   API_TYPE_METAL,
   API_TYPE_NOTHING
} api_type_t;

#define EFB_SCALE_AUTO_INTEGRAL 0

/* Which configuration has changed, for the backend */
enum
{
   CONFIG_CHANGE_BIT_HOST_CONFIG             = 1 << 0,
   CONFIG_CHANGE_BIT_MULTISAMPLES            = 1 << 1,
   CONFIG_CHANGE_BIT_STEREO_MODE             = 1 << 2,
   CONFIG_CHANGE_BIT_TARGET_SIZE             = 1 << 3,
   CONFIG_CHANGE_BIT_ANISOTROPY              = 1 << 4,
   CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING = 1 << 5,
   CONFIG_CHANGE_BIT_BBOX                    = 1 << 7,
   CONFIG_CHANGE_BIT_ASPECT_RATIO            = 1 << 8,
   CONFIG_CHANGE_BIT_HDR                     = 1 << 10
};

/* What the backend in use can do */
typedef struct backend_info
{
   api_type_t api_type;
   uint32_t MaxTextureSize;
   bool bSupportsGLLayerInFS;
   uint32_t num_adapters;  /* for Direct3D, Vulkan and Metal */
   /* Bit n - 1 is set when n samples are supported, for n from 1 to 64 */
   uint64_t AAModes;

   bool bUsesLowerLeftOrigin;
   bool bUsesExplictQuadBuffering;
   bool bSupportsExclusiveFullscreen;  /* Note: Vulkan can change this at runtime. */
   bool bSupportsDualSourceBlend;
   bool bSupportsPrimitiveRestart;
   bool bSupportsGeometryShaders;
   bool bSupportsComputeShaders;
   bool bSupports3DVision;
   bool bSupportsEarlyZ;         /* needed by PixelShaderGen, so must stay in VideoCommon */
   bool bSupportsBindingLayout;  /* Needed by ShaderGen, so must stay in VideoCommon */
   bool bSupportsBBox;
   bool bSupportsGSInstancing;  /* Needed by GeometryShaderGen, so must stay in VideoCommon */
   bool bSupportsPaletteConversion;
   bool bSupportsClipControl;  /* Needed by VertexShaderGen, so must stay in VideoCommon */
   bool bSupportsSSAA;
   bool bSupportsFragmentStoresAndAtomics;  /* a.k.a. OpenGL SSBOs a.k.a. Direct3D UAVs */
   bool bSupportsDepthClamp;  /* Needed by VertexShaderGen, so must stay in VideoCommon */
   bool bSupportsReversedDepthRange;
   bool bSupportsLogicOp;
   bool bSupportsMultithreading;
   bool bSupportsGPUTextureDecoding;
   bool bSupportsST3CTextures;
   bool bSupportsCopyToVram;
   bool bSupportsBitfield;  /* Needed by UberShaders, so must stay in VideoCommon */
   /* Needed by UberShaders, so must stay in VideoCommon */
   bool bSupportsDynamicSamplerIndexing;
   bool bSupportsBPTCTextures;
   bool bSupportsFramebufferFetch;  /* Used as an alternative to dual-source blend on GLES */
   bool bSupportsBackgroundCompiling;
   bool bSupportsLargePoints;
   bool bSupportsPartialDepthCopies;
   bool bSupportsDepthReadback;
   bool bSupportsShaderBinaries;
   bool bSupportsPipelineCacheData;
   bool bSupportsCoarseDerivatives;
   bool bSupportsTextureQueryLevels;
   bool bSupportsLodBiasInSampler;
   bool bSupportsSettingObjectNames;
   bool bSupportsPartialMultisampleResolve;
   bool bSupportsDynamicVertexLoader;
   bool bSupportsVSLinePointExpand;
   bool bSupportsMotionVectors;
   bool bSupportsHDROutput;
   /* stage binaries are DXIL, not DXBC (Direct3D 12 on shader model 6.0) */
   bool bUsesDXIL;
   bool bSupportsUnrestrictedDepthRange;
   /* The bits of an ubershader pipeline's RasterizationState, DepthState and BlendingState the
    * backend sets per draw (AbstractGfx::SetDrawState): pipelines that differ only in them are
    * one. */
   uint32_t uDrawStateRasterizationBits;
   uint32_t uDrawStateDepthBits;
   uint32_t uDrawStateBlendingBits;
} backend_info_t;

extern backend_info_t g_backend_info;

/* The AAModes bit for a sample count, or 0 for one past 64 */
static INLINE uint64_t backend_aa_mode_bit(uint32_t samples)
{
   return samples >= 1 && samples <= 64 ? (uint64_t)1 << (samples - 1) : 0;
}

/* The video settings */
typedef struct video_config
{
   float fAspectRatioHackW;  /* Initial value needed for the first frame */
   float fAspectRatioHackH;
   int custom_aspect_width;
   int custom_aspect_height;
   tri_state_t iManuallyUploadBuffers;
   tri_state_t iUsePresentDrawable;
   bool bBackendMultithreading;

   /* General */
   bool bWidescreenHack;
   aspect_mode_t aspect_mode;
   aspect_mode_t suggested_aspect_mode;
   uint32_t widescreen_heuristic_transition_threshold;
   float widescreen_heuristic_aspect_ratio_slop;
   float widescreen_heuristic_standard_ratio;
   float widescreen_heuristic_widescreen_ratio;
   bool bCropToAspectRatio;
   bool bCropCustom;
   int iCropCustomLeft;
   int iCropCustomTop;
   int iCropCustomRight;
   int iCropCustomBottom;
   bool bShaderCache;

   /* Enhancements */
   uint32_t iMultisamples;
   bool bSSAA;
   int iEFBScale;
   texture_filtering_mode_t texture_filtering_mode;
   anisotropic_filtering_mode_t iMaxAnisotropy;
   bool bForceTrueColor;
   bool bDisableCopyFilter;
   bool bArbitraryMipmapDetection;
   float fArbitraryMipmapDetectionThreshold;
   bool bHDR;
   /* Drawing for the frontend's temporal upscaler: jitter and motion vectors (Upscaler.h); set by
    * the frontend glue, not from Config */
   bool bMotionVectors;

   /* Color Correction */
   struct
   {
      /* Color Space Correction: */
      bool bCorrectColorSpace;
      color_correction_region_t game_color_space;

      /* Gamma Correction: */
      bool bCorrectGamma;
      float fGameGamma;
      bool bSDRDisplayGammaSRGB;
      /* Custom gamma when the display is not sRGB */
      float fSDRDisplayCustomGamma;

      /* HDR:
       * 203 is a good default value that matches the brightness of many SDR screens.
       * It's also the value recommended by the ITU. */
      float fHDRPaperWhiteNits;
   } color_correction;

   /* Information */
   bool bTexFmtOverlayEnable;
   bool bTexFmtOverlayCenter;

   /* Render */
   bool bWireFrame;

   /* Utility */
   bool bDumpTextures;
   bool bDumpMipmapTextures;
   bool bDumpBaseTextures;
   bool bHiresTextures;
   bool bCacheHiresTextures;
   bool bDumpEFBTarget;
   bool bDumpXFBTarget;
   bool bBorderlessFullscreen;
   bool bEnableGPUTextureDecoding;
   bool bPreferVSForLinePointExpansion;
   bool bGraphicMods;

   /* Hacks */
   bool bEFBAccessEnable;
   bool bEFBAccessDeferInvalidation;
   bool bPerfQueriesEnable;
   bool bBBoxEnable;
   bool bCPUCull;

   bool bEFBEmulateFormatChanges;
   bool bSkipEFBCopyToRam;
   bool bSkipXFBCopyToRam;
   bool bDisableCopyToVRAM;
   bool bDeferEFBCopies;
   bool bImmediateXFB;
   bool bSkipPresentingDuplicateXFBs;
   bool bCopyEFBScaled;
   int iSafeTextureCache_ColorSamples;
   bool bEnablePixelLighting;
   bool bFastDepthCalc;
   bool bVertexRounding;
   int iEFBAccessTileSize;
   int iSaveTargetId;  /* TODO: Should be dropped */
   uint32_t iMissingColorValue;
   bool bFastTextureSampling;
#ifdef __APPLE__
   bool bNoMipmapping;  /* Used by macOS fifoci to work around an M1 bug */
#endif

   /* Stereoscopy */
   stereo_mode_t stereo_mode;
   bool stereo_per_eye_resolution_full;
   float stereo_depth;
   float stereo_convergence;
   bool bStereoSwapEyes;
   bool bStereoEFBMonoDepth;

   /* D3D only config, mostly to be merged into the above */
   int iAdapter;

   /* Metal only config */

   /* Enable API validation layers, currently only supported with Vulkan. */
   bool bEnableValidationLayer;

   /* Multithreaded submission, currently only supported with Vulkan. */

   /* Early command buffer execution interval in number of draws.
    * Currently only supported with Vulkan. */
   int iCommandBufferExecuteInterval;

   /* Shader compilation settings. */
   bool bWaitForShadersBeforeStarting;
   shader_compilation_mode_t iShaderCompilationMode;

   /* Number of shader compiler threads.
    * 0 disables background compilation.
    * -1 uses an automatic number based on the CPU threads. */
   int iShaderCompilerThreads;
   int iShaderPrecompilerThreads;

   /* Vertex loader */
   vertex_loader_type_t vertex_loader_type;
} video_config_t;

/* The settings as they are to be are g_Config's; what draws reads g_ActiveConfig, a copy taken
 * between frames, so that nothing changes in the middle of one. */
extern video_config_t g_Config;
extern video_config_t g_ActiveConfig;

/* Takes them from the settings (Core/Config/GraphicsSettings.h), and from then on when these
 * change: at once, or after the next frame while the game runs */
void video_config_refresh(video_config_t *config);
/* What the backend cannot do is off after this */
void video_config_verify_validity(video_config_t *config);
/* A change that waits for the end of a frame is taken into g_Config: once a frame */
void video_config_take_changes(void);
/* Changes are no longer taken */
void video_config_forget_changes(void);

bool video_config_using_uber_shaders(const video_config_t *config);
/* Compiler threads while the game runs, and before it starts */
uint32_t video_config_shader_compiler_threads(const video_config_t *config);
uint32_t video_config_shader_precompiler_threads(const video_config_t *config);

static INLINE bool video_config_vs_line_point_expand(const video_config_t *config)
{
   if (!g_backend_info.bSupportsVSLinePointExpand)
      return false;
   if (!g_backend_info.bSupportsGeometryShaders)
      return true;
   return config->bPreferVSForLinePointExpansion;
}

static INLINE bool video_config_gpu_texture_decoding(const video_config_t *config)
{
   return g_backend_info.bSupportsGPUTextureDecoding && config->bEnableGPUTextureDecoding
      && !config->bArbitraryMipmapDetection;
}

static INLINE bool video_config_vertex_rounding(const video_config_t *config)
{
   return config->bVertexRounding && config->iEFBScale != 1;
}

/* Whether a texture's size can be another than the one the game gives it, which sampling it by
 * hand has to know */
static INLINE bool video_config_custom_texture_sizes(const video_config_t *config)
{
   if (config->bFastTextureSampling)
      return false;
   /* a custom texture's is not the size the wrapping logic takes it to be */
   if (config->bHiresTextures)
      return true;
   /* an EFB copy at a higher resolution */
   if (config->iEFBScale != 1 && config->bCopyEFBScaled)
      return true;
   /* EFB copies have 2 layers and the game's textures 1: the bounds are checked */
   return config->stereo_mode != STEREO_MODE_OFF;
}

/* Whether the active video settings draw both eyes side by side */
bool video_config_active_side_by_side(void);

RETRO_END_DECLS

#endif
