/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <float.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Vulkan/ObjectCache.h"

#include "Common/DiskCache.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Vulkan/VKPipeline.h"
#include "VideoBackends/Vulkan/VKShader.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

#define MAX_RENDER_PASSES 64
#define MAX_SET_DESCRIPTOR_TYPES 8

/* A sampler by its state's two words */
struct sampler_slot
{
   uint64_t key;
   VkSampler sampler;
   uint32_t used;
};

struct render_pass_slot
{
   VkFormat color_format;
   VkFormat depth_format;
   VkFormat mv_format;
   uint32_t samples;
   VkAttachmentLoadOp load_op;
   VkRenderPass pass;
};

/* What the driver's data starts with, little-endian (VK_PIPELINE_CACHE_HEADER_VERSION_ONE) */
struct pipeline_cache_header
{
   uint32_t length;
   uint32_t version;
   uint32_t vendor_id;
   uint32_t device_id;
   uint8_t uuid[VK_UUID_SIZE];
};

/* What was read from the disk */
struct pipeline_cache_read
{
   VkResult result;
   uint32_t count;
   bool invalid;
};

vulkan_objects_t g_vulkan_objects;

static struct
{
   /* Open-addressed; doubled when half full, so finding one never allocates. One the driver did
    * not make is kept too, as VK_NULL_HANDLE, so it is not tried again. */
   struct sampler_slot *samplers;
   uint32_t sampler_capacity; /* a power of two */
   uint32_t num_samplers;
   /* a handful (formats and load ops), searched in turn */
   struct render_pass_slot render_passes[MAX_RENDER_PASSES];
   uint32_t num_render_passes;
   /* the most of each type of descriptor that one set of any layout holds */
   VkDescriptorType set_types[MAX_SET_DESCRIPTOR_TYPES];
   uint32_t set_counts[MAX_SET_DESCRIPTOR_TYPES];
   uint32_t num_set_types;
   /* The pipeline cache before the last reload: a compile thread may have been building with it
    * then, and is done with it by the next */
   VkPipelineCache old_pipeline_cache;
   /* kept from when the cache was read: once it is saved, the game's id is cleared already */
   char pipeline_cache_path[PATH_MAX_LENGTH];
} s_objects;

/* ---- samplers */

void vulkan_clear_samplers(void)
{
   uint32_t i;
   for (i = 0; i < s_objects.sampler_capacity; i++)
   {
      struct sampler_slot *slot = &s_objects.samplers[i];
      if (slot->used && slot->sampler != VK_NULL_HANDLE)
         vkDestroySampler(g_vulkan.device, slot->sampler, NULL);
      slot->used = 0;
   }
   s_objects.num_samplers = 0;
}

static uint32_t sampler_hash(uint64_t key)
{
   key ^= key >> 33;
   key *= ((uint64_t)0xff51afd7 << 32) | 0xed558ccd;
   key ^= key >> 33;
   return (uint32_t)key;
}

/* The key's slot, or the free one it goes into */
static struct sampler_slot *sampler_find(struct sampler_slot *slots, uint32_t capacity,
      uint64_t key)
{
   uint32_t i = sampler_hash(key) & (capacity - 1);
   while (slots[i].used && slots[i].key != key)
      i = (i + 1) & (capacity - 1);
   return &slots[i];
}

/* Doubles the table, or makes the first, with what it held */
static bool samplers_grow(void)
{
   const uint32_t capacity     = s_objects.sampler_capacity ? s_objects.sampler_capacity * 2 : 256;
   struct sampler_slot *slots = (struct sampler_slot*)calloc(capacity, sizeof(*slots));
   uint32_t i;
   if (!slots)
      return false;
   for (i = 0; i < s_objects.sampler_capacity; i++)
   {
      const struct sampler_slot *slot = &s_objects.samplers[i];
      if (slot->used)
         *sampler_find(slots, capacity, slot->key) = *slot;
   }
   free(s_objects.samplers);
   s_objects.samplers         = slots;
   s_objects.sampler_capacity = capacity;
   return true;
}

