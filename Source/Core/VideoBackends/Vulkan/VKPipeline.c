/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_atomic.h>

#include "VideoBackends/Vulkan/VKPipeline.h"

#include "Common/MsgHandler.h"
#include "Common/ObjectPool.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/VKShader.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/StutterStats.h"

/* what a game makes in its first minutes, in one chunk of each */
#define PIPELINES_PER_CHUNK 256
#define VERTEX_FORMATS_PER_CHUNK 64

/* MAX_EFB_DEPTH (VideoCommon/VideoCommon.h) */
#define VK_MAX_EFB_DEPTH (16777215.0f / 16777216.0f)

/* Pipelines that differ only in what is set per draw are one VkPipeline, found in an
 * open-addressed table every thread building pipelines reads and adds to without a lock. A slot
 * goes from free to building to ready, and to dead when the last pipeline using it goes: it is
 * never free again until the backend comes up again, so a search ends at the first free slot. Its
 * key is written once, before it is ready. */
#define SHARED_SLOTS 16384u
#define SHARED_PROBES 64u

enum
{
   SHARED_FREE = 0,
   SHARED_BUILDING,
   SHARED_READY,
   SHARED_DEAD
};

/* Pipeline libraries, of the four parts a pipeline is linked from, are kept in the same table,
 * their key's usage carrying which part they are: they stay, counted once, until
 * vulkan_pipelines_destroy_libraries. */
#define SHARED_LIBRARY_SHIFT 8
#define NUM_LIBRARIES 4

/* ShaderAttrib (VideoCommon/VertexShaderGen.h) */
enum
{
   ATTRIB_POSITION        = 0,
   ATTRIB_POSITION_MATRIX = 1,
   ATTRIB_NORMAL          = 2,
   ATTRIB_COLOR0          = 5,
   ATTRIB_TEXCOORD0       = 8
};

/* Compared as bytes: zeroed before it is filled */
struct shared_key
{
   const struct gfx_vertex_format *vertex_format;
   uint32_t vertex_shader;
   uint32_t geometry_shader;
   uint32_t pixel_shader;
   uint32_t rasterization;
   uint32_t blending;
   uint32_t framebuffer;
   uint32_t usage;
};

struct vulkan_shared_pipeline
{
   VkPipeline pipeline;
   struct shared_key key;
   uint32_t hash;
   retro_atomic_int_t state;
   retro_atomic_int_t refs;
};

/* by CullMode */
static const VkCullModeFlags s_cull_modes[4] = {
   VK_CULL_MODE_NONE, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_FRONT_AND_BACK
};
static struct vulkan_shared_pipeline s_shared[SHARED_SLOTS];
static object_pool_t *s_pipelines;
static object_pool_t *s_vertex_formats;

/* ---- the shared pipelines */

static uint32_t shader_uid(const struct gfx_shader *shader)
{
   return shader ? ((const vulkan_shader_t*)shader)->uid : 0u;
}

static uint32_t hash_mix(uint32_t h, uint32_t v)
{
   h ^= v;
   h *= 0x01000193u;
   return h ^ (h >> 15);
}

static uint32_t hash_key(const struct shared_key *key)
{
   const uint64_t format = (uint64_t)(uintptr_t)key->vertex_format;
   uint32_t h = 0x811c9dc5u;
   h = hash_mix(h, (uint32_t)format);
   h = hash_mix(h, (uint32_t)(format >> 32));
   h = hash_mix(h, key->vertex_shader);
   h = hash_mix(h, key->geometry_shader);
   h = hash_mix(h, key->pixel_shader);
   h = hash_mix(h, key->rasterization);
   h = hash_mix(h, key->blending);
   h = hash_mix(h, key->framebuffer);
   return hash_mix(h, key->usage);
}

/* A ready slot with the key, its count raised: one whose last user is going is passed over, as
 * its count is never raised from zero. */
static struct vulkan_shared_pipeline *shared_find(const struct shared_key *key, uint32_t hash)
{
   uint32_t i;
   for (i = 0; i < SHARED_PROBES; i++)
   {
      struct vulkan_shared_pipeline *s = &s_shared[(hash + i) & (SHARED_SLOTS - 1)];
      const int state = retro_atomic_load_acquire_int(&s->state);
      if (state == SHARED_FREE)
         return NULL;
      if (state != SHARED_READY || s->hash != hash || memcmp(&s->key, key, sizeof(*key)) != 0)
         continue;
      for (;;)
      {
         const int refs = retro_atomic_load_acquire_int(&s->refs);
         if (refs <= 0)
            break;
         if (retro_atomic_cas_int(&s->refs, refs, refs + 1))
            return s;
      }
   }
   return NULL;
}

