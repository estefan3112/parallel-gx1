/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <gfx/shaders/rslc.h>
#include <retro_atomic.h>

#include "VideoBackends/Vulkan/VKShader.h"

#include "Common/ObjectPool.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/VideoConfigC.h"

/* what a game makes in its first minutes, in one chunk */
#define SHADERS_PER_CHUNK 256

/* The text's header. Uniform buffers are bound one before the number the shaders say, whose
 * first is OpenGL's for uniforms in no block. */

/* what a graphics stage's bindings are, and what a compute stage's are, all in one set */
static const char s_graphics_header[] =
   "#version 450 core\n"
   "#extension GL_ARB_shading_language_include : enable\n"
   "#define ATTRIBUTE_LOCATION(x) layout(location = x)\n"
   "#define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)\n"
   "#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)\n";
static const char s_graphics_bindings[] =
   "#define UBO_BINDING(packing, x) layout(packing, set = 0, binding = (x - 1))\n"
   "#define SAMPLER_BINDING(x) layout(set = 1, binding = x)\n"
   "#define TEXEL_BUFFER_BINDING(x) layout(set = 1, binding = (x + 8))\n"
   "#define SSBO_BINDING(x) layout(std430, set = 2, binding = x)\n"
   "#define VARYING_LOCATION(x) layout(location = x)\n"
   "#define FORCE_EARLY_Z layout(early_fragment_tests) in\n"
   "#define gl_VertexID gl_VertexIndex\n"
   "#define gl_InstanceID gl_InstanceIndex\n";
static const char s_compute_header[] =
   "#version 450 core\n"
   "#define UBO_BINDING(packing, x) layout(packing, set = 0, binding = (x - 1))\n"
   "#define SAMPLER_BINDING(x) layout(set = 0, binding = (1 + x))\n"
   "#define TEXEL_BUFFER_BINDING(x) layout(set = 0, binding = (9 + x))\n"
   "#define IMAGE_BINDING(format, x) layout(format, set = 0, binding = (11 + x))\n";
/* the generators write HLSL's names */
static const char s_hlsl_names[] =
   "#define API_VULKAN 1\n"
   "#define float2 vec2\n#define float3 vec3\n#define float4 vec4\n"
   "#define uint2 uvec2\n#define uint3 uvec3\n#define uint4 uvec4\n"
   "#define int2 ivec2\n#define int3 ivec3\n#define int4 ivec4\n"
   "#define frac fract\n#define lerp mix\n";
/* the bounding box's reduction over a subgroup, where the device runs subgroup operations in the
 * pixel stage */
static const char s_subgroup_header[] =
   "#extension GL_KHR_shader_subgroup_basic : enable\n"
   "#extension GL_KHR_shader_subgroup_arithmetic : enable\n"
   "#define SUPPORTS_SUBGROUP_REDUCTION 1\n"
   "#define IS_HELPER_INVOCATION gl_HelperInvocation\n"
   "#define IS_FIRST_ACTIVE_INVOCATION (subgroupElect())\n"
   "#define SUBGROUP_MIN(value) value = subgroupMin(value)\n"
   "#define SUBGROUP_MAX(value) value = subgroupMax(value)\n";

static object_pool_t *s_shaders;
static retro_atomic_int_t s_last_uid;
/* The shader cache is on: the compiler threads, which make most shaders, cannot ask the settings */
static bool s_keeps_binaries;

void vulkan_shaders_init(void)
{
   s_keeps_binaries = g_ActiveConfig.bShaderCache;
   if (!s_shaders)
      s_shaders = object_pool_create(sizeof(vulkan_shader_t), SHADERS_PER_CHUNK);
}

void vulkan_shaders_shutdown(void)
{
   object_pool_destroy(s_shaders);
   s_shaders = NULL;
}

/* What the device and its driver's bugs want of the shaders: SHADER_BUILD_* */
static unsigned device_flags(void)
{
   unsigned flags = 0;
   if (g_vulkan.info.has_subgroup_operations)
      flags |= SHADER_BUILD_SUBGROUP;
   if (driver_has_bug(DRIVER_BUG_INVERTED_IS_HELPER))
      flags |= SHADER_BUILD_INVERTED_HELPER;
   if (driver_has_bug(DRIVER_BUG_BROKEN_SUBGROUP_OPS_WITH_DISCARD))
      flags |= SHADER_BUILD_SUBGROUP_BROKEN_DISCARD;
   return flags;
}