static VkSampler sampler_create(const VkSamplerCreateInfo *info)
{
   VkSampler sampler = VK_NULL_HANDLE;
   const VkResult res = vkCreateSampler(g_vulkan.device, info, NULL, &sampler);
   if (res == VK_SUCCESS)
      return sampler;
   LOG_VULKAN_ERROR(res, "vkCreateSampler failed: ");
   return VK_NULL_HANDLE;
}

/* What is so of all of them; the filters, the wraps in U and V and the levels are left to set */
static void sampler_info_init(VkSamplerCreateInfo *info)
{
   info->sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   info->pNext                   = NULL;
   info->flags                   = 0;
   info->addressModeW            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   info->mipLodBias              = 0.0f;
   info->anisotropyEnable        = VK_FALSE;
   info->maxAnisotropy           = 0.0f;
   info->compareEnable           = VK_FALSE;
   info->compareOp               = VK_COMPARE_OP_ALWAYS;
   info->borderColor             = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
   info->unnormalizedCoordinates = VK_FALSE;
}

/* Used where nothing else is bound */
static bool point_sampler_create(void)
{
   VkSamplerCreateInfo info;
   sampler_info_init(&info);
   info.magFilter     = VK_FILTER_NEAREST;
   info.minFilter     = VK_FILTER_NEAREST;
   info.mipmapMode    = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   info.addressModeU  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
   info.addressModeV  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
   info.maxAnisotropy = 1.0f;
   info.minLod        = FLT_MIN;
   info.maxLod        = FLT_MAX;
   g_vulkan_objects.point_sampler = sampler_create(&info);
   return g_vulkan_objects.point_sampler != VK_NULL_HANDLE;
}

VkSampler vulkan_get_sampler(const struct gfx_sampler_state *state)
{
   /* wrap 3 is never set; clamped as 0 is */
   static const VkSamplerAddressMode address_modes[4] = {
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
      VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
   };
   const uint32_t tm0 = state->tm0;
   const uint32_t tm1 = state->tm1;
   const uint64_t key = tm0 | (uint64_t)tm1 << 32;
   struct sampler_slot *slot;
   VkSamplerCreateInfo info;
   VkSampler sampler;

   slot = sampler_find(s_objects.samplers, s_objects.sampler_capacity, key);
   if (slot->used)
      return slot->sampler;

   sampler_info_init(&info);
   info.magFilter    = TM0_MAG_LINEAR(tm0) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
   info.minFilter    = TM0_MIN_LINEAR(tm0) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
   info.mipmapMode   = TM0_MIP_LINEAR(tm0) ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                           : VK_SAMPLER_MIPMAP_MODE_NEAREST;
   info.addressModeU = address_modes[TM0_WRAP_U(tm0)];
   info.addressModeV = address_modes[TM0_WRAP_V(tm0)];
   info.mipLodBias   = TM0_LOD_BIAS(tm0);
   info.minLod       = TM1_MIN_LOD(tm1);
   info.maxLod       = TM1_MAX_LOD(tm1);
   if (TM0_ANISOTROPY(tm0) != 0 && g_vulkan.info.features.samplerAnisotropy)
   {
      /* no more than the device has */
      const float wanted    = (float)(1u << TM0_ANISOTROPY(tm0));
      const float most      = g_vulkan.info.max_sampler_anisotropy;
      info.anisotropyEnable = VK_TRUE;
      info.maxAnisotropy    = most < wanted ? most : wanted;
   }
   sampler = sampler_create(&info);

   if ((s_objects.num_samplers + 1) * 2 > s_objects.sampler_capacity)
   {
      if (!samplers_grow())
         return sampler; /* not kept: made again the next time */
      slot = sampler_find(s_objects.samplers, s_objects.sampler_capacity, key);
   }
   slot->key     = key;
   slot->sampler = sampler;
   slot->used    = 1;
   s_objects.num_samplers++;
   return sampler;
}