/* The first free slot on the key's chain, or none: the pipeline is then its own. */
static struct vulkan_shared_pipeline *shared_insert(const struct shared_key *key, uint32_t hash,
      VkPipeline pipeline)
{
   uint32_t i;
   for (i = 0; i < SHARED_PROBES; i++)
   {
      struct vulkan_shared_pipeline *s = &s_shared[(hash + i) & (SHARED_SLOTS - 1)];
      if (retro_atomic_load_acquire_int(&s->state) != SHARED_FREE
            || !retro_atomic_cas_int(&s->state, SHARED_FREE, SHARED_BUILDING))
         continue;
      s->key      = *key;
      s->hash     = hash;
      s->pipeline = pipeline;
      retro_atomic_store_relaxed_int(&s->refs, 1);
      retro_atomic_store_release_int(&s->state, SHARED_READY);
      return s;
   }
   return NULL;
}

void vulkan_pipelines_init(void)
{
   uint32_t i;
   for (i = 0; i < SHARED_SLOTS; i++)
   {
      retro_atomic_store_relaxed_int(&s_shared[i].refs, 0);
      retro_atomic_store_relaxed_int(&s_shared[i].state, SHARED_FREE);
   }
   retro_atomic_thread_fence_release();
   if (!s_pipelines)
      s_pipelines = object_pool_create(sizeof(vulkan_pipeline_t), PIPELINES_PER_CHUNK);
   if (!s_vertex_formats)
      s_vertex_formats = object_pool_create(sizeof(vulkan_vertex_format_t),
            VERTEX_FORMATS_PER_CHUNK);
}

void vulkan_pipelines_destroy_libraries(void)
{
   uint32_t i;
   for (i = 0; i < SHARED_SLOTS; i++)
   {
      struct vulkan_shared_pipeline *s = &s_shared[i];
      if (retro_atomic_load_acquire_int(&s->state) != SHARED_READY
            || !(s->key.usage >> SHARED_LIBRARY_SHIFT))
         continue;
      vkDestroyPipeline(g_vulkan.device, s->pipeline, NULL);
      retro_atomic_store_relaxed_int(&s->refs, 0);
      retro_atomic_store_release_int(&s->state, SHARED_DEAD);
   }
}

void vulkan_pipelines_shutdown(void)
{
   object_pool_destroy(s_pipelines);
   object_pool_destroy(s_vertex_formats);
   s_pipelines      = NULL;
   s_vertex_formats = NULL;
}

/* ---- the states */

/* CompareMode's; where depth is not reversed it is inverted, so less is greater */
static VkCompareOp compare_op(uint32_t func)
{
   static const VkCompareOp ops[2][8] = {
      {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_EQUAL,
         VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_NOT_EQUAL,
         VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_ALWAYS},
      {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL,
         VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL,
         VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS}
   };
   return ops[g_backend_info.bSupportsReversedDepthRange ? 1 : 0][func];
}

VkLogicOp vulkan_logic_op(uint32_t logic_mode)
{
   static const VkLogicOp ops[16] = {
      VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_AND, VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_COPY,
      VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_XOR, VK_LOGIC_OP_OR,
      VK_LOGIC_OP_NOR, VK_LOGIC_OP_EQUIVALENT, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_OR_REVERSE,
      VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_OR_INVERTED, VK_LOGIC_OP_NAND, VK_LOGIC_OP_SET
   };
   return ops[logic_mode & 15];
}

/* A source or destination factor: the colour is the other's, the source's alpha the shader's
 * second output with dual source blending */
static VkBlendFactor blend_factor(uint32_t factor, bool source, bool dual)
{
   static const VkBlendFactor factors[8] = {
      VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
      VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
      VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA
   };
   if (source && factor == 2)
      return VK_BLEND_FACTOR_DST_COLOR;
   if (source && factor == 3)
      return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
   if (dual && factor == 4)
      return VK_BLEND_FACTOR_SRC1_ALPHA;
   if (dual && factor == 5)
      return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
   return factors[factor];
}

