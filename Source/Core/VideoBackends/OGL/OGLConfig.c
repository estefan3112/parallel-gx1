/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/OGL/OGLConfig.h"

#include "Common/GL/GLExtensions/GLExtensions.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "VideoBackends/OGL/OGLTexture.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/VideoConfigC.h"

ogl_video_config_t g_ogl_config;

static void config_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s", what);
}

/* ---- the driver */

void ogl_init_driver_info(void)
{
   const char *gl_vendor      = g_ogl_config.gl_vendor;
   const char *gl_renderer    = g_ogl_config.gl_renderer;
   const char *gl_version     = g_ogl_config.gl_version;
   enum driver_vendor vendor  = DRIVER_VENDOR_UNKNOWN;
   enum driver_name driver    = DRIVER_NAME_UNKNOWN;
   enum driver_family family  = DRIVER_FAMILY_UNKNOWN;
   double version             = 0.0;

   if (!strcmp(gl_vendor, "NVIDIA Corporation"))
      vendor = strcmp(gl_renderer, "NVIDIA Tegra") ? DRIVER_VENDOR_NVIDIA : DRIVER_VENDOR_TEGRA;
   else if (!strcmp(gl_vendor, "ATI Technologies Inc.")
         || !strcmp(gl_vendor, "Advanced Micro Devices, Inc."))
      vendor = DRIVER_VENDOR_ATI;
   else if (strstr(gl_version, "Mesa"))
      vendor = DRIVER_VENDOR_MESA;
   else if (strstr(gl_vendor, "Intel"))
      vendor = DRIVER_VENDOR_INTEL;
   else if (!strcmp(gl_vendor, "ARM"))
      vendor = DRIVER_VENDOR_ARM;
   else if (!strcmp(gl_vendor, "http://limadriver.org/"))
   {
      vendor = DRIVER_VENDOR_ARM;
      driver = DRIVER_NAME_LIMA;
   }
   else if (!strcmp(gl_vendor, "Qualcomm"))
      vendor = DRIVER_VENDOR_QUALCOMM;
   else if (!strcmp(gl_vendor, "Imagination Technologies"))
      vendor = DRIVER_VENDOR_IMGTEC;
   else if (!strcmp(gl_vendor, "Vivante Corporation"))
      vendor = DRIVER_VENDOR_VIVANTE;

   /* the family and the driver's version, of those whose bugs are known by them */
   switch (vendor)
   {
      case DRIVER_VENDOR_QUALCOMM:
      {
         double gl = 0.0;
         driver = DRIVER_NAME_QUALCOMM;
         sscanf(gl_version, "OpenGL ES %lg V@%lg", &gl, &version);
         break;
      }
      case DRIVER_VENDOR_ARM:
         /* Mali's drivers do not say which they are: a new one comes about every two years,
          * told by what it has. r3p0 has OpenGL ES 3.0, r4p0
          * GL_EXT_shader_pixel_local_storage. The Mali-T6xx and Mali-T7xx families share their
          * drivers' bugs. */
         driver  = DRIVER_NAME_ARM;
         version = common_gl_extensions_supports("GL_EXT_shader_pixel_local_storage") ? 400 : 300;
         break;
      case DRIVER_VENDOR_MESA:
      {
         int major   = 0;
         int minor   = 0;
         int release = 0;
         if (!strcmp(gl_vendor, "nouveau"))
            driver = DRIVER_NAME_NOUVEAU;
         else if (!strcmp(gl_vendor, "Intel Open Source Technology Center"))
         {
            driver = DRIVER_NAME_I965;
            if (strstr(gl_renderer, "Sandybridge"))
               family = DRIVER_FAMILY_INTEL_SANDY;
            else if (strstr(gl_renderer, "Ivybridge"))
               family = DRIVER_FAMILY_INTEL_IVY;
         }
         else if (strstr(gl_renderer, "AMD") || strstr(gl_renderer, "ATI"))
            driver = DRIVER_NAME_R600;
         sscanf(gl_version, "%*s (Core Profile) Mesa %d.%d.%d", &major, &minor, &release);
         version = 100 * major + 10 * minor + release;
         break;
      }
      case DRIVER_VENDOR_INTEL: /* on macOS and Windows */
      {
         int market_name = 0;
         sscanf(gl_renderer, "Intel HD Graphics %d", &market_name);
         if (market_name == 2000 || market_name == 3000)
            family = DRIVER_FAMILY_INTEL_SANDY;
         else if (market_name == 2500 || market_name == 4000)
            family = DRIVER_FAMILY_INTEL_IVY;
#ifdef _WIN32
         {
            int glmajor  = 0;
            int glminor  = 0;
            int major    = 0;
            int minor    = 0;
            int release  = 0;
            int revision = 0;
            /* as in "4.3.0 - Build 10.18.10.3907" */
            sscanf(gl_version, "%d.%d.0 - Build %d.%d.%d.%d", &glmajor, &glminor, &major, &minor,
                  &release, &revision);
            version = 100000000.0 * major + 1000000.0 * minor + 10000.0 * release + revision;
            version /= 10000;
         }
#endif
         break;
      }
      case DRIVER_VENDOR_NVIDIA:
      {
         int glmajor   = 0;
         int glminor   = 0;
         int glrelease = 0;
         int major     = 0;
         int minor     = 0;
         /* not there on Windows, where the driver's version is no longer in this string */
         sscanf(gl_version, "%d.%d.%d NVIDIA %d.%d", &glmajor, &glminor, &glrelease, &major,
               &minor);
         version = 100 * major + minor;
         break;
      }
      case DRIVER_VENDOR_IMGTEC:
      {
         /* "OpenGL ES 3.2 build 1.9@4850625" is 109.4850625: 1.9 is the branch, and 4850625
          * the build's change, which only compares within a branch */
         const double change_scale = 10000000;
         double gl  = 0.0;
         int major  = 0;
         int minor  = 0;
         int change = 0;
         driver = DRIVER_NAME_IMGTEC;
         sscanf(gl_version, "OpenGL ES %lg build %d.%d@%d", &gl, &major, &minor, &change);
         version = 100 * major + minor;
         if (change >= change_scale)
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Version changeID overflow - change:%d scale:%g", change, change_scale);
         else
            version += (double)change / change_scale;
         break;
      }
      default:
         break;
   }

   driver_details_init(DRIVER_API_OPENGL, vendor, driver, version, family);
}