/* ---- layouts */

/* A binding of count descriptors, read by stages */
static void binding_set(VkDescriptorSetLayoutBinding *out, uint32_t binding,
      VkDescriptorType type, uint32_t count, VkShaderStageFlags stages)
{
   out->binding            = binding;
   out->descriptorType     = type;
   out->descriptorCount    = count;
   out->stageFlags         = stages;
   out->pImmutableSamplers = NULL;
}

/* Bindings of one descriptor each, count of them from first on */
static VkDescriptorSetLayoutBinding *bindings_fill(VkDescriptorSetLayoutBinding *out,
      uint32_t first, uint32_t count, VkDescriptorType type, VkShaderStageFlags stages)
{
   uint32_t i;
   for (i = 0; i < count; i++)
      binding_set(out++, first + i, type, 1, stages);
   return out;
}

uint32_t vulkan_most_descriptors_per_set(VkDescriptorType type)
{
   uint32_t i;
   for (i = 0; i < s_objects.num_set_types; i++)
      if (s_objects.set_types[i] == type)
         return s_objects.set_counts[i];
   return 0;
}

/* A set of count descriptors of type, for the most there are */
static void set_types_add(VkDescriptorType type, uint32_t count)
{
   uint32_t i = 0;
   while (i < s_objects.num_set_types && s_objects.set_types[i] != type)
      i++;
   if (i == MAX_SET_DESCRIPTOR_TYPES)
      return;
   if (i == s_objects.num_set_types)
   {
      s_objects.set_types[i]  = type;
      s_objects.set_counts[i] = 0;
      s_objects.num_set_types++;
   }
   if (count > s_objects.set_counts[i])
      s_objects.set_counts[i] = count;
}

static bool set_layout_create(enum vulkan_descriptor_set_layout layout,
      const VkDescriptorSetLayoutBinding *bindings, uint32_t count)
{
   VkDescriptorSetLayoutCreateInfo info;
   VkResult res;
   uint32_t i, j;

   for (i = 0; i < count; i++)
   {
      uint32_t of_type = 0;
      for (j = 0; j < count; j++)
         if (bindings[j].descriptorType == bindings[i].descriptorType)
            of_type += bindings[j].descriptorCount;
      set_types_add(bindings[i].descriptorType, of_type);
   }

   info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   info.pNext        = NULL;
   info.flags        = 0;
   info.bindingCount = count;
   info.pBindings    = bindings;
   res = vkCreateDescriptorSetLayout(g_vulkan.device, &info, NULL,
         &g_vulkan_objects.set_layouts[layout]);
   if (res == VK_SUCCESS)
      return true;
   LOG_VULKAN_ERROR(res, "vkCreateDescriptorSetLayout failed: ");
   return false;
}