void vulkan_color_blend(VkPipelineColorBlendAttachmentState *out, uint32_t blending)
{
   const bool dual = BS_DUAL_SRC(blending);
   out->blendEnable         = BS_BLEND(blending);
   out->srcColorBlendFactor = blend_factor(BS_SRC(blending), true, dual);
   out->dstColorBlendFactor = blend_factor(BS_DST(blending), false, dual);
   out->colorBlendOp        = BS_SUBTRACT(blending) ? VK_BLEND_OP_REVERSE_SUBTRACT
                                                    : VK_BLEND_OP_ADD;
   out->srcAlphaBlendFactor = blend_factor(BS_SRC_A(blending), true, dual);
   out->dstAlphaBlendFactor = blend_factor(BS_DST_A(blending), false, dual);
   out->alphaBlendOp        = BS_SUBTRACT_A(blending) ? VK_BLEND_OP_REVERSE_SUBTRACT
                                                      : VK_BLEND_OP_ADD;
   out->colorWriteMask      = 0;
   if (BS_COLOR_UPDATE(blending))
      out->colorWriteMask |= VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
         | VK_COLOR_COMPONENT_B_BIT;
   if (BS_ALPHA_UPDATE(blending))
      out->colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
}

void vulkan_motion_vector_blend(VkPipelineColorBlendAttachmentState *out, uint32_t blending,
      uint32_t mv_bits)
{
   /* blended never */
   out->blendEnable         = VK_FALSE;
   out->srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
   out->dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
   out->colorBlendOp        = VK_BLEND_OP_ADD;
   out->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
   out->dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
   out->alphaBlendOp        = VK_BLEND_OP_ADD;
   /* the surface seen where nothing blends over it: a translucent draw, or one writing no colour,
    * leaves the motion beneath */
   out->colorWriteMask      = 0;
   if ((mv_bits & VK_DYNAMIC_BLEND_MV_GX) && !BS_BLEND(blending) && BS_COLOR_UPDATE(blending))
      out->colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
}

void vulkan_draw_state(uint32_t rasterization, uint32_t depth, uint32_t blending,
      uint32_t *state, uint32_t *blend)
{
   *state = 0;
   *blend = 0;
   if (!g_vulkan.has_dynamic_state)
      return;
   *state = VK_DYNAMIC_USED | s_cull_modes[RS_CULL(rasterization)]
      | (DS_TEST(depth) ? VK_DYNAMIC_DEPTH_TEST : 0u)
      | (DS_UPDATE(depth) ? VK_DYNAMIC_DEPTH_WRITE : 0u)
      | ((uint32_t)compare_op(DS_FUNC(depth)) << VK_DYNAMIC_DEPTH_OP_SHIFT);
   if (!g_vulkan.has_dynamic_blending)
      return;
   *blend = VK_DYNAMIC_BLEND_USED
      | (blending & (VK_DYNAMIC_BLEND_MASK | VK_DYNAMIC_BLEND_DUAL_SRC));
   if (g_vulkan.has_dynamic_logic_op)
      *blend |= VK_DYNAMIC_BLEND_LOGIC_USED | (blending & VK_DYNAMIC_BLEND_LOGIC_MASK);
}

void vulkan_fill_backend_info_draw_state(backend_info_t *info)
{
   info->uDrawStateRasterizationBits = 0;
   info->uDrawStateDepthBits         = 0;
   info->uDrawStateBlendingBits      = 0;
   if (!g_vulkan.has_dynamic_state)
      return;
   info->uDrawStateRasterizationBits = 0x3;  /* RS_CULL */
   info->uDrawStateDepthBits         = 0x1f; /* all of it */
   if (!g_vulkan.has_dynamic_blending)
      return;
   /* use_dual_src only picks the factors, which are set per draw too: the pipeline is the same */
   info->uDrawStateBlendingBits = VK_DYNAMIC_BLEND_MASK | VK_DYNAMIC_BLEND_DUAL_SRC;
   if (g_vulkan.has_dynamic_logic_op)
      info->uDrawStateBlendingBits |= VK_DYNAMIC_BLEND_LOGIC_MASK;
}

/* ---- pipelines linked from libraries */

/* The library for one part, found or built from the parts of info it takes; *owned when the table
 * had no room for it, and the caller destroys it once linked. */
