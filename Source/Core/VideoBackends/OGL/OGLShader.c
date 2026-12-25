/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "VideoBackends/OGL/OGLShader.h"

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/Version.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/VideoConfigC.h"

static char s_header[4096];
static size_t s_header_len;
static GLuint s_current_program;
static retro_atomic_64_t s_shader_counter;

/* ---- the header */

static const char *glsl_version_string(void)
{
   static const char *const versions[] = {
      "#version 130", "#version 140", "#version 150", "#version 330", "#version 400",
      "#version 430", "#version 450", "#version 300 es", "#version 310 es", "#version 320 es"
   };
   return versions[g_ogl_config.eSupportedGLSLVersion];
}

/* The context's GLSL as a version number; *es for GLSL ES */
static unsigned glsl_version_number(bool *es)
{
   static const unsigned numbers[] = {130, 140, 150, 330, 400, 430, 450, 300, 310, 320};
   const enum ogl_glsl_version v = g_ogl_config.eSupportedGLSLVersion;
   *es = v >= OGL_GLSL_ES_300;
   return numbers[v];
}

void ogl_shaders_create_header(void)
{
   const enum ogl_glsl_version v = g_ogl_config.eSupportedGLSLVersion;
   const bool is_glsles          = v >= OGL_GLSL_ES_300;
   /* sampler2DMSArray is a reserved word in GLSL ES 3.0 and 3.1, and there in 3.2 and with
    * GL_OES_texture_storage_multisample_2d_array for 3.1:
    * https://bugs.dolphin-emu.org/issues/13198 */
   const bool multisample_array_precision = v >= OGL_GLSL_ES_320
      || g_ogl_config.SupportedMultisampleTexStorage != OGL_MS_TEX_STORAGE_NONE;
   const char *es_point_size  = "";
   const char *es_texbuf      = "";
   const char *earlyz         = "";
   const char *fb_fetch       = "";
   const char *subgroup       = "";
   const char *locations;
   const char *bindings;
   int len;

   if (g_ogl_config.SupportedESPointSize == OGL_ES_POINT_SIZE_OES)
      es_point_size = "#extension GL_OES_geometry_point_size : enable";
   else if (g_ogl_config.SupportedESPointSize == OGL_ES_POINT_SIZE_EXT)
      es_point_size = "#extension GL_EXT_geometry_point_size : enable";

   if (g_ogl_config.SupportedESTextureBuffer == OGL_ES_TEXBUF_EXT)
      es_texbuf = "#extension GL_EXT_texture_buffer : enable";
   else if (g_ogl_config.SupportedESTextureBuffer == OGL_ES_TEXBUF_OES)
      es_texbuf = "#extension GL_OES_texture_buffer : enable";

   if (g_backend_info.bSupportsEarlyZ)
   {
      if (g_ogl_config.bSupportsImageLoadStore)
         earlyz = "#define FORCE_EARLY_Z layout(early_fragment_tests) in\n";
      else if (g_ogl_config.bSupportsConservativeDepth)
         /* what PixelShaderGen says of this way */
         earlyz = "#define FORCE_EARLY_Z layout(depth_unchanged) out float gl_FragDepth\n"
            "#extension GL_ARB_conservative_depth : enable\n";
   }

   if (g_ogl_config.SupportedFramebufferFetch == OGL_ES_FB_FETCH_EXT)
      fb_fetch = "#extension GL_EXT_shader_framebuffer_fetch: enable\n"
         "#define FRAGMENT_INOUT inout";
   else if (g_ogl_config.SupportedFramebufferFetch == OGL_ES_FB_FETCH_ARM)
      fb_fetch = "#extension GL_ARM_shader_framebuffer_fetch: enable\n"
         "#define FB_FETCH_VALUE gl_LastFragColorARM\n"
         "#define FRAGMENT_INOUT out";

   /* attributes and outputs where the layouts place them, and the rest where they bind it */
   if (g_backend_info.bSupportsBindingLayout && g_ogl_config.bSupportsExplicitLayoutInShader)
      locations = "#extension GL_ARB_explicit_attrib_location : enable\n"
         "#define ATTRIBUTE_LOCATION(x) layout(location = x)\n"
         "#define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)\n"
         "#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)\n";
   else
      locations = "#define ATTRIBUTE_LOCATION(x)\n"
         "#define FRAGMENT_OUTPUT_LOCATION(x)\n"
         "#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y)\n";
   if (g_backend_info.bSupportsBindingLayout)
      bindings = "#define UBO_BINDING(packing, x) layout(packing, binding = x)\n"
         "#define SAMPLER_BINDING(x) layout(binding = x)\n"
         "#define TEXEL_BUFFER_BINDING(x) layout(binding = x)\n"
         "#define SSBO_BINDING(x) layout(std430, binding = x)\n"
         "#define IMAGE_BINDING(format, x) layout(format, binding = x)\n";
   else
      bindings = "#define UBO_BINDING(packing, x) layout(packing)\n"
         "#define SAMPLER_BINDING(x)\n"
         "#define TEXEL_BUFFER_BINDING(x)\n"
         "#define SSBO_BINDING(x) layout(std430)\n"
         "#define IMAGE_BINDING(format, x) layout(format)\n";

   if (g_ogl_config.bSupportsKHRShaderSubgroup)
      subgroup = "\n"
         "#extension GL_KHR_shader_subgroup_basic : enable\n"
         "#extension GL_KHR_shader_subgroup_arithmetic : enable\n"
         "#extension GL_KHR_shader_subgroup_ballot : enable\n"
         "#define SUPPORTS_SUBGROUP_REDUCTION 1\n"
         "#define IS_HELPER_INVOCATION gl_HelperInvocation\n"
         "#define IS_FIRST_ACTIVE_INVOCATION (subgroupElect())\n"
         "#define SUBGROUP_MIN(value) value = subgroupMin(value)\n"
         "#define SUBGROUP_MAX(value) value = subgroupMax(value)\n";

   len = snprintf(s_header, sizeof(s_header),
         "%s\n"
         "%s\n" /* uniform blocks */
         "%s\n" /* early z */
         "%s\n" /* 420pack */
         "%s\n" /* multisampling */
         "%s%s\n" /* where the inputs, the outputs and the samplers are bound */
         "#define VARYING_LOCATION(x)\n\n"
         "%s\n" /* storage buffers */
         "%s\n" /* shader5 */
         "%s\n" /* shading by sample */
         "%s\n" /* a geometry stage's point size */
         "%s\n" /* the Android extension pack */
         "%s\n" /* texture buffers */
         "%s\n" /* and GLSL ES's */
         "%s\n" /* GLSL ES's dual source blending */
         "%s\n" /* image load and store */
         "%s\n" /* framebuffer fetch */
         "%s\n" /* subgroups */
         "%s\n" /* derivative control */
         "%s\n" /* query levels */
         "%s\n" /* OES multisample texture storage */
         /* GLSL ES's precisions */
         "%s\n"
         "%s\n"
         "%s\n"
         "%s\n"
         "%s\n"
         "%s\n"
         /* the generators write HLSL's names */
         "#define API_OPENGL 1\n"
         "#define float2 vec2\n"
         "#define float3 vec3\n"
         "#define float4 vec4\n"
         "#define uint2 uvec2\n"
         "#define uint3 uvec3\n"
         "#define uint4 uvec4\n"
         "#define int2 ivec2\n"
         "#define int3 ivec3\n"
         "#define int4 ivec4\n"
         "#define frac fract\n"
         "#define lerp mix\n",
         glsl_version_string(),
         v < OGL_GLSL_140 ? "#extension GL_ARB_uniform_buffer_object : enable" : "",
         earlyz,
         g_backend_info.bSupportsBindingLayout && v < OGL_GLSL_ES_310 ?
            "#extension GL_ARB_shading_language_420pack : enable" : "",
         g_ogl_config.bSupportsMSAA && v < OGL_GLSL_150 ?
            "#extension GL_ARB_texture_multisample : enable" : "",
         locations,
         bindings,
         !is_glsles && g_backend_info.bSupportsFragmentStoresAndAtomics ?
            "#extension GL_ARB_shader_storage_buffer_object : enable" : "",
         v < OGL_GLSL_400 && g_backend_info.bSupportsGSInstancing ?
            "#extension GL_ARB_gpu_shader5 : enable" : "",
         v < OGL_GLSL_400 && g_backend_info.bSupportsSSAA ?
            "#extension GL_ARB_sample_shading : enable" : "",
         es_point_size,
         g_ogl_config.bSupportsAEP ? "#extension GL_ANDROID_extension_pack_es31a : enable" : "",
         v < OGL_GLSL_140 && g_backend_info.bSupportsPaletteConversion ?
            "#extension GL_ARB_texture_buffer_object : enable" : "",
         es_texbuf,
         is_glsles && g_backend_info.bSupportsDualSourceBlend ?
            "#extension GL_EXT_blend_func_extended : enable" : "",
         g_ogl_config.bSupportsImageLoadStore
            && ((!is_glsles && v < OGL_GLSL_430) || (is_glsles && v < OGL_GLSL_ES_310)) ?
            "#extension GL_ARB_shader_image_load_store : enable" : "",
         fb_fetch,
         subgroup,
         g_backend_info.bSupportsCoarseDerivatives ?
            "#extension GL_ARB_derivative_control : enable" : "",
         g_backend_info.bSupportsTextureQueryLevels ?
            "#extension GL_ARB_texture_query_levels : enable" : "",
         /* GL_ARB_texture_storage_multisample changes nothing in GLSL and has no #extension;
          * on GLES 3.1 sampler2DMSArray is a reserved word without this one */
         g_ogl_config.SupportedMultisampleTexStorage == OGL_MS_TEX_STORAGE_OES ?
            "#extension GL_OES_texture_storage_multisample_2d_array : enable" : "",
         is_glsles ? "precision highp float;" : "",
         is_glsles ? "precision highp int;" : "",
         is_glsles ? "precision highp sampler2DArray;" : "",
         is_glsles && g_backend_info.bSupportsPaletteConversion ?
            "precision highp usamplerBuffer;" : "",
         multisample_array_precision ? "precision highp sampler2DMSArray;" : "",
         v >= OGL_GLSL_ES_310 ? "precision highp image2DArray;" : "");
   if (len < 0 || (size_t)len >= sizeof(s_header))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "The shaders' header does not fit");
      len = 0;
   }
   s_header[len] = '\0';
   s_header_len  = (size_t)len;
}