/* The stage's header in front of the text, which is not copied after it: both, the header *head_len
 * long; NULL where it does not fit */
static const char *header_prepend(struct shader_text *source, bool compute, size_t *head_len)
{
   const unsigned flags = device_flags();
   const char *parts[6];
   int count = 0;
   parts[count++] = compute ? s_compute_header : s_graphics_header;
   if (!compute)
      parts[count++] = s_graphics_bindings;
   parts[count++] = s_hlsl_names;
   if (flags & SHADER_BUILD_SUBGROUP)
      parts[count++] = s_subgroup_header;
   if (flags & SHADER_BUILD_INVERTED_HELPER)
      parts[count++] = "#define gl_HelperInvocation !gl_HelperInvocation\n";
   if (flags & SHADER_BUILD_SUBGROUP_BROKEN_DISCARD)
      parts[count++] = "#define BROKEN_SUBGROUP_WITH_DISCARD 1\n";
   return shader_text_prepend_parts(source, parts, count, head_len);
}

/* ---- compiling */

static enum rslc_stage stage_of(uint32_t stage)
{
   static const enum rslc_stage stages[4] = {
      RSLC_STAGE_VERTEX, RSLC_STAGE_GEOMETRY, RSLC_STAGE_FRAGMENT, RSLC_STAGE_COMPUTE
   };
   return stages[stage & 3];
}

static void opts_init(struct rslc_opts *opts, char *err, size_t err_size)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst     = RSLC_DST_SPIRV;
   opts->err     = err;
   opts->err_cap = err_size;
   err[0]        = '\0';
}

/* The result's block is kept whole: the words point into it */
static void take_result(shader_binary_t *spirv, const struct rslc_result *result)
{
   spirv->block   = result->blob;
   spirv->release = shader_arena_blob_release;
   spirv->code    = (const uint8_t*)result->spirv;
   spirv->size    = result->spirv_len * sizeof(uint32_t);
}

static bool compile_source(uint32_t stage, struct shader_text *source, shader_binary_t *spirv)
{
   static const char *const names[4] = {"vs", "gs", "ps", "cs"};
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   size_t head_len;
   const char *text = header_prepend(source, stage == GFX_STAGE_COMPUTE, &head_len);
   const size_t len = head_len + shader_text_len(source);
   STUTTER_MARK(t);

   if (!text)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "The %s shader's header does not fit in front of it", names[stage & 3]);
      return false;
   }
   opts_init(&opts, err, sizeof(err));
   /* in this thread's block, grown and compiled again where it was too small */
   for (;;)
   {
      err[0] = '\0';
      shader_arena_use(&opts);
      if (rslc_compile(text, len, stage_of(stage), &opts, &result))
         break;
      if (!shader_arena_grow(err))
      {
         shader_dump_failed(names[stage & 3], text, len, err);
         return false;
      }
   }
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   take_result(spirv, &result);
   return true;
}

static bool compile_build(uint32_t stage, shader_build_fn fn, const void *arg,
      shader_binary_t *spirv)
{
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   STUTTER_MARK(t);

   opts_init(&opts, err, sizeof(err));
   if (!shader_build_compile(fn, arg, stage_of(stage), SHADER_BUILD_VULKAN, device_flags(),
            &opts, &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "rslc could not build a shader: %s", err);
      return false;
   }
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   take_result(spirv, &result);
   return true;
}

/* ---- the objects */

static VkShaderModule module_create(const shader_binary_t *spirv)
{
   VkShaderModuleCreateInfo info;
   VkShaderModule module;
   VkResult res;
   info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   info.pNext    = NULL;
   info.flags    = 0;
   info.codeSize = spirv->size;
   info.pCode    = (const uint32_t*)(const void*)spirv->code;
   res = vkCreateShaderModule(g_vulkan.device, &info, NULL, &module);
   if (res == VK_SUCCESS)
      return module;
   LOG_VULKAN_ERROR(res, "vkCreateShaderModule failed: ");
   return VK_NULL_HANDLE;
}