static VkPipeline library_get(const struct shared_key *key,
      const VkGraphicsPipelineCreateInfo *info, VkGraphicsPipelineLibraryFlagsEXT part,
      bool *owned)
{
   const uint32_t hash              = hash_key(key);
   struct vulkan_shared_pipeline *s = shared_find(key, hash);
   VkGraphicsPipelineLibraryCreateInfoEXT library_info;
   VkGraphicsPipelineCreateInfo create;
   VkPipeline library;

   *owned = false;
   if (s)
   {
      library = s->pipeline;
      retro_atomic_fetch_sub_int(&s->refs, 1);
      return library;
   }
   library_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
   library_info.pNext = info->pNext;
   library_info.flags = part;
   create        = *info;
   create.pNext  = &library_info;
   create.flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
   if (vkCreateGraphicsPipelines(g_vulkan.device, g_vulkan_objects.pipeline_cache, 1, &create,
            NULL, &library) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   if (!shared_insert(key, hash, library))
      *owned = true;
   return library;
}

/* One of nothing */
static void pipeline_info_init(VkGraphicsPipelineCreateInfo *info)
{
   info->sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
   info->pNext               = NULL;
   info->flags               = 0;
   info->stageCount          = 0;
   info->pStages             = NULL;
   info->pVertexInputState   = NULL;
   info->pInputAssemblyState = NULL;
   info->pTessellationState  = NULL;
   info->pViewportState      = NULL;
   info->pRasterizationState = NULL;
   info->pMultisampleState   = NULL;
   info->pDepthStencilState  = NULL;
   info->pColorBlendState    = NULL;
   info->pDynamicState       = NULL;
   info->layout              = VK_NULL_HANDLE;
   info->renderPass          = VK_NULL_HANDLE;
   info->subpass             = 0;
   info->basePipelineHandle  = VK_NULL_HANDLE;
   info->basePipelineIndex   = -1;
}

static VkPipeline libraries_link(const VkPipeline *libraries, VkPipelineLayout layout)
{
   VkPipelineLibraryCreateInfoKHR library_info;
   VkGraphicsPipelineCreateInfo info;
   VkPipeline pipeline;
   library_info.sType        = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR;
   library_info.pNext        = NULL;
   library_info.libraryCount = NUM_LIBRARIES;
   library_info.pLibraries   = libraries;
   pipeline_info_init(&info);
   info.pNext  = &library_info;
   info.layout = layout;
   if (vkCreateGraphicsPipelines(g_vulkan.device, g_vulkan_objects.pipeline_cache, 1, &info, NULL,
            &pipeline) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return pipeline;
}

/* A pipeline linked from the libraries of its four parts, each found or built with only what that
 * part takes: the vertex input, the vertex and geometry shaders, the pixel shader, and the colour
 * output. With cull mode, depth state and blending set per draw, the parts are shared by most of
 * the pipelines asked for, and linking without link-time optimisation costs a fraction of
 * building the pipeline. */
static VkPipeline pipeline_link(const struct shared_key *key,
      const VkGraphicsPipelineCreateInfo *info)
{
   static const VkGraphicsPipelineLibraryFlagsEXT parts[NUM_LIBRARIES] = {
      VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT,
      VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,
      VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT,
      VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT
   };
   VkPipeline libraries[NUM_LIBRARIES];
   bool owned[NUM_LIBRARIES];
   VkPipeline pipeline = VK_NULL_HANDLE;
   uint32_t i;

   for (i = 0; i < NUM_LIBRARIES; i++)
   {
      VkGraphicsPipelineCreateInfo part;
      struct shared_key part_key;
      pipeline_info_init(&part);
      memset(&part_key, 0, sizeof(part_key));
      part_key.usage = key->usage | ((i + 1) << SHARED_LIBRARY_SHIFT);
      if (i != 0)
      {
         part.pDynamicState   = info->pDynamicState;
         part.renderPass      = info->renderPass;
         part_key.framebuffer = key->framebuffer;
      }
      if (i == 1 || i == 2)
         part.layout          = info->layout;
      switch (i)
      {
         case 0: /* the vertex layout and the topology */
            part.pVertexInputState   = info->pVertexInputState;
            part.pInputAssemblyState = info->pInputAssemblyState;
            part_key.vertex_format   = key->vertex_format;
            part_key.rasterization   = RS_PRIMITIVE(key->rasterization);
            break;
         case 1: /* all stages but the last */
            part.stageCount          = info->stageCount - 1;
            part.pStages             = info->pStages;
            part.pViewportState      = info->pViewportState;
            part.pRasterizationState = info->pRasterizationState;
            part_key.vertex_shader   = key->vertex_shader;
            part_key.geometry_shader = key->geometry_shader;
            part_key.rasterization   = key->rasterization;
            break;
         case 2: /* the pixel shader */
            part.stageCount          = 1;
            part.pStages             = info->pStages + info->stageCount - 1;
            part.pMultisampleState   = info->pMultisampleState;
            part.pDepthStencilState  = info->pDepthStencilState;
            part_key.pixel_shader    = key->pixel_shader;
            break;
         default: /* the colour output */
            part.pMultisampleState   = info->pMultisampleState;
            part.pColorBlendState    = info->pColorBlendState;
            part_key.blending        = key->blending;
            break;
      }
      libraries[i] = library_get(&part_key, &part, parts[i], &owned[i]);
      if (libraries[i] == VK_NULL_HANDLE)
         break;
   }
   if (i == NUM_LIBRARIES)
      pipeline = libraries_link(libraries, info->layout);
   while (i--)
      if (owned[i])
         vkDestroyPipeline(g_vulkan.device, libraries[i], NULL);
   return pipeline;
}

/* ---- pipelines */

static void add_stage(VkPipelineShaderStageCreateInfo *stages, uint32_t *count,
      const struct gfx_shader *shader, VkShaderStageFlagBits stage)
{
   VkPipelineShaderStageCreateInfo *out;
   if (!shader)
      return;
   out                      = &stages[(*count)++];
   out->sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   out->pNext               = NULL;
   out->flags               = 0;
   out->stage               = stage;
   out->module              = ((const vulkan_shader_t*)shader)->module;
   out->pName               = "main";
   out->pSpecializationInfo = NULL;
}

/* The VkPipeline of config, whose states are without what is set per draw; key for the libraries
 * of an ubershader's */
static VkPipeline pipeline_build(const struct gfx_pipeline_config *config,
      const struct shared_key *key, VkPipelineLayout layout, VkRenderPass render_pass,
      uint32_t dynamic_state, uint32_t dynamic_blend, uint32_t mv_bits)
{
   static const VkPrimitiveTopology topologies[4] = {
      VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
   };
   /* set per draw always, then where the device can: the cull mode and depth state, the blending,
    * and the logic op */
   static const VkDynamicState dynamic_states[11] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_CULL_MODE_EXT,
      VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT,
      VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT,
      VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
      VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
      VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
      VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT,
      VK_DYNAMIC_STATE_LOGIC_OP_EXT
   };
   static const VkDepthClampRangeEXT clamp_range = {0.0f, VK_MAX_EFB_DEPTH};
   const uint32_t rs = config->rasterization;
   const uint32_t ds = config->depth;
   const uint32_t bs = config->blending;
   const uint32_t fb = config->framebuffer;
   VkVertexInputBindingDescription binding;
   VkPipelineVertexInputStateCreateInfo vertex_input;
   VkPipelineInputAssemblyStateCreateInfo input_assembly;
   VkPipelineShaderStageCreateInfo stages[3];
   VkPipelineRasterizationStateCreateInfo rasterization;
   VkPipelineMultisampleStateCreateInfo multisample;
   VkPipelineDepthStencilStateCreateInfo depth;
   VkPipelineColorBlendAttachmentState attachments[2];
   VkPipelineColorBlendStateCreateInfo blend;
   VkPipelineViewportDepthClampControlCreateInfoEXT depth_clamp;
   VkViewport viewport;
   VkRect2D scissor;
   VkPipelineViewportStateCreateInfo viewports;
   VkPipelineDynamicStateCreateInfo dynamic;
   VkGraphicsPipelineCreateInfo info;
   VkPipeline pipeline = VK_NULL_HANDLE;
   VkResult res;
   uint32_t i;

   vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
   vertex_input.pNext = NULL;
   vertex_input.flags = 0;
   if (config->vertex_format)
   {
      const vulkan_vertex_format_t *format =
         (const vulkan_vertex_format_t*)config->vertex_format;
      binding.binding   = 0;
      binding.stride    = (uint32_t)format->base.decl.stride;
      binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
      vertex_input.vertexBindingDescriptionCount   = 1;
      vertex_input.pVertexBindingDescriptions      = &binding;
      vertex_input.vertexAttributeDescriptionCount = format->num_attributes;
      vertex_input.pVertexAttributeDescriptions    = format->attributes;
   }
   else
   {
      vertex_input.vertexBindingDescriptionCount   = 0;
      vertex_input.pVertexBindingDescriptions      = NULL;
      vertex_input.vertexAttributeDescriptionCount = 0;
      vertex_input.pVertexAttributeDescriptions    = NULL;
   }

   input_assembly.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
   input_assembly.pNext    = NULL;
   input_assembly.flags    = 0;
   input_assembly.topology = topologies[RS_PRIMITIVE(rs)];
   /* only strips may be restarted */
   input_assembly.primitiveRestartEnable = g_backend_info.bSupportsPrimitiveRestart
      && input_assembly.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

   pipeline_info_init(&info);
   add_stage(stages, &info.stageCount, config->vertex_shader, VK_SHADER_STAGE_VERTEX_BIT);
   add_stage(stages, &info.stageCount, config->geometry_shader, VK_SHADER_STAGE_GEOMETRY_BIT);
   add_stage(stages, &info.stageCount, config->pixel_shader, VK_SHADER_STAGE_FRAGMENT_BIT);

   rasterization.sType                   =
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
   rasterization.pNext                   = NULL;
   rasterization.flags                   = 0;
   rasterization.depthClampEnable        = g_backend_info.bSupportsDepthClamp;
   rasterization.rasterizerDiscardEnable = VK_FALSE;
   rasterization.polygonMode             = VK_POLYGON_MODE_FILL;
   rasterization.cullMode                = s_cull_modes[RS_CULL(rs)];
   rasterization.frontFace               = VK_FRONT_FACE_CLOCKWISE;
   rasterization.depthBiasEnable         = VK_FALSE;
   rasterization.depthBiasConstantFactor = 0.0f;
   rasterization.depthBiasClamp          = 0.0f;
   rasterization.depthBiasSlopeFactor    = 0.0f;
   rasterization.lineWidth               = 1.0f;

   multisample.sType                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
   multisample.pNext                 = NULL;
   multisample.flags                 = 0;
   multisample.rasterizationSamples  = (VkSampleCountFlagBits)FB_SAMPLES(fb);
   multisample.sampleShadingEnable   = FB_PER_SAMPLE(fb);
   multisample.minSampleShading      = 1.0f;
   multisample.pSampleMask           = NULL;
   multisample.alphaToCoverageEnable = VK_FALSE;
   multisample.alphaToOneEnable      = VK_FALSE;

   depth.sType                 = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
   depth.pNext                 = NULL;
   depth.flags                 = 0;
   depth.depthTestEnable       = DS_TEST(ds);
   depth.depthWriteEnable      = DS_UPDATE(ds);
   depth.depthCompareOp        = compare_op(DS_FUNC(ds));
   depth.depthBoundsTestEnable = VK_FALSE;
   depth.stencilTestEnable     = VK_FALSE;
   depth.front.failOp          = VK_STENCIL_OP_KEEP;
   depth.front.passOp          = VK_STENCIL_OP_KEEP;
   depth.front.depthFailOp     = VK_STENCIL_OP_KEEP;
   depth.front.compareOp       = VK_COMPARE_OP_NEVER;
   depth.front.compareMask     = 0;
   depth.front.writeMask       = 0;
   depth.front.reference       = 0;
   depth.back                  = depth.front;
   depth.minDepthBounds        = 0.0f;
   depth.maxDepthBounds        = 1.0f;

   vulkan_color_blend(&attachments[0], bs);
   vulkan_motion_vector_blend(&attachments[1], bs, mv_bits);
   blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
   blend.pNext           = NULL;
   blend.flags           = 0;
   /* Adreno and Mali have had drivers without logic ops: the draws go without there */
   blend.logicOpEnable   = BS_LOGIC_OP(bs) && g_backend_info.bSupportsLogicOp;
   blend.logicOp         = blend.logicOpEnable ? vulkan_logic_op(BS_LOGIC_MODE(bs))
                                               : VK_LOGIC_OP_CLEAR;
   blend.attachmentCount = FB_MOTION(fb) ? 2 : 1;
   blend.pAttachments    = attachments;
   for (i = 0; i < 4; i++)
      blend.blendConstants[i] = 1.0f;

   /* set per draw, but there has to be one */
   viewport.x            = 0.0f;
   viewport.y            = 0.0f;
   viewport.width        = 1.0f;
   viewport.height       = 1.0f;
   viewport.minDepth     = 0.0f;
   viewport.maxDepth     = 1.0f;
   scissor.offset.x      = 0;
   scissor.offset.y      = 0;
   scissor.extent.width  = 1;
   scissor.extent.height = 1;
   viewports.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
   viewports.pNext         = NULL;
   viewports.flags         = 0;
   viewports.viewportCount = 1;
   viewports.pViewports    = &viewport;
   viewports.scissorCount  = 1;
   viewports.pScissors     = &scissor;
   if (g_backend_info.bSupportsUnrestrictedDepthRange)
   {
      depth_clamp.sType            =
         VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLAMP_CONTROL_CREATE_INFO_EXT;
      depth_clamp.pNext            = NULL;
      depth_clamp.depthClampMode   = VK_DEPTH_CLAMP_MODE_USER_DEFINED_RANGE_EXT;
      depth_clamp.pDepthClampRange = &clamp_range;
      viewports.pNext              = &depth_clamp;
   }

   dynamic.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
   dynamic.pNext             = NULL;
   dynamic.flags             = 0;
   dynamic.dynamicStateCount = (dynamic_blend & VK_DYNAMIC_BLEND_LOGIC_USED) ? 11
      : dynamic_blend ? 9 : dynamic_state ? 6 : 2;
   dynamic.pDynamicStates    = dynamic_states;

   info.pStages             = stages;
   info.pVertexInputState   = &vertex_input;
   info.pInputAssemblyState = &input_assembly;
   info.pViewportState      = &viewports;
   info.pRasterizationState = &rasterization;
   info.pMultisampleState   = &multisample;
   info.pDepthStencilState  = &depth;
   info.pColorBlendState    = &blend;
   info.pDynamicState       = &dynamic;
   info.layout              = layout;
   info.renderPass          = render_pass;

   /* Ubershader pipelines, built on the spot when a draw needs one, are linked from libraries
    * where the device can; where that fails the pipeline is built whole. */
   if (config->usage == GFX_PIPELINE_GX_UBER && dynamic_state && g_vulkan.has_fast_linking)
      pipeline = pipeline_link(key, &info);
   if (pipeline != VK_NULL_HANDLE)
      return pipeline;
   res = vkCreateGraphicsPipelines(g_vulkan.device, g_vulkan_objects.pipeline_cache, 1, &info,
         NULL, &pipeline);
   if (res == VK_SUCCESS)
      return pipeline;
   LOG_VULKAN_ERROR(res, "vkCreateGraphicsPipelines failed: ");
   return VK_NULL_HANDLE;
}

/* The shared pipeline of the key, or one built, shared from then on where there is room; key is
 * NULL where all of the state is built in. */
static bool pipeline_get(vulkan_pipeline_t *out, const struct gfx_pipeline_config *build,
      const struct shared_key *key, VkRenderPass render_pass)
{
   const uint32_t hash = key ? hash_key(key) : 0;
   out->shared = key ? shared_find(key, hash) : NULL;
   if (out->shared)
   {
      out->pipeline = out->shared->pipeline;
      return true;
   }
   {
      STUTTER_MARK(t);
      out->pipeline = pipeline_build(build, key, out->layout, render_pass, out->dynamic_state,
            out->dynamic_blend, out->mv_bits);
      STUTTER_DRIVER_SINCE(t);
   }
   if (out->pipeline == VK_NULL_HANDLE)
      return false;
   if (key)
      out->shared = shared_insert(key, hash, out->pipeline);
   return true;
}

static struct gfx_pipeline *vk_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data, size_t cache_data_length)
{
   static const enum vulkan_pipeline_layout layouts[3] = {
      PIPELINE_LAYOUT_STANDARD, PIPELINE_LAYOUT_UBER, PIPELINE_LAYOUT_UTILITY
   };
   const uint32_t fb = config->framebuffer;
   struct gfx_pipeline_config build;
   struct shared_key key;
   vulkan_pipeline_t *pipeline;
   VkRenderPass render_pass;
   (void)self;
   (void)cache_data; /* the driver's own cache is kept, for all of them (ObjectCache.c) */
   (void)cache_data_length;