/* ---- what the driver said */

static const char *backend_display_name(void)
{
   return g_ogl_config.bIsES ? "OpenGL ES" : "OpenGL";
}

/* The end of every dump */
static void dump_finish(RFILE *file, const char *info_log, size_t log_len)
{
   const char *revision = common_scm_rev_str();
   const char *name     = backend_display_name();
   rfile_write(file, info_log, log_len);
   rfile_write(file, "\nDolphin Version: ", 18);
   rfile_write(file, revision, strlen(revision));
   rfile_write(file, "\nVideo Backend: ", 16);
   rfile_write(file, name, strlen(name));
   rfile_close(file);
}

static void dump_stage(RFILE *file, const char *code, size_t len)
{
   if (!len)
      return;
   rfile_write(file, s_header, s_header_len);
   rfile_write(file, code, len);
   rfile_write(file, "\n", 1);
}

static bool shader_check_compile(GLuint id, GLenum type, const char *code, size_t code_len)
{
   GLint status   = GL_FALSE;
   GLsizei length = 0;
   const char *prefix = "";
   char *info_log;

   glGetShaderiv(id, GL_COMPILE_STATUS, &status);
   glGetShaderiv(id, GL_INFO_LOG_LENGTH, &length);
   if (status == GL_TRUE && length <= 1)
      return true;

   info_log = (char*)calloc(1, (size_t)(length > 0 ? length : 0) + 1);
   if (!info_log)
      return status == GL_TRUE;
   glGetShaderInfoLog(id, length, &length, info_log);

   switch (type)
   {
      case GL_VERTEX_SHADER:
         prefix = "vs";
         break;
      case GL_GEOMETRY_SHADER:
         prefix = "gs";
         break;
      case GL_FRAGMENT_SHADER:
         prefix = "ps";
         break;
      case GL_COMPUTE_SHADER:
         prefix = "cs";
         break;
   }

   if (status != GL_TRUE)
   {
      char filename[PATH_MAX_LENGTH];
      RFILE *file;
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "%s failed compilation:\n%s", prefix, info_log);

      shader_dump_path(filename, sizeof(filename), prefix);
      common_file_create_full_path(filename);
      file = rfile_open(filename, "wb");
      rfile_write(file, s_header, s_header_len);
      rfile_write(file, code, code_len);
      dump_finish(file, info_log, strlen(info_log));

      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to compile %s shader: %s\nDebug info (%s, %s, %s):\n%s", prefix, filename,
            g_ogl_config.gl_vendor, g_ogl_config.gl_renderer, g_ogl_config.gl_version,
            info_log);
      free(info_log);
      return false;
   }

   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "%s compiled with warnings:\n%s", prefix, info_log);
   free(info_log);
   return true;
}

