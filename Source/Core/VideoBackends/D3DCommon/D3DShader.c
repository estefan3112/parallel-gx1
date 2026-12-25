/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <gfx/shaders/rslc.h>

#include "VideoBackends/D3DCommon/D3DShader.h"

#include "Common/Logging/LogC.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/StutterStats.h"

/* The text's header. Uniform buffers are bound one before the number the shaders say, whose
 * first is OpenGL's for uniforms in no block (on NVIDIA at least): the same shaders, with bind
 * point 0 used here. */
static const char s_graphics_header[] =
   "\n"
   "  // Target GLSL 4.5.\n"
   "  #version 450 core\n"
   "  #extension GL_ARB_shading_language_include : enable\n"
   "  #define ATTRIBUTE_LOCATION(x) layout(location = x)\n"
   "  #define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)\n"
   "  #define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)\n"
   "  #define UBO_BINDING(packing, x) layout(packing, binding = (x - 1))\n"
   "  #define SAMPLER_BINDING(x) layout(binding = x)\n";
static const char s_graphics_bindings[] =
   "  #define TEXEL_BUFFER_BINDING(x) layout(binding = x)\n"
   "  #define SSBO_BINDING(x) layout(binding = (x + 2))\n"
   "  #define VARYING_LOCATION(x) layout(location = x)\n"
   "  #define FORCE_EARLY_Z layout(early_fragment_tests) in\n";
/* every resource of a compute stage is in one descriptor set */
static const char s_compute_header[] =
   "\n"
   "  // Target GLSL 4.5.\n"
   "  #version 450 core\n"
   "  // All resources are packed into one descriptor set for compute.\n"
   "  #define UBO_BINDING(packing, x) layout(packing, binding = (x - 1))\n"
   "  #define SAMPLER_BINDING(x) layout(binding = x)\n"
   "  #define TEXEL_BUFFER_BINDING(x) layout(binding = x)\n"
   "  #define IMAGE_BINDING(format, x) layout(format, binding = x)\n";
/* the generators write HLSL's names */
static const char s_hlsl_names[] =
   "  // hlsl to glsl function translation\n"
   "  #define float2 vec2\n"
   "  #define float3 vec3\n"
   "  #define float4 vec4\n"
   "  #define uint2 uvec2\n"
   "  #define uint3 uvec3\n"
   "  #define uint4 uvec4\n"
   "  #define int2 ivec2\n"
   "  #define int3 ivec3\n"
   "  #define int4 ivec4\n"
   "  #define frac fract\n"
   "  #define lerp mix\n"
   "  #define API_D3D 1\n";
/* rslc reads the Vulkan names of these */
static const char s_vertex_names[] =
   "  // rslc reads the Vulkan names of these\n"
   "  #define gl_VertexID gl_VertexIndex\n"
   "  #define gl_InstanceID gl_InstanceIndex\n";

static enum rslc_stage stage_of(uint32_t stage)
{
   static const enum rslc_stage stages[4] = {
      RSLC_STAGE_VERTEX, RSLC_STAGE_GEOMETRY, RSLC_STAGE_FRAGMENT, RSLC_STAGE_COMPUTE
   };
   return stages[stage & 3];
}

/* What rslc writes for a shader model: DXIL for 6.0, DXBC below it */
static void opts_init(struct rslc_opts *opts, unsigned shader_model, char *err, size_t err_size)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst     = shader_model >= 60 ? RSLC_DST_DXIL : RSLC_DST_DXBC;
   opts->version = shader_model;
   opts->err     = err;
   opts->err_cap = err_size;
   err[0]        = '\0';
}

/* The bytecode in a result: a DXIL container is as long as its own count says, a DXBC one is
 * the result's words. The result's block is kept whole: the code points into it. */
static void take_result(const struct rslc_opts *opts, const struct rslc_result *result,
      shader_binary_t *bytecode)
{
   bytecode->block   = result->blob;
   bytecode->release = shader_arena_blob_release;
   bytecode->code    = (const uint8_t*)result->spirv;
   bytecode->size    = opts->dst == RSLC_DST_DXIL ? result->spirv[6] :
      result->spirv_len * sizeof(uint32_t);
}

bool d3d_shader_compile(unsigned shader_model, uint32_t stage, struct shader_text *source,
      shader_binary_t *bytecode)
{
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   const char *parts[4];
   const char *text;
   size_t head_len = 0;
   size_t len;
   int count = 0;
   STUTTER_MARK(t);

   if (stage == GFX_STAGE_COMPUTE)
   {
      parts[count++] = s_compute_header;
      parts[count++] = s_hlsl_names;
   }
   else
   {
      parts[count++] = s_graphics_header;
      parts[count++] = s_graphics_bindings;
      parts[count++] = s_hlsl_names;
      parts[count++] = s_vertex_names;
   }
   /* the header goes in front of the text, not the text after a copy of it */
   text = shader_text_prepend_parts(source, parts, count, &head_len);
   len  = head_len + shader_text_len(source);

   shader_binary_init(bytecode);
   if (!text)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "A shader's header does not fit in front of it");
      return false;
   }

   opts_init(&opts, shader_model, err, sizeof(err));
   /* in this thread's block, grown and compiled again where it was too small */
   for (;;)
   {
      err[0] = '\0';
      shader_arena_use(&opts);
      if (rslc_compile(text, len, stage_of(stage), &opts, &result))
         break;
      if (!shader_arena_grow(err))
      {
         shader_dump_failed("rslc", text, len, err);
         return false;
      }
   }
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   take_result(&opts, &result, bytecode);
   return true;
}

bool d3d_shader_compile_build(unsigned shader_model, uint32_t stage, shader_build_fn fn,
      const void *arg, shader_binary_t *bytecode)
{
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   STUTTER_MARK(t);

   shader_binary_init(bytecode);
   opts_init(&opts, shader_model, err, sizeof(err));
   if (!shader_build_compile(fn, arg, stage_of(stage), SHADER_BUILD_D3D, 0, &opts, &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "rslc could not build a shader: %s", err);
      return false;
   }
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   take_result(&opts, &result, bytecode);
   return true;
}