   render_pass = vulkan_get_render_pass(vulkan_texture_format(FB_COLOR_FORMAT(fb)),
         vulkan_texture_format(FB_DEPTH_FORMAT(fb)),
         FB_MOTION(fb) ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_UNDEFINED, FB_SAMPLES(fb),
         VK_ATTACHMENT_LOAD_OP_LOAD);
   if (render_pass == VK_NULL_HANDLE)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to get render pass");
      return NULL;
   }
   pipeline = (vulkan_pipeline_t*)object_pool_alloc(s_pipelines, sizeof(*pipeline));
   if (!pipeline)
      return NULL;
   pipeline->base.config   = *config;
   pipeline->layout        = g_vulkan_objects.pipeline_layouts[layouts[config->usage]];
   pipeline->dynamic_state = 0;
   pipeline->dynamic_blend = 0;
   pipeline->mv_bits       = 0;
   if (FB_MOTION(fb))
      pipeline->mv_bits = VK_DYNAMIC_BLEND_MV_TARGET
         | (config->usage == GFX_PIPELINE_GX ? VK_DYNAMIC_BLEND_MV_GX : 0u);

   /* What is set per draw where the device can is left out of what is built and shared: the logic
    * op's mode too picks no pipeline then, as one with integer output draws every mode */
   build = *config;
   if (config->usage != GFX_PIPELINE_UTILITY)
      vulkan_draw_state(config->rasterization, config->depth, config->blending,
            &pipeline->dynamic_state, &pipeline->dynamic_blend);
   if (pipeline->dynamic_state)
   {
      build.rasterization &= ~g_backend_info.uDrawStateRasterizationBits;
      build.depth         &= ~g_backend_info.uDrawStateDepthBits;
      build.blending      &= ~g_backend_info.uDrawStateBlendingBits;
      memset(&key, 0, sizeof(key));
      key.vertex_format    = build.vertex_format;
      key.vertex_shader    = shader_uid(build.vertex_shader);
      key.geometry_shader  = shader_uid(build.geometry_shader);
      key.pixel_shader     = shader_uid(build.pixel_shader);
      key.rasterization    = build.rasterization;
      key.blending         = build.blending;
      key.framebuffer      = build.framebuffer;
      key.usage            = build.usage;
   }
   if (!pipeline_get(pipeline, &build, pipeline->dynamic_state ? &key : NULL, render_pass))
   {
      object_pool_free(pipeline);
      return NULL;
   }
   return &pipeline->base;
}