/* ---- the context */

/* The sample counts a multisampled texture of format can have, as AAModes has them; 1 is there
 * whether the driver lists it or not */
static uint64_t format_aa_modes(uint32_t format)
{
   const GLenum internal_format = ogl_texture_internal_format(format, true);
   uint64_t modes = backend_aa_mode_bit(1);
   GLint samples[32];
   GLint count = 0;
   GLint i;
   glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, internal_format, GL_NUM_SAMPLE_COUNTS,
         1, &count);
   if (count <= 0)
      return modes;
   if (count > (GLint)ARRAY_SIZE(samples))
      count = (GLint)ARRAY_SIZE(samples);
   glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, internal_format, GL_SAMPLES, count,
         samples);
   for (i = 0; i < count; i++)
      if (samples[i] > 0)
         modes |= backend_aa_mode_bit((uint32_t)samples[i]);
   return modes;
}

/* As many threads as the driver will compile on; not on a software rasterizer, which compiles
 * when it first draws, where a program compiled in the background only leaves the ubershaders
 * drawing */
static bool parallel_compile_enable(const gl_context_t *context)
{
   const char *renderer = g_ogl_config.gl_renderer;
   retro_proc_address_t address = NULL;
   if (strstr(renderer, "llvmpipe") || strstr(renderer, "softpipe")
         || strstr(renderer, "GDI Generic"))
      return false;
   if (common_gl_extensions_supports("GL_KHR_parallel_shader_compile"))
      address = context->get_proc_address("glMaxShaderCompilerThreadsKHR");
   else if (common_gl_extensions_supports("GL_ARB_parallel_shader_compile"))
      address = context->get_proc_address("glMaxShaderCompilerThreadsARB");
   if (!address)
      return false;
   ((void (APIENTRY*)(GLuint))address)(0xFFFFFFFFu);
   return true;
}