/* Whether a program linked, with what the driver said logged, and kept with its count stages'
 * text where it did not */
static bool program_check_link(GLuint id, const char *const *codes, const size_t *lens,
      int count)
{
   GLint status   = GL_FALSE;
   GLsizei length = 0;
   char *info_log;
   int i;

   glGetProgramiv(id, GL_LINK_STATUS, &status);
   glGetProgramiv(id, GL_INFO_LOG_LENGTH, &length);
   if (status == GL_TRUE && length <= 1)
      return true;

   info_log = (char*)calloc(1, (size_t)(length > 0 ? length : 0) + 1);
   if (!info_log)
      return status == GL_TRUE;
   glGetProgramInfoLog(id, length, &length, info_log);

   if (status != GL_TRUE)
   {
      char filename[PATH_MAX_LENGTH];
      RFILE *file;
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Program failed linking:\n%s", info_log);

      shader_dump_path(filename, sizeof(filename), "p");
      common_file_create_full_path(filename);
      file = rfile_open(filename, "wb");
      for (i = 0; i < count; i++)
         dump_stage(file, codes[i], lens[i]);
      dump_finish(file, info_log, strlen(info_log));

      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to link shaders: %s\nDebug info (%s, %s, %s):\n%s", filename,
            g_ogl_config.gl_vendor, g_ogl_config.gl_renderer, g_ogl_config.gl_version,
            info_log);
      free(info_log);
      return false;
   }

   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Program linked with warnings:\n%s", info_log);
   free(info_log);
   return true;
}