static VkPipeline compute_pipeline_create(VkShaderModule module)
{
   VkComputePipelineCreateInfo info;
   VkPipeline pipeline;
   VkResult res;
   info.sType                     = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
   info.pNext                     = NULL;
   info.flags                     = 0;
   info.stage.sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   info.stage.pNext               = NULL;
   info.stage.flags               = 0;
   info.stage.stage               = VK_SHADER_STAGE_COMPUTE_BIT;
   info.stage.module              = module;
   info.stage.pName               = "main";
   info.stage.pSpecializationInfo = NULL;
   info.layout                    = g_vulkan_objects.pipeline_layouts[PIPELINE_LAYOUT_COMPUTE];
   info.basePipelineHandle        = VK_NULL_HANDLE;
   info.basePipelineIndex         = -1;
   res = vkCreateComputePipelines(g_vulkan.device, g_vulkan_objects.pipeline_cache, 1, &info,
         NULL, &pipeline);
   if (res == VK_SUCCESS)
      return pipeline;
   LOG_VULKAN_ERROR(res, "vkCreateComputePipelines failed: ");
   return VK_NULL_HANDLE;
}

static void vk_shader_delete(struct gfx_shader *base)
{
   vulkan_shader_t *shader = (vulkan_shader_t*)base;
   if (!shader)
      return;
   vkDestroyShaderModule(g_vulkan.device, shader->module, NULL);
   vkDestroyPipeline(g_vulkan.device, shader->compute_pipeline, NULL);
   shader_binary_free(&shader->spirv);
   object_pool_free(shader);
}

/* Takes the SPIR-V: the shader keeps it for the disk cache, or it is given back now, for this
 * thread's next compile */
static struct gfx_shader *shader_create(uint32_t stage, shader_binary_t *spirv, const char *name,
      size_t name_len)
{
   vulkan_shader_t *shader = (vulkan_shader_t*)object_pool_alloc(s_shaders, sizeof(*shader));
   if (!shader)
   {
      shader_binary_free(spirv);
      return NULL;
   }
   shader->base.stage       = stage;
   shader->uid              = (uint32_t)retro_atomic_fetch_add_int(&s_last_uid, 1) + 1u;
   shader->compute_pipeline = VK_NULL_HANDLE;
   shader->module           = module_create(spirv);
   if (!s_keeps_binaries)
      shader_binary_free(spirv);
   shader->spirv            = *spirv;
   if (shader->module == VK_NULL_HANDLE)
   {
      vk_shader_delete(&shader->base);
      return NULL;
   }
   if (stage != GFX_STAGE_COMPUTE)
   {
      vulkan_name_object(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)shader->module, name, name_len);
      return &shader->base;
   }

   /* a compute stage is a pipeline by itself, which needs the module no longer */
   shader->compute_pipeline = compute_pipeline_create(shader->module);
   vkDestroyShaderModule(g_vulkan.device, shader->module, NULL);
   shader->module = VK_NULL_HANDLE;
   if (shader->compute_pipeline == VK_NULL_HANDLE)
   {
      vk_shader_delete(&shader->base);
      return NULL;
   }
   vulkan_name_object(VK_OBJECT_TYPE_PIPELINE, (uint64_t)shader->compute_pipeline, name,
         name_len);
   return &shader->base;
}

static struct gfx_shader *vk_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_text *source, const char *name, size_t name_len)
{
   shader_binary_t spirv;
   (void)self;
   if (!compile_source(stage, source, &spirv))
      return NULL;
   return shader_create(stage, &spirv, name, name_len);
}

static struct gfx_shader *vk_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   shader_binary_t spirv;
   (void)self;
   if (!compile_build(stage, fn, arg, &spirv))
      return NULL;
   return shader_create(stage, &spirv, name, name_len);
}

static struct gfx_shader *vk_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   shader_binary_t spirv;
   (void)self;
   /* SPIR-V is whole words */
   if (length % sizeof(uint32_t) || !shader_binary_copy(&spirv, data, length))
      return NULL;
   return shader_create(stage, &spirv, name, name_len);
}

static const uint8_t *vk_shader_get_binary(const struct gfx_shader *shader, size_t *size)
{
   const shader_binary_t *spirv = &((const vulkan_shader_t*)shader)->spirv;
   *size = spirv->size;
   return spirv->code;
}

void vulkan_shader_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_shader_from_source = vk_create_shader_from_source;
   ops->create_shader_from_build  = vk_create_shader_from_build;
   ops->create_shader_from_binary = vk_create_shader_from_binary;
   ops->shader_delete             = vk_shader_delete;
   ops->shader_get_binary         = vk_shader_get_binary;
}