bool ogl_populate_config(const gl_context_t *context)
{
   ogl_video_config_t *config = &g_ogl_config;
   backend_info_t *info       = &g_backend_info;
   const uint32_t gl_version  = common_gl_extensions_version();
   const bool is_gles         = context->is_gles;
   bool success               = true;
   bool supports_glsl_cache;
   bool helper_invocation;
   GLint samples = 0;
   char missing[256];

   config->gl_vendor   = (const char*)glGetString(GL_VENDOR);
   config->gl_renderer = (const char*)glGetString(GL_RENDERER);
   config->gl_version  = (const char*)glGetString(GL_VERSION);

   if (!is_gles)
   {
      if (!common_gl_extensions_supports("GL_ARB_framebuffer_object"))
      {
         /* the OpenGL 3 framebuffer, which blits better than OpenGL 2's and is GLES 3's */
         config_alert("GPU: ERROR: Need GL_ARB_framebuffer_object for multiple render targets.\n"
               "GPU: Does your video card support OpenGL 3.0?");
         success = false;
      }
      if (!common_gl_extensions_supports("GL_ARB_vertex_array_object"))
      {
         /* in place of the many functions that set pointers; GLES 3 requires it */
         config_alert("GPU: OGL ERROR: Need GL_ARB_vertex_array_object.\n"
               "GPU: Does your video card support OpenGL 3.0?");
         success = false;
      }
      if (!common_gl_extensions_supports("GL_ARB_map_buffer_range"))
      {
         /* OpenGL 3's buffer mapping, to stream; OpenGL 2's is not in GLES 3 */
         config_alert("GPU: OGL ERROR: Need GL_ARB_map_buffer_range.\n"
               "GPU: Does your video card support OpenGL 3.0?");
         success = false;
      }
      if (!common_gl_extensions_supports("GL_ARB_uniform_buffer_object"))
      {
         /* the constants stay as they are when the shaders change, and stream well */
         config_alert("GPU: OGL ERROR: Need GL_ARB_uniform_buffer_object.\n"
               "GPU: Does your video card support OpenGL 3.1?");
         success = false;
      }
      else if (driver_has_bug(DRIVER_BUG_BROKEN_UBO))
      {
         config_alert("Buggy GPU driver detected.\n"
               "Please either install the closed-source GPU driver or update your Mesa 3D "
               "version.");
         success = false;
      }
      if (!common_gl_extensions_supports("GL_ARB_sampler_objects"))
      {
         /* the highest requirement by far, which no driver seems to lack */
         config_alert("GPU: OGL ERROR: Need GL_ARB_sampler_objects.\n"
               "GPU: Does your video card support OpenGL 3.3?");
         success = false;
      }
   }

   info->bSupportsDualSourceBlend = common_gl_extensions_supports("GL_ARB_blend_func_extended")
      || common_gl_extensions_supports("GL_EXT_blend_func_extended");
   info->bSupportsPrimitiveRestart = !driver_has_bug(DRIVER_BUG_PRIMITIVE_RESTART)
      && (gl_version >= 310 || common_gl_extensions_supports("GL_NV_primitive_restart"));
   info->bSupportsGSInstancing = common_gl_extensions_supports("GL_ARB_gpu_shader5");
   info->bSupportsSSAA         = common_gl_extensions_supports("GL_ARB_gpu_shader5")
      && common_gl_extensions_supports("GL_ARB_sample_shading");
   info->bSupportsGeometryShaders = gl_version >= 320
      && !driver_has_bug(DRIVER_BUG_BROKEN_GEOMETRY_SHADERS);
   info->bSupportsPaletteConversion =
      common_gl_extensions_supports("GL_ARB_texture_buffer_object")
      || common_gl_extensions_supports("GL_OES_texture_buffer")
      || common_gl_extensions_supports("GL_EXT_texture_buffer");
   info->bSupportsClipControl    = common_gl_extensions_supports("GL_ARB_clip_control");
   config->bSupportsCopySubImage = (common_gl_extensions_supports("GL_ARB_copy_image")
         || common_gl_extensions_supports("GL_NV_copy_image")
         || common_gl_extensions_supports("GL_EXT_copy_image")
         || common_gl_extensions_supports("GL_OES_copy_image"))
      && !driver_has_bug(DRIVER_BUG_BROKEN_COPYIMAGE);
   config->bSupportsTextureSubImage = common_gl_extensions_supports("ARB_get_texture_sub_image");

   /* desktop OpenGL has the binding layout with 420pack; OpenGL ES 3.1 has it by itself */
   info->bSupportsBindingLayout =
      common_gl_extensions_supports("GL_ARB_shading_language_420pack");

   /* clip distances are of no use with no way to clamp the depth range */
   info->bSupportsDepthClamp = common_gl_extensions_supports("GL_ARB_depth_clamp");

   /* desktop OpenGL has bitfields and samplers indexed at run time with shader5; OpenGL ES 3.1
    * has them by itself */
   info->bSupportsBitfield               = common_gl_extensions_supports("GL_ARB_gpu_shader5");
   info->bSupportsDynamicSamplerIndexing = common_gl_extensions_supports("GL_ARB_gpu_shader5");

   config->bIsES                 = is_gles;
   supports_glsl_cache           = common_gl_extensions_supports("GL_ARB_get_program_binary");
   config->bSupportsGLPinnedMemory = common_gl_extensions_supports("GL_AMD_pinned_memory");
   config->bSupportsGLSync       = common_gl_extensions_supports("GL_ARB_sync");
   config->bSupportsGLBaseVertex =
      common_gl_extensions_supports("GL_ARB_draw_elements_base_vertex")
      || common_gl_extensions_supports("GL_EXT_draw_elements_base_vertex")
      || common_gl_extensions_supports("GL_OES_draw_elements_base_vertex");
   config->bSupportsGLBufferStorage = common_gl_extensions_supports("GL_ARB_buffer_storage")
      || common_gl_extensions_supports("GL_EXT_buffer_storage");
   config->bSupportsMSAA = common_gl_extensions_supports("GL_ARB_texture_multisample");
   config->bSupportsParallelShaderCompile = parallel_compile_enable(context);
   config->bSupportViewportFloat = common_gl_extensions_supports("GL_ARB_viewport_array");
   config->bSupportsDebug        = common_gl_extensions_supports("GL_KHR_debug")
      || common_gl_extensions_supports("GL_ARB_debug_output");
   config->bSupportsTextureStorage = common_gl_extensions_supports("GL_ARB_texture_storage");
   config->SupportedMultisampleTexStorage = OGL_MS_TEX_STORAGE_NONE;
   config->bSupportsImageLoadStore =
      common_gl_extensions_supports("GL_ARB_shader_image_load_store");
   config->bSupportsConservativeDepth =
      common_gl_extensions_supports("GL_ARB_conservative_depth");
   config->bSupportsAniso = common_gl_extensions_supports("GL_EXT_texture_filter_anisotropic");
   info->bSupportsComputeShaders = common_gl_extensions_supports("GL_ARB_compute_shader");
   info->bSupportsST3CTextures   =
      common_gl_extensions_supports("GL_EXT_texture_compression_s3tc");
   info->bSupportsBPTCTextures   =
      common_gl_extensions_supports("GL_ARB_texture_compression_bptc");
   info->bSupportsCoarseDerivatives =
      common_gl_extensions_supports("GL_ARB_derivative_control") || gl_version >= 450;
   info->bSupportsTextureQueryLevels =
      common_gl_extensions_supports("GL_ARB_texture_query_levels") || gl_version >= 430;

   if (common_gl_extensions_supports("GL_ARB_shader_storage_buffer_object"))
   {
      GLint fs = 0;
      GLint vs = 0;
      glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &fs);
      glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &vs);
      info->bSupportsFragmentStoresAndAtomics = fs >= 1;
      info->bSupportsVSLinePointExpand        = vs >= 1;
   }
   else
   {
      info->bSupportsFragmentStoresAndAtomics = false;
      info->bSupportsVSLinePointExpand        = false;
   }

   if (common_gl_extensions_supports("GL_EXT_shader_framebuffer_fetch"))
      config->SupportedFramebufferFetch = OGL_ES_FB_FETCH_EXT;
   else if (common_gl_extensions_supports("GL_ARM_shader_framebuffer_fetch"))
      config->SupportedFramebufferFetch = OGL_ES_FB_FETCH_ARM;
   else
      config->SupportedFramebufferFetch = OGL_ES_FB_FETCH_NONE;
   info->bSupportsFramebufferFetch = config->SupportedFramebufferFetch != OGL_ES_FB_FETCH_NONE;

   if (is_gles)
   {
      config->SupportedESPointSize =
         common_gl_extensions_supports("GL_OES_geometry_point_size") ? OGL_ES_POINT_SIZE_OES :
         common_gl_extensions_supports("GL_EXT_geometry_point_size") ? OGL_ES_POINT_SIZE_EXT :
         OGL_ES_POINT_SIZE_NONE;
      config->SupportedESTextureBuffer =
         common_gl_extensions_supports("VERSION_GLES_3_2") ? OGL_ES_TEXBUF_CORE :
         common_gl_extensions_supports("GL_OES_texture_buffer") ? OGL_ES_TEXBUF_OES :
         common_gl_extensions_supports("GL_EXT_texture_buffer") ? OGL_ES_TEXBUF_EXT :
         OGL_ES_TEXBUF_NONE;

      supports_glsl_cache      = true;
      config->bSupportsGLSync  = true;

      /* until there is an extension to clamp depth, which GL_EXT_clip_cull_distance is of no
       * use without */
      info->bSupportsDepthClamp = false;
      /* GLES has no logic operations */
      info->bSupportsLogicOp = false;
      /* glReadPixels reads colours only; ARB_get_texture_sub_image, where there is (unlikely,
       * NVIDIA apart), reads depth */
      info->bSupportsDepthReadback = config->bSupportsTextureSubImage;
      /* GLES has no GL_TEXTURE_LOD_BIAS */
      info->bSupportsLodBiasInSampler = false;

      if (gl_version == 300)
      {
         config->eSupportedGLSLVersion   = OGL_GLSL_ES_300;
         config->bSupportsAEP            = false;
         config->bSupportsTextureStorage = true;
         info->bSupportsGeometryShaders  = false;
      }
      else if (gl_version == 310)
      {
         config->eSupportedGLSLVersion = OGL_GLSL_ES_310;
         config->bSupportsAEP          =
            common_gl_extensions_supports("GL_ANDROID_extension_pack_es31a");
         info->bSupportsBindingLayout    = true;
         config->bSupportsImageLoadStore = true;
         info->bSupportsGeometryShaders  = config->bSupportsAEP;
         info->bSupportsComputeShaders   = true;
         info->bSupportsGSInstancing     = info->bSupportsGeometryShaders
            && config->SupportedESPointSize != OGL_ES_POINT_SIZE_NONE;
         info->bSupportsSSAA                     = config->bSupportsAEP;
         info->bSupportsFragmentStoresAndAtomics = true;
         config->bSupportsMSAA                   = true;
         config->bSupportsTextureStorage         = true;
         if (common_gl_extensions_supports("GL_OES_texture_storage_multisample_2d_array"))
            config->SupportedMultisampleTexStorage = OGL_MS_TEX_STORAGE_OES;
         info->bSupportsBitfield               = true;
         info->bSupportsDynamicSamplerIndexing = config->bSupportsAEP;
      }
      else
      {
         config->eSupportedGLSLVersion = OGL_GLSL_ES_320;
         config->bSupportsAEP          =
            common_gl_extensions_supports("GL_ANDROID_extension_pack_es31a");
#if defined(HAS_OPENGL) && defined(__WEBOS__)
         info->bSupportsBindingLayout = libretro_options_get_cached_bool(
               libretro_option_retroarch_core_supports_binding_layout, true);
#else
         info->bSupportsBindingLayout = true;
#endif
         config->bSupportsImageLoadStore = true;
         info->bSupportsGeometryShaders  = true;
         info->bSupportsComputeShaders   = true;
         info->bSupportsGSInstancing     =
            config->SupportedESPointSize != OGL_ES_POINT_SIZE_NONE;
         info->bSupportsPaletteConversion        = true;
         info->bSupportsSSAA                     = true;
         info->bSupportsFragmentStoresAndAtomics = true;
#if defined(HAS_OPENGL) && defined(__WEBOS__)
         config->bSupportsCopySubImage = libretro_options_get_cached_bool(
               libretro_option_retroarch_core_supports_copy_sub_image, true);
         config->bSupportsGLBaseVertex = libretro_options_get_cached_bool(
               libretro_option_retroarch_core_supports_gl_base_vertex, true);
#else
         config->bSupportsCopySubImage = true;
         config->bSupportsGLBaseVertex = true;
#endif
         config->bSupportsDebug                 = true;
         config->bSupportsMSAA                  = true;
         config->bSupportsTextureStorage        = true;
         config->SupportedMultisampleTexStorage = OGL_MS_TEX_STORAGE_CORE;
         info->bSupportsBitfield                = true;
         info->bSupportsDynamicSamplerIndexing  = true;
         info->bSupportsSettingObjectNames      = true;
      }
   }
   else
   {
      if (common_gl_extensions_supports("GL_ARB_texture_storage_multisample"))
         config->SupportedMultisampleTexStorage = OGL_MS_TEX_STORAGE_CORE;

      if (gl_version < 300)
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "GPU: OGL ERROR: Need at least GLSL 1.30\n"
               "GPU: Does your video card support OpenGL 3.0?\n"
               "GPU: Your driver supports GLSL %s",
               (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));
         success = false;
      }
      else if (gl_version == 300 || gl_version == 310)
      {
         /* the layout keyword and geometry shaders come with GLSL 1.50 */
         config->eSupportedGLSLVersion      = gl_version == 300 ? OGL_GLSL_130 : OGL_GLSL_140;
         config->bSupportsImageLoadStore    = false;
         config->bSupportsConservativeDepth = false;
         info->bSupportsGeometryShaders     = false;
      }
      else if (gl_version == 320)
         config->eSupportedGLSLVersion = OGL_GLSL_150;
      else if (gl_version == 330)
      {
         config->eSupportedGLSLVersion           = OGL_GLSL_330;
         config->bSupportsExplicitLayoutInShader =
            common_gl_extensions_supports("GL_ARB_explicit_attrib_location");
      }
      else if (gl_version >= 430)
      {
         /* GL_SHADING_LANGUAGE_VERSION is what should be read */
         config->eSupportedGLSLVersion = gl_version >= 450 ? OGL_GLSL_450 : OGL_GLSL_430;
         config->bSupportsTextureStorage         = true;
         config->SupportedMultisampleTexStorage  = OGL_MS_TEX_STORAGE_CORE;
         config->bSupportsImageLoadStore         = true;
         config->bSupportsExplicitLayoutInShader = true;
         info->bSupportsSSAA                     = true;
         info->bSupportsSettingObjectNames       = true;
         /* in OpenGL 4.3 itself */
         info->bSupportsComputeShaders = true;
         if (gl_version >= 450)
            config->bSupportsTextureSubImage = true;
      }
      else
      {
         config->eSupportedGLSLVersion = OGL_GLSL_400;
         info->bSupportsSSAA           = true;
         if (gl_version == 420)
         {
            /* in OpenGL 4.2 itself */
            config->bSupportsTextureStorage = true;
            config->bSupportsImageLoadStore = true;
         }
      }

      /* desktop OpenGL cannot have the Android extension pack */
      config->bSupportsAEP = false;

      /* for a shader to set gl_PointSize, which GLES lets it by itself */
      glEnable(GL_PROGRAM_POINT_SIZE);
   }

   /* in every GLES with geometry shaders, and from 4.3 */
   info->bSupportsGLLayerInFS = info->bSupportsGeometryShaders
      && config->eSupportedGLSLVersion >= OGL_GLSL_430;

   info->bSupportsBBox = info->bSupportsFragmentStoresAndAtomics;

   /* either tests depth early: what PixelShaderGen says of them */
   info->bSupportsEarlyZ = config->bSupportsImageLoadStore || config->bSupportsConservativeDepth;

   info->AAModes = backend_aa_mode_bit(1);
   if (config->bSupportsMSAA)
   {
      if (common_gl_extensions_supports("VERSION_4_2")
            || common_gl_extensions_supports("VERSION_GLES_3"))
         /* those the EFB's colour format has, which its depth is made with too.
          * GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES is the same number. */
         info->AAModes = format_aa_modes(GFX_TEXFMT_RGBA8);
      else
      {
         /* glGetInternalformativ is said to give the least of GL_MAX_SAMPLES and
          * GL_MAX_COLOR_TEXTURE_SAMPLES at least. GL_MAX_SAMPLES is in the GL 3.1 specification
          * and in GL_ARB_texture_multisample, which is written against it. */
         GLint max_color_samples = 0;
         GLint max_samples       = 0;
         uint32_t supported;
         glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &max_color_samples);
         glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
         for (supported = (uint32_t)MIN(max_samples, max_color_samples); supported > 1;
               supported /= 2)
            info->AAModes |= backend_aa_mode_bit(supported);
      }
   }

   helper_invocation = is_gles ? config->eSupportedGLSLVersion >= OGL_GLSL_ES_320 :
      config->eSupportedGLSLVersion >= OGL_GLSL_450;
   config->bSupportsKHRShaderSubgroup = common_gl_extensions_supports("GL_KHR_shader_subgroup")
      && helper_invocation;
   if (config->bSupportsKHRShaderSubgroup)
   {
      /* basic, arithmetic and ballot */
      GLint features = 0;
      glGetIntegerv(GL_SUBGROUP_SUPPORTED_FEATURES_KHR, &features);
      if (~features & (GL_SUBGROUP_FEATURE_BASIC_BIT_KHR | GL_SUBGROUP_FEATURE_ARITHMETIC_BIT_KHR
               | GL_SUBGROUP_FEATURE_BALLOT_BIT_KHR))
         config->bSupportsKHRShaderSubgroup = false;
   }

   /* textures are decoded on the GPU with texel buffers, image load and store and compute
    * shaders, which GL 4.3 and GLES 3.1 have also where the driver lists no extension */
   info->bSupportsGPUTextureDecoding = info->bSupportsPaletteConversion
      && info->bSupportsComputeShaders && config->bSupportsImageLoadStore;

   /* programs are compiled on the frontend's context alone: the core makes none of its own */
   info->bSupportsBackgroundCompiling = false;

   /* program binaries are in GL 4.1, ARB_get_program_binary and ES 3, of no use where the
    * driver has no format for them */
   if (supports_glsl_cache)
   {
      GLint num_formats = 0;
      glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &num_formats);
      supports_glsl_cache = num_formats > 0;
   }
   info->bSupportsPipelineCacheData = supports_glsl_cache;

   glGetIntegerv(GL_SAMPLES, &samples);
   if (samples > 1)
   {
      /* a multisampled default framebuffer, which glBlitFramebuffer does not work with and
       * nothing is drawn into: only where the driver forces it */
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "The graphics driver is forcibly enabling anti-aliasing for Dolphin. You need to "
            "turn this off in the graphics driver's settings in order for Dolphin to work.\n\n"
            "(MSAA with %d samples found on default framebuffer)", samples);
      success = false;
   }

   if (!success)
      return false;

   video_config_verify_validity(&g_Config);
   g_ActiveConfig = g_Config;

   core_display_message("Video Info: %s, %s, %s", config->gl_vendor, config->gl_renderer,
         config->gl_version);
   if (!config->bSupportsGLBufferStorage && !config->bSupportsGLPinnedMemory)
   {
      core_display_message("%s", is_gles ?
            "Your OpenGL driver does not support EXT_buffer_storage." :
            "Your OpenGL driver does not support ARB_buffer_storage.");
      core_display_message("This device's performance may be poor.");
   }

   common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__, "Video Info: %s, %s, %s",
         config->gl_vendor, config->gl_renderer, config->gl_version);

   snprintf(missing, sizeof(missing), "%s%s%s%s%s%s%s%s%s%s%s%s%s%s",
         info->bSupportsDualSourceBlend ? "" : "DualSourceBlend ",
         info->bSupportsPrimitiveRestart ? "" : "PrimitiveRestart ",
         info->bSupportsEarlyZ ? "" : "EarlyZ ",
         config->bSupportsGLPinnedMemory ? "" : "PinnedMemory ",
         supports_glsl_cache ? "" : "ShaderCache ",
         config->bSupportsGLBaseVertex ? "" : "BaseVertex ",
         config->bSupportsGLBufferStorage ? "" : "BufferStorage ",
         config->bSupportsGLSync ? "" : "Sync ",
         config->bSupportsMSAA ? "" : "MSAA ",
         info->bSupportsSSAA ? "" : "SSAA ",
         info->bSupportsGSInstancing ? "" : "GSInstancing ",
         info->bSupportsClipControl ? "" : "ClipControl ",
         config->bSupportsCopySubImage ? "" : "CopyImageSubData ",
         info->bSupportsDepthClamp ? "" : "DepthClamp ");
   if (!missing[0])
      common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "All used OGL Extensions are available.");
   else
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Missing OGL Extensions: %s", missing);
   return true;
}