bool ogl_program_check_link(GLuint id, const ogl_shader_t *vertex, const ogl_shader_t *geometry,
      const ogl_shader_t *pixel)
{
   const ogl_shader_t *stages[3];
   const char *codes[3];
   size_t lens[3];
   int i;
   stages[0] = vertex;
   stages[1] = geometry;
   stages[2] = pixel;
   for (i = 0; i < 3; i++)
   {
      codes[i] = stages[i] ? shader_text_data(&stages[i]->source) : "";
      lens[i]  = stages[i] ? shader_text_len(&stages[i]->source) : 0;
   }
   return program_check_link(id, codes, lens, 3);
}

/* ---- programs */

void ogl_program_use(GLuint id)
{
   if (s_current_program != id)
   {
      glUseProgram(id);
      s_current_program = id;
   }
}

void ogl_program_forget(void)
{
   s_current_program = 0;
}

void ogl_program_delete(GLuint id)
{
   if (id && s_current_program == id)
   {
      glUseProgram(0);
      s_current_program = 0;
   }
   glDeleteProgram(id);
}

void ogl_program_set_variables(GLuint id)
{
   static const char *const blocks[4] = {"PSBlock", "VSBlock", "GSBlock", "UBERBlock"};
   static const GLuint bindings[4]    = {1, 2, 4, 5};
   int i;

   /* its blocks and uniforms are set with the program in use: the one that was is again after */
   glUseProgram(id);

   for (i = 0; i < 4; i++)
   {
      const GLint block = glGetUniformBlockIndex(id, blocks[i]);
      if (block != -1)
         glUniformBlockBinding(id, block, bindings[i]);
   }

   /* the samplers, which a stage rslc prints from a build names one by one */
   for (i = 0; i < 8; i++)
   {
      char name[16];
      int location;
      snprintf(name, sizeof(name), "samp[%d]", i);
      location = glGetUniformLocation(id, name);
      if (location < 0)
      {
         snprintf(name, sizeof(name), "samp%d", i);
         location = glGetUniformLocation(id, name);
      }
      if (location >= 0)
         glUniform1i(location, i);
   }

   glUseProgram(s_current_program);
}