static void vk_pipeline_delete(struct gfx_pipeline *base)
{
   vulkan_pipeline_t *pipeline = (vulkan_pipeline_t*)base;
   bool last = true;
   if (!pipeline)
      return;
   if (pipeline->shared)
   {
      last = retro_atomic_fetch_sub_int(&pipeline->shared->refs, 1) == 1;
      if (last)
         retro_atomic_store_release_int(&pipeline->shared->state, SHARED_DEAD);
   }
   if (last)
      vkDestroyPipeline(g_vulkan.device, pipeline->pipeline, NULL);
   object_pool_free(pipeline);
}

/* ---- vertex formats */

/* ComponentFormat: unsigned and signed bytes and shorts, then floats, as what is no format too */
static VkFormat attribute_format(const struct gfx_attribute *attribute)
{
   static const VkFormat normalized[4][4] = {
      {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM,
         VK_FORMAT_R8G8B8A8_UNORM},
      {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM,
         VK_FORMAT_R8G8B8A8_SNORM},
      {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM,
         VK_FORMAT_R16G16B16A16_UNORM},
      {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM,
         VK_FORMAT_R16G16B16A16_SNORM}
   };
   static const VkFormat integers[4][4] = {
      {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT},
      {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT},
      {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT,
         VK_FORMAT_R16G16B16A16_UINT},
      {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT,
         VK_FORMAT_R16G16B16A16_SINT}
   };
   static const VkFormat floats[4] = {
      VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT,
      VK_FORMAT_R32G32B32A32_SFLOAT
   };
   const int last = attribute->components - 1;
   VULKAN_ASSERT(last >= 0 && last < 4);
   if (attribute->type >= 4)
      return floats[last];
   return attribute->integer ? integers[attribute->type][last]
                             : normalized[attribute->type][last];
}