bool ogl_fill_backend_info(const gl_context_t *context)
{
   backend_info_t *info = &g_backend_info;
   GLint vertex_attribs = 0;
   GLint max_texture_size = 0;

   if (!common_gl_extensions_init(context))
   {
      /* every draw is of shaders, which OpenGL 2.0 has and no extension gives */
      config_alert("GPU: OGL ERROR: Does your video card support OpenGL 2.0?");
      return false;
   }
   if (common_gl_extensions_version() < 300)
   {
      /* integer vertex attributes are set with a function of OpenGL 3 */
      config_alert("GPU: OGL ERROR: Need OpenGL version 3.\n"
            "GPU: Does your video card support OpenGL 3?");
      return false;
   }

   info->api_type                           = API_TYPE_OPENGL;
   info->MaxTextureSize                     = 16384;
   info->bUsesLowerLeftOrigin               = true;
   info->bSupportsExclusiveFullscreen       = false;
   info->bSupportsGeometryShaders           = true;
   info->bSupportsComputeShaders            = false;
   info->bSupports3DVision                  = false;
   info->bSupportsSSAA                      = true;
   info->bSupportsReversedDepthRange        = true;
   info->bSupportsLogicOp                   = true;
   info->bSupportsMultithreading            = false;
   info->bSupportsCopyToVram                = true;
   info->bSupportsLargePoints               = true;
   info->bSupportsDepthReadback             = true;
   info->bSupportsPartialDepthCopies        = true;
   info->bSupportsShaderBinaries            = false;
   info->bSupportsPipelineCacheData         = false;
   info->bSupportsLodBiasInSampler          = true;
   info->bSupportsPartialMultisampleResolve = true;
   /* a vertex array is what a pipeline's vertex input would be */
   info->bSupportsDynamicVertexLoader = false;

   info->bSupportsGPUTextureDecoding = true;
   info->bSupportsBBox               = true;

   /* until the context is asked (ogl_populate_config) */
   info->bSupportsDualSourceBlend    = true;
   info->bSupportsPrimitiveRestart   = true;
   info->bSupportsPaletteConversion  = true;
   info->bSupportsClipControl        = true;
   info->bSupportsDepthClamp         = true;
   info->bSupportsST3CTextures       = false;
   info->bSupportsBPTCTextures       = false;
   info->bSupportsCoarseDerivatives  = false;
   info->bSupportsTextureQueryLevels = false;
   info->bSupportsSettingObjectNames = false;

   info->bUsesExplictQuadBuffering = true;
   info->num_adapters              = 0;

   /* 1 is no anti-aliasing, as Direct3D has it */
   info->AAModes = backend_aa_mode_bit(1) | backend_aa_mode_bit(2) | backend_aa_mode_bit(4)
      | backend_aa_mode_bit(8);

   glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &vertex_attribs);
   if (vertex_attribs < 16)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "GPU: OGL ERROR: Number of attributes %d not enough.\n"
            "GPU: Does your video card support OpenGL 2.x?", vertex_attribs);
      return false;
   }

   glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
   info->MaxTextureSize = (uint32_t)max_texture_size;
   if (max_texture_size < 1024)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "GL_MAX_TEXTURE_SIZE is %d - must be at least 1024.", max_texture_size);
      return false;
   }

   /* false where the context lacks an extension the calls to come would crash without */
   return ogl_populate_config(context);
}