void ogl_program_set_bindings(GLuint id, bool is_compute)
{
   int i;
   if (!is_compute)
   {
      if (g_backend_info.bSupportsDualSourceBlend)
      {
         /* the two outputs blended of */
         glBindFragDataLocationIndexed(id, 0, 0, "ocol0");
         glBindFragDataLocationIndexed(id, 0, 1, "ocol1");
      }
      glBindAttribLocation(id, GFX_ATTRIB_POSITION, "rawpos");
      glBindAttribLocation(id, GFX_ATTRIB_POSITION_MATRIX, "posmtx");
      glBindAttribLocation(id, GFX_ATTRIB_COLOR0, "rawcolor0");
      glBindAttribLocation(id, GFX_ATTRIB_COLOR1, "rawcolor1");
      glBindAttribLocation(id, GFX_ATTRIB_NORMAL, "rawnormal");
      glBindAttribLocation(id, GFX_ATTRIB_TANGENT, "rawtangent");
      glBindAttribLocation(id, GFX_ATTRIB_BINORMAL, "rawbinormal");
   }
   for (i = 0; i < 8; i++)
   {
      /* GL copies the name */
      char name[16];
      snprintf(name, sizeof(name), "rawtex%d", i);
      glBindAttribLocation(id, (GLuint)(GFX_ATTRIB_TEXCOORD0 + i), name);
   }
}

/* ---- compiling */

/* A stage of code, after the header and prefix where with_header; 0 where it does not compile.
 * Compiled on the driver's threads, an error shows when the program links. */
static GLuint shader_compile(GLenum type, const char *code, size_t code_len, const char *prefix,
      bool with_header)
{
   const GLuint id = glCreateShader(type);
   /* the header, any prefix and the code as they are: GL takes the pieces */
   const char *src[3];
   GLint src_sizes[3];
   src[0]       = s_header;
   src[1]       = prefix;
   src[2]       = code;
   src_sizes[0] = (GLint)s_header_len;
   src_sizes[1] = (GLint)strlen(prefix);
   src_sizes[2] = (GLint)code_len;
   if (with_header)
      glShaderSource(id, 3, src, src_sizes);
   else
      glShaderSource(id, 1, src + 2, src_sizes + 2);
   glCompileShader(id);

   if (g_ogl_config.bSupportsParallelShaderCompile)
      return id;
   if (!shader_check_compile(id, type, code, code_len))
   {
      glDeleteShader(id);
      return 0;
   }
   return id;
}

/* A compute stage's program, or 0 */
static GLuint compute_program_compile(const char *code, size_t code_len, bool with_header)
{
   /* GL_ARB_compute_shader is to be enabled for drivers that have it and not GLSL 4.3, Mesa's
    * among them */
   const char *prefix = with_header && g_backend_info.bSupportsComputeShaders
      && g_ogl_config.eSupportedGLSLVersion < OGL_GLSL_430 ?
      "#extension GL_ARB_compute_shader : enable\n" : "";
   const GLuint stage = shader_compile(GL_COMPUTE_SHADER, code, code_len, prefix, with_header);
   GLuint program;
   if (!stage)
      return 0;

   program = glCreateProgram();
   glAttachShader(program, stage);
   ogl_program_set_bindings(program, true);
   glLinkProgram(program);
   /* the stage is needed no more */
   glDeleteShader(stage);

   if (!program_check_link(program, &code, &code_len, 1))
   {
      glDeleteProgram(program);
      return 0;
   }
   ogl_program_set_variables(program);
   return program;
}

/* ---- the objects */

static void ogl_shader_delete(struct gfx_shader *base)
{
   ogl_shader_t *shader = (ogl_shader_t*)base;
   if (!shader)
      return;
   shader_text_free(&shader->source);
   if (base->stage != GFX_STAGE_COMPUTE)
      glDeleteShader(shader->gl_id);
   else
      glDeleteProgram(shader->compute_program);
   free(shader);
}

/* A shader of source, compiled with the header in front where with_header. Takes the source's
 * block where it makes one, and leaves it where not. */