/* The attributes there are of count, at consecutive locations */
static void add_attributes(vulkan_vertex_format_t *format, uint32_t location,
      const struct gfx_attribute *attributes, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      VkVertexInputAttributeDescription *out = &format->attributes[format->num_attributes];
      if (!attributes[i].enable)
         continue;
      out->location = location + i;
      out->binding  = 0;
      out->format   = attribute_format(&attributes[i]);
      out->offset   = (uint32_t)attributes[i].offset;
      format->num_attributes++;
   }
}

static struct gfx_vertex_format *vk_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   vulkan_vertex_format_t *format =
      (vulkan_vertex_format_t*)object_pool_alloc(s_vertex_formats, sizeof(*format));
   (void)self;
   if (!format)
      return NULL;
   format->base.decl      = *decl;
   format->num_attributes = 0;
   add_attributes(format, ATTRIB_POSITION, &decl->position, 1);
   add_attributes(format, ATTRIB_NORMAL, decl->normals, 3);
   add_attributes(format, ATTRIB_COLOR0, decl->colors, 2);
   add_attributes(format, ATTRIB_TEXCOORD0, decl->texcoords, 8);
   add_attributes(format, ATTRIB_POSITION_MATRIX, &decl->posmtx, 1);
   return &format->base;
}

static void vk_vertex_format_delete(struct gfx_vertex_format *format)
{
   if (format)
      object_pool_free(format);
}

void vulkan_pipeline_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_pipeline      = vk_create_pipeline;
   ops->pipeline_delete      = vk_pipeline_delete;
   ops->create_vertex_format = vk_create_vertex_format;
   ops->vertex_format_delete = vk_vertex_format_delete;
}