static bool set_layouts_create(void)
{
   const VkShaderStageFlags vertex_pixel =
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   const bool expand        = video_config_vs_line_point_expand(&g_ActiveConfig);
   const bool gs            = g_backend_info.bSupportsGeometryShaders;
   VkShaderStageFlags gs_by = VK_SHADER_STAGE_GEOMETRY_BIT;
   VkDescriptorSetLayoutBinding b[19];
   VkDescriptorSetLayoutBinding *end;
   uint32_t num_ubos;

   s_objects.num_set_types = 0;

   /* The motion vector block is last, and only there with motion vectors (which need geometry
    * shaders); without it the geometry shaders' is last, and only there with them or with the
    * vertex shaders' expansion of lines and points, which reads it */
   if (expand)
      gs_by = gs ? gs_by | VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_VERTEX_BIT;
   binding_set(&b[0], UBO_DESCRIPTOR_SET_BINDING_PS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
         VK_SHADER_STAGE_FRAGMENT_BIT);
   binding_set(&b[1], UBO_DESCRIPTOR_SET_BINDING_VS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
         vertex_pixel);
   binding_set(&b[2], UBO_DESCRIPTOR_SET_BINDING_CUST, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
         1, vertex_pixel);
   binding_set(&b[3], UBO_DESCRIPTOR_SET_BINDING_GS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
         gs_by);
   binding_set(&b[4], UBO_DESCRIPTOR_SET_BINDING_MV, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
         VK_SHADER_STAGE_VERTEX_BIT);
   num_ubos = g_backend_info.bSupportsMotionVectors ? 5 : (expand || gs) ? 4 : 3;
   if (!set_layout_create(DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS, b, num_ubos))
      return false;

   /* the game's eight textures are an array the ubershaders index */
   binding_set(&b[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8,
         VK_SHADER_STAGE_FRAGMENT_BIT);
   bindings_fill(&b[1], 8, 8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         VK_SHADER_STAGE_FRAGMENT_BIT);
   if (!set_layout_create(DESCRIPTOR_SET_LAYOUT_STANDARD_SAMPLERS, b, 9))
      return false;

   /* the bounding box, then the dynamic vertex loader's vertices, where there is one */
   binding_set(&b[0], 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
   binding_set(&b[1], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
   if (!set_layout_create(DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS, b,
            g_backend_info.bSupportsDynamicVertexLoader ? 2 : 1))
      return false;

   binding_set(&b[0], 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
         vertex_pixel | VK_SHADER_STAGE_GEOMETRY_BIT);
   if (!set_layout_create(DESCRIPTOR_SET_LAYOUT_UTILITY_UNIFORM_BUFFER, b, 1))
      return false;

   end = bindings_fill(b, 0, NUM_UTILITY_PIXEL_SAMPLERS,
         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
   end = bindings_fill(end, NUM_UTILITY_PIXEL_SAMPLERS, 1,
         VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_SHADER_STAGE_FRAGMENT_BIT);
   if (!set_layout_create(DESCRIPTOR_SET_LAYOUT_UTILITY_SAMPLERS, b, (uint32_t)(end - b)))
      return false;

   end = bindings_fill(b, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
         VK_SHADER_STAGE_COMPUTE_BIT);
   end = bindings_fill(end, COMPUTE_BINDING_SAMPLERS, NUM_COMPUTE_SAMPLERS,
         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_COMPUTE_BIT);
   end = bindings_fill(end, COMPUTE_BINDING_TEXEL_BUFFERS, NUM_COMPUTE_TEXEL_BUFFERS,
         VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT);
   end = bindings_fill(end, COMPUTE_BINDING_IMAGES, NUM_COMPUTE_SAMPLERS,
         VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_SHADER_STAGE_COMPUTE_BIT);
   return set_layout_create(DESCRIPTOR_SET_LAYOUT_COMPUTE, b, (uint32_t)(end - b));
}

/* A pipeline layout of count descriptor sets, consecutive ones */
static bool pipeline_layout_create(enum vulkan_pipeline_layout layout,
      enum vulkan_descriptor_set_layout first_set, uint32_t count)
{
   VkPipelineLayoutCreateInfo info;
   VkResult res;
   info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   info.pNext                  = NULL;
   info.flags                  = 0;
   info.setLayoutCount         = count;
   info.pSetLayouts            = &g_vulkan_objects.set_layouts[first_set];
   info.pushConstantRangeCount = 0;
   info.pPushConstantRanges    = NULL;
   res = vkCreatePipelineLayout(g_vulkan.device, &info, NULL,
         &g_vulkan_objects.pipeline_layouts[layout]);
   if (res == VK_SUCCESS)
      return true;
   LOG_VULKAN_ERROR(res, "vkCreatePipelineLayout failed: ");
   return false;
}

static bool pipeline_layouts_create(void)
{
   /* the storage buffers' set is last, and only there with what uses one */
   const bool ssbos = g_backend_info.bSupportsBBox
      || video_config_vs_line_point_expand(&g_ActiveConfig);
   const bool uber_ssbos = ssbos || g_backend_info.bSupportsDynamicVertexLoader;
   return pipeline_layout_create(PIPELINE_LAYOUT_STANDARD,
            DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS, ssbos ? 3 : 2)
      && pipeline_layout_create(PIPELINE_LAYOUT_UBER,
            DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS, uber_ssbos ? 3 : 2)
      && pipeline_layout_create(PIPELINE_LAYOUT_UTILITY,
            DESCRIPTOR_SET_LAYOUT_UTILITY_UNIFORM_BUFFER, 2)
      && pipeline_layout_create(PIPELINE_LAYOUT_COMPUTE, DESCRIPTOR_SET_LAYOUT_COMPUTE, 1);
}

/* ---- render passes */

/* An attachment kept in layout from the pass's start to its end */
static void attachment_set(VkAttachmentDescription *out, VkAttachmentReference *reference,
      uint32_t index, VkFormat format, uint32_t samples, VkAttachmentLoadOp load_op,
      VkImageLayout layout)
{
   out->flags            = 0;
   out->format           = format;
   out->samples          = (VkSampleCountFlagBits)samples;
   out->loadOp           = load_op;
   out->storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
   out->stencilLoadOp    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   out->stencilStoreOp   = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   out->initialLayout    = layout;
   out->finalLayout      = layout;
   reference->attachment = index;
   reference->layout     = layout;
}

VkRenderPass vulkan_get_render_pass(VkFormat color_format, VkFormat depth_format,
      VkFormat mv_format, uint32_t samples, VkAttachmentLoadOp load_op)
{
   /* as the framebuffer lists its views; the pass writes the colour, then the motion vectors */
   VkAttachmentDescription attachments[3];
   VkAttachmentReference colors[2];
   VkAttachmentReference depth;
   VkSubpassDescription subpass;
   VkRenderPassCreateInfo info;
   struct render_pass_slot *slot;
   VkRenderPass pass;
   VkResult res;
   uint32_t count      = 0;
   uint32_t num_colors = 0;
   uint32_t i;

   for (i = 0; i < s_objects.num_render_passes; i++)
   {
      slot = &s_objects.render_passes[i];
      if (slot->color_format == color_format && slot->depth_format == depth_format
            && slot->mv_format == mv_format && slot->samples == samples
            && slot->load_op == load_op)
         return slot->pass;
   }
   if (s_objects.num_render_passes == MAX_RENDER_PASSES)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Too many Vulkan render passes");
      return VK_NULL_HANDLE;
   }

   subpass.flags                   = 0;
   subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
   subpass.inputAttachmentCount    = 0;
   subpass.pInputAttachments       = NULL;
   subpass.pResolveAttachments     = NULL;
   subpass.pDepthStencilAttachment = NULL;
   subpass.preserveAttachmentCount = 0;
   subpass.pPreserveAttachments    = NULL;
   if (color_format != VK_FORMAT_UNDEFINED)
   {
      attachment_set(&attachments[count], &colors[num_colors++], count, color_format, samples,
            load_op, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      count++;
   }
   if (depth_format != VK_FORMAT_UNDEFINED)
   {
      attachment_set(&attachments[count], &depth, count, depth_format, samples, load_op,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
      count++;
      subpass.pDepthStencilAttachment = &depth;
   }
   if (num_colors && mv_format != VK_FORMAT_UNDEFINED)
   {
      attachment_set(&attachments[count], &colors[num_colors++], count, mv_format, samples,
            load_op, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      count++;
   }
   subpass.colorAttachmentCount = num_colors;
   subpass.pColorAttachments    = num_colors ? colors : NULL;

   info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   info.pNext           = NULL;
   info.flags           = 0;
   info.attachmentCount = count;
   info.pAttachments    = attachments;
   info.subpassCount    = 1;
   info.pSubpasses      = &subpass;
   info.dependencyCount = 0;
   info.pDependencies   = NULL;
   res = vkCreateRenderPass(g_vulkan.device, &info, NULL, &pass);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateRenderPass failed: ");
      return VK_NULL_HANDLE;
   }

   slot               = &s_objects.render_passes[s_objects.num_render_passes++];
   slot->color_format = color_format;
   slot->depth_format = depth_format;
   slot->mv_format    = mv_format;
   slot->samples      = samples;
   slot->load_op      = load_op;
   slot->pass         = pass;
   return pass;
}

/* ---- the driver's pipeline cache: one for all games, for what their shaders have in common */

static VkResult pipeline_cache_make(const void *data, size_t size)
{
   VkPipelineCacheCreateInfo info;
   info.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
   info.pNext           = NULL;
   info.flags           = 0;
   info.initialDataSize = size;
   info.pInitialData    = data;
   return vkCreatePipelineCache(g_vulkan.device, &info, NULL, &g_vulkan_objects.pipeline_cache);
}

static bool pipeline_cache_create_empty(void)
{
   const VkResult res = pipeline_cache_make(NULL, 0);
   if (res == VK_SUCCESS)
      return true;
   LOG_VULKAN_ERROR(res, "vkCreatePipelineCache failed: ");
   return false;
}

static void pipeline_cache_destroy(void)
{
   vkDestroyPipelineCache(g_vulkan.device, g_vulkan_objects.pipeline_cache, NULL);
   g_vulkan_objects.pipeline_cache = VK_NULL_HANDLE;
}

/* What is wrong with the data for the device in use; NULL for nothing */
static const char *pipeline_cache_wrong(const uint8_t *data, size_t size)
{
   struct pipeline_cache_header header;
   if (size < sizeof(header))
      return "header";
   memcpy(&header, data, sizeof(header));
   if (header.length < sizeof(header))
      return "header length";
   if (header.version != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
      return "header version";
   if (header.vendor_id != g_vulkan.info.vendor_id)
      return "vendor ID";
   if (header.device_id != g_vulkan.info.device_id)
      return "device ID";
   if (memcmp(header.uuid, g_vulkan.info.pipeline_cache_uuid, VK_UUID_SIZE) != 0)
      return "UUID";
   return NULL;
}

/* The one entry there is: the cache is made from it where it lies in the mapped file */
static void pipeline_cache_read_entry(void *user, const void *key, const uint8_t *value,
      uint32_t size)
{
   struct pipeline_cache_read *read = (struct pipeline_cache_read*)user;
   const char *wrong;
   (void)key;
   if (++read->count != 1 || !size)
      return;
   wrong = pipeline_cache_wrong(value, size);
   if (wrong)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Pipeline cache failed validation: Invalid %s", wrong);
      read->invalid = true;
      return;
   }
   read->result = pipeline_cache_make(value, size);
}

/* The one of the settings: from the disk, or empty */
static bool pipeline_cache_load(void)
{
   struct pipeline_cache_read read;
   disk_cache_t disk_cache;

   vulkan_pipeline_cache_path(s_objects.pipeline_cache_path,
         sizeof(s_objects.pipeline_cache_path));
   if (!g_ActiveConfig.bShaderCache)
      return pipeline_cache_create_empty();

   read.result  = VK_INCOMPLETE;
   read.count   = 0;
   read.invalid = false;
   disk_cache_init(&disk_cache, sizeof(uint32_t));
   disk_cache_open(&disk_cache, s_objects.pipeline_cache_path, pipeline_cache_read_entry, &read);
   disk_cache_free(&disk_cache);

   if (read.invalid)
      common_file_delete(s_objects.pipeline_cache_path);
   else if (read.count == 1 && read.result == VK_SUCCESS)
      return true;
   else if (read.count > 1 && read.result == VK_SUCCESS)
      pipeline_cache_destroy();
   else if (read.result != VK_INCOMPLETE)
      LOG_VULKAN_ERROR(read.result, "vkCreatePipelineCache failed, trying empty cache: ");
   return pipeline_cache_create_empty();
}

void vulkan_save_pipeline_cache(void)
{
   /* a single entry, keyed 1, which the driver writes where it is stored from; the file is only
    * written where it changed */
   const uint32_t key = 1;
   uint8_t *store;
   size_t size;
   VkResult res;

   if (!g_ActiveConfig.bShaderCache || g_vulkan_objects.pipeline_cache == VK_NULL_HANDLE)
      return;
   res = vkGetPipelineCacheData(g_vulkan.device, g_vulkan_objects.pipeline_cache, &size, NULL);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData failed: ");
      return;
   }
   store = (uint8_t*)malloc(disk_cache_single_size(sizeof(key), (uint32_t)size));
   if (!store)
      return;
   res = vkGetPipelineCacheData(g_vulkan.device, g_vulkan_objects.pipeline_cache, &size,
         disk_cache_single_value(store, sizeof(key)));
   if (res == VK_SUCCESS)
      disk_cache_write_single(s_objects.pipeline_cache_path, &key, sizeof(key), store,
            (uint32_t)size);
   else
      LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData failed: ");
   free(store);
}

void vulkan_reload_pipeline_cache(void)
{
   vulkan_save_pipeline_cache();
   vkDestroyPipelineCache(g_vulkan.device, s_objects.old_pipeline_cache, NULL);
   s_objects.old_pipeline_cache    = g_vulkan_objects.pipeline_cache;
   g_vulkan_objects.pipeline_cache = VK_NULL_HANDLE;
   pipeline_cache_load();
}

/* ---- all of them */

bool vulkan_objects_create(void)
{
   vulkan_pipelines_init();
   vulkan_shaders_init();
   vulkan_textures_init();

   /* the sampler table is there before the first one a game asks for */
   if (!set_layouts_create() || !pipeline_layouts_create() || !point_sampler_create()
         || !samplers_grow())
      return false;
   if (!vulkan_stream_buffer_init(&g_vulkan_objects.texture_upload,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT, TEXTURE_UPLOAD_BUFFER_SIZE, VK_HEAP_UPLOAD_CACHED))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to create texture upload buffer");
      return false;
   }
   return pipeline_cache_load();
}

void vulkan_objects_destroy(void)
{
   uint32_t i;
   if (g_vulkan.device == VK_NULL_HANDLE)
      return;
   vulkan_pipelines_destroy_libraries();
   pipeline_cache_destroy();
   vkDestroyPipelineCache(g_vulkan.device, s_objects.old_pipeline_cache, NULL);
   s_objects.old_pipeline_cache = VK_NULL_HANDLE;
   vulkan_clear_samplers();
   free(s_objects.samplers);
   s_objects.samplers         = NULL;
   s_objects.sampler_capacity = 0;
   vkDestroySampler(g_vulkan.device, g_vulkan_objects.point_sampler, NULL);
   for (i = 0; i < NUM_PIPELINE_LAYOUTS; i++)
      vkDestroyPipelineLayout(g_vulkan.device, g_vulkan_objects.pipeline_layouts[i], NULL);
   for (i = 0; i < NUM_DESCRIPTOR_SET_LAYOUTS; i++)
      vkDestroyDescriptorSetLayout(g_vulkan.device, g_vulkan_objects.set_layouts[i], NULL);
   for (i = 0; i < s_objects.num_render_passes; i++)
      vkDestroyRenderPass(g_vulkan.device, s_objects.render_passes[i].pass, NULL);
   s_objects.num_render_passes = 0;
   vulkan_stream_buffer_free(&g_vulkan_objects.texture_upload);
   memset(&g_vulkan_objects, 0, sizeof(g_vulkan_objects));
}