static struct gfx_shader *shader_create(uint32_t stage, struct shader_text *source,
      bool with_header, const char *name, size_t name_len)
{
   static const GLenum types[4] = {
      GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER, GL_COMPUTE_SHADER
   };
   const char *code      = shader_text_data(source);
   const size_t code_len = shader_text_len(source);
   const GLenum type     = types[stage & 3];
   GLuint id;
   ogl_shader_t *shader;

   if (stage != GFX_STAGE_COMPUTE)
      id = shader_compile(type, code, code_len, "", with_header);
   else
      id = compute_program_compile(code, code_len, with_header);
   if (!id)
      return NULL;

   shader = (ogl_shader_t*)malloc(sizeof(*shader));
   if (!shader)
   {
      if (stage != GFX_STAGE_COMPUTE)
         glDeleteShader(id);
      else
         glDeleteProgram(id);
      return NULL;
   }
   shader->base.stage      = stage;
   shader->id              = (uint64_t)retro_atomic_fetch_add_64(&s_shader_counter, 1) + 1;
   shader->type            = type;
   shader->gl_id           = stage != GFX_STAGE_COMPUTE ? id : 0;
   shader->compute_program = stage != GFX_STAGE_COMPUTE ? 0 : id;
   shader->source          = *source;
   shader_text_init(source, 0);

   /* GL copies the label */
   if (name_len && g_backend_info.bSupportsSettingObjectNames)
      glObjectLabel(stage != GFX_STAGE_COMPUTE ? GL_SHADER : GL_PROGRAM, id, (GLsizei)name_len,
            name);
   return &shader->base;
}

static struct gfx_shader *ogl_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_code *source, const char *name, size_t name_len)
{
   (void)self;
   /* a ShaderCode is its text (ShaderGenCommon.h) */
   return shader_create(stage, (struct shader_text*)source, true, name, name_len);
}

/* A stage fn builds by calls, printed as the context's GLSL: a whole stage, its #version its
 * own */
static struct gfx_shader *ogl_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   static const enum rslc_stage stages[4] = {
      RSLC_STAGE_VERTEX, RSLC_STAGE_GEOMETRY, RSLC_STAGE_FRAGMENT, RSLC_STAGE_COMPUTE
   };
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   struct shader_text code;
   struct gfx_shader *shader;
   unsigned flags = 0;
   bool es;
   (void)self;

   memset(&opts, 0, sizeof(opts));
   opts.version = glsl_version_number(&es);
   opts.dst     = es ? RSLC_DST_GLSL_ES : RSLC_DST_GLSL;
   opts.err     = err;
   opts.err_cap = sizeof(err);
   /* what the text's header says of the context */
   opts.fb_fetch = g_ogl_config.SupportedFramebufferFetch == OGL_ES_FB_FETCH_EXT ?
      RSLC_FB_FETCH_EXT :
      g_ogl_config.SupportedFramebufferFetch == OGL_ES_FB_FETCH_ARM ? RSLC_FB_FETCH_ARM :
      RSLC_FB_FETCH_NONE;
   opts.early_z_depth_unchanged = !g_ogl_config.bSupportsImageLoadStore
      && g_ogl_config.bSupportsConservativeDepth;
   if (g_backend_info.bSupportsBindingLayout)
      flags |= SHADER_BUILD_GL_BINDINGS;
   if (g_ogl_config.bSupportsExplicitLayoutInShader)
      flags |= SHADER_BUILD_GL_LOCATIONS;
   if (g_ogl_config.bSupportsKHRShaderSubgroup)
      flags |= SHADER_BUILD_SUBGROUP;

   if (!shader_build_compile(fn, arg, stages[stage & 3], SHADER_BUILD_OPENGL, flags, &opts,
            &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "rslc could not build a shader: %s", err);
      return NULL;
   }
   shader_text_init(&code, result.text_len + 1);
   shader_text_putn(&code, result.text, result.text_len);
   shader_arena_blob_release(result.blob);

   shader = shader_create(stage, &code, false, name, name_len);
   if (!shader)
      shader_text_free(&code);
   return shader;
}

static struct gfx_shader *ogl_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   (void)self;
   (void)stage;
   (void)data;
   (void)length;
   (void)name;
   (void)name_len;
   return NULL;
}

void ogl_shader_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_shader_from_source = ogl_create_shader_from_source;
   ops->create_shader_from_build  = ogl_create_shader_from_build;
   ops->create_shader_from_binary = ogl_create_shader_from_binary;
   ops->shader_delete             = ogl_shader_delete;
}
