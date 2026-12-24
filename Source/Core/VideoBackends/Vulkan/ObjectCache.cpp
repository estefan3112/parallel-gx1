// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/ObjectCacheC.h"

#include "VideoBackends/Vulkan/VKPipeline.h"
#include "VideoBackends/Vulkan/VKShader.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <retro_miscellaneous.h>
#include <type_traits>

#include "Common/DiskCache.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "VideoBackends/Vulkan/StreamBuffer.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoBackends/Vulkan/VKVertexFormat.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/Constants.h"
#include "VideoCommon/VideoCommon.h"

namespace Vulkan
{
ObjectCache* g_object_cache = nullptr;

/* The most of each type of descriptor that one set of any layout holds */
static VkDescriptorType s_set_descriptor_types[8];
static u32 s_most_set_descriptors[8];
static u32 s_num_set_descriptor_types;

ObjectCache::ObjectCache() = default;

ObjectCache::~ObjectCache()
{
  VKPipeline::DestroySharedLibraries();
  DestroyPipelineCache();
  DestroySamplers();
  DestroyPipelineLayouts();
  DestroyDescriptorSetLayouts();
  DestroyRenderPassCache();
  vulkan_stream_buffer_free(&m_texture_upload_buffer);
}

bool ObjectCache::Initialize()
{
  VKPipeline::ResetSharedPipelines();
  VKPipeline::CreatePool();
  VKShader::CreatePool();
  VKTexture::CreatePool();
  VKFramebuffer::CreatePool();
  VertexFormat::CreatePool();

  if (!CreateDescriptorSetLayouts())
    return false;

  if (!CreatePipelineLayouts())
    return false;

  if (!CreateStaticSamplers())
    return false;

  /* the sampler table, before the first one a game asks for */
  if (!m_sampler_capacity && !GrowSamplers())
    return false;

  if (!vulkan_stream_buffer_init(&m_texture_upload_buffer, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                 TEXTURE_UPLOAD_BUFFER_SIZE, VK_HEAP_UPLOAD_CACHED))
  {
    PanicAlert("Failed to create texture upload buffer");
    return false;
  }

  if (g_ActiveConfig.bShaderCache)
  {
    if (!LoadPipelineCache())
      return false;
  }
  else
  {
    if (!CreatePipelineCache())
      return false;
  }

  return true;
}

void ObjectCache::Shutdown()
{
  if (g_ActiveConfig.bShaderCache && m_pipeline_cache != VK_NULL_HANDLE)
    SavePipelineCache();
}

void ObjectCache::ClearSamplerCache()
{
  u32 i;
  for (i = 0; i < m_sampler_capacity; i++)
  {
    if (m_samplers[i].used && m_samplers[i].sampler != VK_NULL_HANDLE)
      vkDestroySampler(g_vulkan.device, m_samplers[i].sampler, nullptr);
    m_samplers[i].used = 0;
  }
  m_num_samplers = 0;
}

static u32 SamplerHash(u64 key)
{
  key ^= key >> 33;
  key *= 0xff51afd7ed558ccdULL;
  key ^= key >> 33;
  return static_cast<u32>(key);
}

/* Doubles the table (or makes the first), placing what it held again. */
bool ObjectCache::GrowSamplers()
{
  const u32 capacity = m_sampler_capacity ? m_sampler_capacity * 2 : 256;
  SamplerSlot* const samplers =
      static_cast<SamplerSlot*>(calloc(capacity, sizeof(SamplerSlot)));
  u32 i;
  if (!samplers)
    return false;
  for (i = 0; i < m_sampler_capacity; i++)
  {
    u32 j;
    if (!m_samplers[i].used)
      continue;
    j = SamplerHash(m_samplers[i].key) & (capacity - 1);
    while (samplers[j].used)
      j = (j + 1) & (capacity - 1);
    samplers[j] = m_samplers[i];
  }
  free(m_samplers);
  m_samplers = samplers;
  m_sampler_capacity = capacity;
  return true;
}

void ObjectCache::DestroySamplers()
{
  ClearSamplerCache();
  free(m_samplers);
  m_samplers = nullptr;
  m_sampler_capacity = 0;

  if (m_point_sampler != VK_NULL_HANDLE)
  {
    vkDestroySampler(g_vulkan.device, m_point_sampler, nullptr);
    m_point_sampler = VK_NULL_HANDLE;
  }

  if (m_linear_sampler != VK_NULL_HANDLE)
  {
    vkDestroySampler(g_vulkan.device, m_linear_sampler, nullptr);
    m_linear_sampler = VK_NULL_HANDLE;
  }
}

bool ObjectCache::CreateDescriptorSetLayouts()
{
  // The geometry shader buffer must be last in this binding set, as we don't include it
  // if geometry shaders are not supported by the device. See the decrement below.
  static const VkDescriptorSetLayoutBinding standard_ubo_bindings[5]{
      {UBO_DESCRIPTOR_SET_BINDING_PS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_FRAGMENT_BIT},
      {UBO_DESCRIPTOR_SET_BINDING_VS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT},
      {UBO_DESCRIPTOR_SET_BINDING_CUST, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT},
      {UBO_DESCRIPTOR_SET_BINDING_GS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_GEOMETRY_BIT},
      {UBO_DESCRIPTOR_SET_BINDING_MV, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_VERTEX_BIT},
  };

  constexpr u32 MAX_PIXEL_SAMPLER_ARRAY_SIZE = 8;
  constexpr u32 TOTAL_PIXEL_SAMPLER_BINDINGS =
      1 + (VideoCommon::MAX_PIXEL_SHADER_SAMPLERS - MAX_PIXEL_SAMPLER_ARRAY_SIZE);
  static_assert(VideoCommon::MAX_PIXEL_SHADER_SAMPLERS == 16, "Update descriptor sampler bindings");

  static const VkDescriptorSetLayoutBinding standard_sampler_bindings[TOTAL_PIXEL_SAMPLER_BINDINGS]{
      {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_PIXEL_SAMPLER_ARRAY_SIZE,
       VK_SHADER_STAGE_FRAGMENT_BIT},
      {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {13, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {14, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
  };

  // The dynamic veretex loader's vertex buffer must be last here, for similar reasons
  static const VkDescriptorSetLayoutBinding standard_ssbo_bindings[2]{
      {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT},
  };

  static const VkDescriptorSetLayoutBinding utility_ubo_bindings[1]{
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_GEOMETRY_BIT | VK_SHADER_STAGE_FRAGMENT_BIT},
  };

  // Utility samplers aren't dynamically indexed.
  static const VkDescriptorSetLayoutBinding utility_sampler_bindings[9]{
      {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
      {8, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
  };

  static const VkDescriptorSetLayoutBinding compute_set_bindings[19]{
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {9, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {10, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {12, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {13, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {14, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {15, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
      {18, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
  };

  VkDescriptorSetLayoutBinding ubo_bindings[ARRAY_SIZE(standard_ubo_bindings)];
  std::memcpy(ubo_bindings, standard_ubo_bindings, sizeof(ubo_bindings));

  VkDescriptorSetLayoutCreateInfo create_infos[NUM_DESCRIPTOR_SET_LAYOUTS]{
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(ubo_bindings)), ubo_bindings},
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(standard_sampler_bindings)), standard_sampler_bindings},
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(standard_ssbo_bindings)), standard_ssbo_bindings},
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(utility_ubo_bindings)), utility_ubo_bindings},
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(utility_sampler_bindings)), utility_sampler_bindings},
      {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(compute_set_bindings)), compute_set_bindings},
  };

  // Don't set the GS bit if geometry shaders aren't available.
  if (video_config_vs_line_point_expand(&g_ActiveConfig))
  {
    if (g_backend_info.bSupportsGeometryShaders)
      ubo_bindings[UBO_DESCRIPTOR_SET_BINDING_GS].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
    else
      ubo_bindings[UBO_DESCRIPTOR_SET_BINDING_GS].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
  }
  // The motion vector block is last, and only there with motion vectors (which need geometry
  // shaders): without it, the GS block is last, and only there with geometry shaders or the
  // vertex shaders' expansion
  if (!g_backend_info.bSupportsMotionVectors)
    create_infos[DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS].bindingCount--;
  if (!g_backend_info.bSupportsMotionVectors &&
      !video_config_vs_line_point_expand(&g_ActiveConfig) &&
      !g_backend_info.bSupportsGeometryShaders)
  {
    create_infos[DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS].bindingCount--;
  }

  // Remove the dynamic vertex loader's buffer if it'll never be needed
  if (!g_backend_info.bSupportsDynamicVertexLoader)
    create_infos[DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS].bindingCount--;

  /* each type's most descriptors in one set, over the layouts, for the pools */
  s_num_set_descriptor_types = 0;
  std::memset(s_most_set_descriptors, 0, sizeof(s_most_set_descriptors));
  for (size_t i = 0; i < ARRAY_SIZE(create_infos); i++)
  {
    u32 counts[8] = {};
    VkDescriptorType types[8];
    u32 num_types = 0;
    for (u32 b = 0; b < create_infos[i].bindingCount; b++)
    {
      const VkDescriptorSetLayoutBinding& binding = create_infos[i].pBindings[b];
      u32 t = 0;
      while (t < num_types && types[t] != binding.descriptorType)
        t++;
      if (t == num_types)
      {
        if (num_types == 8)
          continue;
        types[num_types++] = binding.descriptorType;
      }
      counts[t] += binding.descriptorCount;
    }
    for (u32 t = 0; t < num_types; t++)
    {
      u32 k = 0;
      while (k < s_num_set_descriptor_types && s_set_descriptor_types[k] != types[t])
        k++;
      if (k == s_num_set_descriptor_types)
      {
        if (k == 8)
          continue;
        s_set_descriptor_types[s_num_set_descriptor_types++] = types[t];
      }
      if (counts[t] > s_most_set_descriptors[k])
        s_most_set_descriptors[k] = counts[t];
    }
  }

  for (size_t i = 0; i < ARRAY_SIZE(create_infos); i++)
  {
    VkResult res = vkCreateDescriptorSetLayout(g_vulkan.device, &create_infos[i], nullptr,
                                               &m_descriptor_set_layouts[i]);
    if (res != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR(res, "vkCreateDescriptorSetLayout failed: ");
      return false;
    }
  }

  return true;
}

void ObjectCache::DestroyDescriptorSetLayouts()
{
  for (VkDescriptorSetLayout layout : m_descriptor_set_layouts)
  {
    if (layout != VK_NULL_HANDLE)
      vkDestroyDescriptorSetLayout(g_vulkan.device, layout, nullptr);
  }
}

bool ObjectCache::CreatePipelineLayouts()
{
  // Descriptor sets for each pipeline layout.
  // In the standard set, the SSBO must be the last descriptor, as we do not include it
  // when fragment stores and atomics are not supported by the device.
  const VkDescriptorSetLayout standard_sets[3]{
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS],
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_SAMPLERS],
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS],
  };
  const VkDescriptorSetLayout uber_sets[3]{
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS],
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_SAMPLERS],
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS],
  };
  const VkDescriptorSetLayout utility_sets[2]{
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_UTILITY_UNIFORM_BUFFER],
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_UTILITY_SAMPLERS],
  };
  const VkDescriptorSetLayout compute_sets[1]{
      m_descriptor_set_layouts[DESCRIPTOR_SET_LAYOUT_COMPUTE],
  };

  // Info for each pipeline layout
  VkPipelineLayoutCreateInfo pipeline_layout_info[NUM_PIPELINE_LAYOUTS]{
      // Standard
      {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(standard_sets)), standard_sets, 0, nullptr},

      // Uber
      {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(uber_sets)), uber_sets, 0, nullptr},

      // Utility
      {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(utility_sets)), utility_sets, 0, nullptr},

      // Compute
      {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0,
       static_cast<u32>(ARRAY_SIZE(compute_sets)), compute_sets, 0, nullptr},
  };

  const bool ssbos_in_standard =
      g_backend_info.bSupportsBBox || video_config_vs_line_point_expand(&g_ActiveConfig);

  // If bounding box is unsupported, don't bother with the SSBO descriptor set.
  if (!ssbos_in_standard)
    pipeline_layout_info[PIPELINE_LAYOUT_STANDARD].setLayoutCount--;
  // If neither SSBO-using feature is supported, skip in ubershaders too
  if (!ssbos_in_standard && !g_backend_info.bSupportsDynamicVertexLoader)
    pipeline_layout_info[PIPELINE_LAYOUT_UBER].setLayoutCount--;

  for (size_t i = 0; i < ARRAY_SIZE(pipeline_layout_info); i++)
  {
    VkResult res;
    if ((res = vkCreatePipelineLayout(g_vulkan.device, &pipeline_layout_info[i], nullptr,
                                      &m_pipeline_layouts[i])) != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR(res, "vkCreatePipelineLayout failed: ");
      return false;
    }
  }

  return true;
}

void ObjectCache::DestroyPipelineLayouts()
{
  for (VkPipelineLayout layout : m_pipeline_layouts)
  {
    if (layout != VK_NULL_HANDLE)
      vkDestroyPipelineLayout(g_vulkan.device, layout, nullptr);
  }
}

bool ObjectCache::CreateStaticSamplers()
{
  VkSamplerCreateInfo create_info = {
      VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,    // VkStructureType         sType
      nullptr,                                  // const void*             pNext
      0,                                        // VkSamplerCreateFlags    flags
      VK_FILTER_NEAREST,                        // VkFilter                magFilter
      VK_FILTER_NEAREST,                        // VkFilter                minFilter
      VK_SAMPLER_MIPMAP_MODE_NEAREST,           // VkSamplerMipmapMode     mipmapMode
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,  // VkSamplerAddressMode    addressModeU
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,  // VkSamplerAddressMode    addressModeV
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,    // VkSamplerAddressMode    addressModeW
      0.0f,                                     // float                   mipLodBias
      VK_FALSE,                                 // VkBool32                anisotropyEnable
      1.0f,                                     // float                   maxAnisotropy
      VK_FALSE,                                 // VkBool32                compareEnable
      VK_COMPARE_OP_ALWAYS,                     // VkCompareOp             compareOp
      std::numeric_limits<float>::min(),        // float                   minLod
      std::numeric_limits<float>::max(),        // float                   maxLod
      VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,  // VkBorderColor           borderColor
      VK_FALSE                                  // VkBool32                unnormalizedCoordinates
  };

  VkResult res = vkCreateSampler(g_vulkan.device, &create_info, nullptr, &m_point_sampler);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateSampler failed: ");
    return false;
  }

  // Most fields are shared across point<->linear samplers, so only change those necessary.
  create_info.minFilter = VK_FILTER_LINEAR;
  create_info.magFilter = VK_FILTER_LINEAR;
  create_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  res = vkCreateSampler(g_vulkan.device, &create_info, nullptr, &m_linear_sampler);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateSampler failed: ");
    return false;
  }

  return true;
}

VkSampler ObjectCache::GetSampler(const SamplerState& info)
{
  const u64 key = info.Hex();
  u32 slot = 0;
  if (m_sampler_capacity)
  {
    slot = SamplerHash(key) & (m_sampler_capacity - 1);
    while (m_samplers[slot].used)
    {
      if (m_samplers[slot].key == key)
        return m_samplers[slot].sampler;
      slot = (slot + 1) & (m_sampler_capacity - 1);
    }
  }

  static constexpr VkFilter filters[4] = {VK_FILTER_NEAREST, VK_FILTER_LINEAR};
  static constexpr VkSamplerMipmapMode mipmap_modes[2] = {VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                                          VK_SAMPLER_MIPMAP_MODE_LINEAR};
  static constexpr VkSamplerAddressMode address_modes[4] = {
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
      VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};

  VkSamplerCreateInfo create_info = {
      VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,      // VkStructureType         sType
      nullptr,                                    // const void*             pNext
      0,                                          // VkSamplerCreateFlags    flags
      filters[u32(info.tm0.mag_filter)],          // VkFilter                magFilter
      filters[u32(info.tm0.min_filter)],          // VkFilter                minFilter
      mipmap_modes[u32(info.tm0.mipmap_filter)],  // VkSamplerMipmapMode mipmapMode
      address_modes[u32(info.tm0.wrap_u)],        // VkSamplerAddressMode    addressModeU
      address_modes[u32(info.tm0.wrap_v)],        // VkSamplerAddressMode    addressModeV
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,      // VkSamplerAddressMode    addressModeW
      info.tm0.lod_bias / 256.0f,                 // float                   mipLodBias
      VK_FALSE,                                   // VkBool32                anisotropyEnable
      0.0f,                                       // float                   maxAnisotropy
      VK_FALSE,                                   // VkBool32                compareEnable
      VK_COMPARE_OP_ALWAYS,                       // VkCompareOp             compareOp
      info.tm1.min_lod / 16.0f,                   // float                   minLod
      info.tm1.max_lod / 16.0f,                   // float                   maxLod
      VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,    // VkBorderColor           borderColor
      VK_FALSE                                    // VkBool32                unnormalizedCoordinates
  };

  // Can we use anisotropic filtering with this sampler?
  if (info.tm0.anisotropic_filtering != 0 && g_vulkan.info.features.samplerAnisotropy)
  {
    // Cap anisotropy to device limits.
    create_info.anisotropyEnable = VK_TRUE;
    create_info.maxAnisotropy = std::min(static_cast<float>(1 << info.tm0.anisotropic_filtering),
                                         g_vulkan.info.max_sampler_anisotropy);
  }

  VkSampler sampler = VK_NULL_HANDLE;
  VkResult res = vkCreateSampler(g_vulkan.device, &create_info, nullptr, &sampler);
  if (res != VK_SUCCESS)
    LOG_VULKAN_ERROR(res, "vkCreateSampler failed: ");

  // Store it even if it failed
  if ((m_num_samplers + 1) * 2 > m_sampler_capacity)
  {
    if (!GrowSamplers())
      return sampler; /* not kept: made again the next time */
    slot = SamplerHash(key) & (m_sampler_capacity - 1);
    while (m_samplers[slot].used)
      slot = (slot + 1) & (m_sampler_capacity - 1);
  }
  m_samplers[slot].key = key;
  m_samplers[slot].sampler = sampler;
  m_samplers[slot].used = 1;
  m_num_samplers++;
  return sampler;
}

VkRenderPass ObjectCache::GetRenderPass(VkFormat color_format, VkFormat depth_format,
                                        u32 multisamples, VkAttachmentLoadOp load_op,
                                        VkFormat mv_format)
{
  u32 i;
  for (i = 0; i < m_num_render_passes; i++)
  {
    const RenderPassSlot* const slot = &m_render_passes[i];
    if (slot->color_format == color_format && slot->depth_format == depth_format &&
        slot->mv_format == mv_format && slot->multisamples == multisamples &&
        slot->load_op == load_op)
    {
      return slot->pass;
    }
  }
  if (m_num_render_passes == MAX_RENDER_PASSES)
  {
    ERROR_LOG(VIDEO, "Too many Vulkan render passes");
    return VK_NULL_HANDLE;
  }

  /* the colour attachment, then depth, then the motion vectors: as the
   * framebuffer lists their views; the subpass writes colour then motion */
  VkAttachmentDescription attachments[3];
  VkAttachmentReference color_reference[2];
  VkAttachmentReference depth_reference;
  u32 num_attachments = 0;
  const bool has_color = color_format != VK_FORMAT_UNDEFINED;
  const bool has_depth = depth_format != VK_FORMAT_UNDEFINED;
  if (has_color)
  {
    color_reference[0].attachment = num_attachments;
    color_reference[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[num_attachments++] = {
        0, color_format, static_cast<VkSampleCountFlagBits>(multisamples), load_op,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  }
  if (has_depth)
  {
    depth_reference.attachment = num_attachments;
    depth_reference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[num_attachments++] = {
        0, depth_format, static_cast<VkSampleCountFlagBits>(multisamples), load_op,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  }
  const bool has_mv = has_color && mv_format != VK_FORMAT_UNDEFINED;
  if (has_mv)
  {
    color_reference[1].attachment = num_attachments;
    color_reference[1].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[num_attachments++] = {0,
                                      mv_format,
                                      static_cast<VkSampleCountFlagBits>(multisamples),
                                      load_op,
                                      VK_ATTACHMENT_STORE_OP_STORE,
                                      VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                      VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  }

  VkSubpassDescription subpass = {
      0,       VK_PIPELINE_BIND_POINT_GRAPHICS,        0,
      nullptr, has_color ? (has_mv ? 2u : 1u) : 0u,    has_color ? color_reference : nullptr,
      nullptr, has_depth ? &depth_reference : nullptr, 0,
      nullptr};
  VkRenderPassCreateInfo pass_info = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                      nullptr,
                                      0,
                                      num_attachments,
                                      attachments,
                                      1,
                                      &subpass,
                                      0,
                                      nullptr};

  VkRenderPass pass;
  VkResult res = vkCreateRenderPass(g_vulkan.device, &pass_info, nullptr, &pass);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateRenderPass failed: ");
    return VK_NULL_HANDLE;
  }

  RenderPassSlot* const slot = &m_render_passes[m_num_render_passes++];
  slot->color_format = color_format;
  slot->depth_format = depth_format;
  slot->mv_format = mv_format;
  slot->multisamples = multisamples;
  slot->load_op = load_op;
  slot->pass = pass;
  return pass;
}

void ObjectCache::DestroyRenderPassCache()
{
  u32 i;
  for (i = 0; i < m_num_render_passes; i++)
    vkDestroyRenderPass(g_vulkan.device, m_render_passes[i].pass, nullptr);
  m_num_render_passes = 0;
}

bool ObjectCache::CreatePipelineCache()
{
  // Vulkan pipeline caches can be shared between games for shader compile time reduction.
  // This assumes that drivers don't create all pipelines in the cache on load time, only
  // when a lookup occurs that matches a pipeline (or pipeline data) in the cache.
  m_pipeline_cache_filename = GetDiskShaderCacheFileName(API_TYPE_VULKAN, "Pipeline", false, true);

  VkPipelineCacheCreateInfo info = {
      VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,  // VkStructureType            sType
      nullptr,                                       // const void*                pNext
      0,                                             // VkPipelineCacheCreateFlags flags
      0,                                             // size_t                     initialDataSize
      nullptr                                        // const void*                pInitialData
  };

  VkResult res = vkCreatePipelineCache(g_vulkan.device, &info, nullptr, &m_pipeline_cache);
  if (res == VK_SUCCESS)
    return true;

  LOG_VULKAN_ERROR(res, "vkCreatePipelineCache failed: ");
  return false;
}

bool ObjectCache::LoadPipelineCache()
{
  // The cache is made from the stored blob where it lies in the mapped file.
  struct Reader final
  {
    explicit Reader(ObjectCache* cache_) : cache(cache_) {}
    static void Read(void* user, const void*, const u8* value, u32 value_size)
    {
      static_cast<Reader*>(user)->Load(value, value_size);
    }
    void Load(const u8* value, u32 value_size)
    {
      if (++count != 1 || !value_size)
        return;
      if (!cache->ValidatePipelineCache(value, value_size))
      {
        invalid = true;
        return;
      }
      VkPipelineCacheCreateInfo info = {
          VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,  // VkStructureType            sType
          nullptr,                                       // const void*                pNext
          0,                                             // VkPipelineCacheCreateFlags flags
          value_size,                                    // size_t initialDataSize
          value                                          // const void*                pInitialData
      };
      result = vkCreatePipelineCache(g_vulkan.device, &info, nullptr, &cache->m_pipeline_cache);
    }
    ObjectCache* cache;
    VkResult result = VK_INCOMPLETE;
    u32 count = 0;
    bool invalid = false;
  };

  // We have to keep the pipeline cache file name around since when we save it
  // we delete the old one, by which time the game's unique ID is already cleared.
  m_pipeline_cache_filename = GetDiskShaderCacheFileName(API_TYPE_VULKAN, "Pipeline", false, true);

  Reader reader(this);
  {
    disk_cache_t disk_cache;
    disk_cache_init(&disk_cache, sizeof(u32));
    disk_cache_open(&disk_cache, m_pipeline_cache_filename.c_str(), Reader::Read, &reader);
    disk_cache_free(&disk_cache);
  }

  if (reader.invalid)
  {
    // Don't use this data. In fact, we should delete it to prevent it from being used next time.
    common_file_delete(m_pipeline_cache_filename.c_str());
    return CreatePipelineCache();
  }
  if (reader.count == 1 && reader.result == VK_SUCCESS)
    return true;
  if (reader.count > 1 && m_pipeline_cache != VK_NULL_HANDLE)
  {
    vkDestroyPipelineCache(g_vulkan.device, m_pipeline_cache, nullptr);
    m_pipeline_cache = VK_NULL_HANDLE;
  }
  if (reader.result != VK_INCOMPLETE && reader.result != VK_SUCCESS)
    LOG_VULKAN_ERROR(reader.result, "vkCreatePipelineCache failed, trying empty cache: ");
  return CreatePipelineCache();
}

// Based on Vulkan 1.0 specification,
// Table 9.1. Layout for pipeline cache header version VK_PIPELINE_CACHE_HEADER_VERSION_ONE
// NOTE: This data is assumed to be in little-endian format.
#pragma pack(push, 4)
struct VK_PIPELINE_CACHE_HEADER
{
  u32 header_length;
  u32 header_version;
  u32 vendor_id;
  u32 device_id;
  u8 uuid[VK_UUID_SIZE];
};
#pragma pack(pop)
static_assert(std::is_trivially_copyable<VK_PIPELINE_CACHE_HEADER>::value,
              "VK_PIPELINE_CACHE_HEADER must be trivially copyable");

bool ObjectCache::ValidatePipelineCache(const u8* data, size_t data_length)
{
  if (data_length < sizeof(VK_PIPELINE_CACHE_HEADER))
  {
    ERROR_LOG(VIDEO, "Pipeline cache failed validation: Invalid header");
    return false;
  }

  VK_PIPELINE_CACHE_HEADER header;
  std::memcpy(&header, data, sizeof(header));
  if (header.header_length < sizeof(VK_PIPELINE_CACHE_HEADER))
  {
    ERROR_LOG(VIDEO, "Pipeline cache failed validation: Invalid header length");
    return false;
  }

  if (header.header_version != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
  {
    ERROR_LOG(VIDEO, "Pipeline cache failed validation: Invalid header version");
    return false;
  }

  if (header.vendor_id != g_vulkan.info.vendor_id)
  {
    ERROR_LOG(VIDEO,
              "Pipeline cache failed validation: Incorrect vendor ID (file: %#X, device: %#X)",
              header.vendor_id, g_vulkan.info.vendor_id);
    return false;
  }

  if (header.device_id != g_vulkan.info.device_id)
  {
    ERROR_LOG(VIDEO,
              "Pipeline cache failed validation: Incorrect device ID (file: %#X, device: %#X)",
              header.device_id, g_vulkan.info.device_id);
    return false;
  }

  if (std::memcmp(header.uuid, g_vulkan.info.pipeline_cache_uuid, VK_UUID_SIZE) != 0)
  {
    ERROR_LOG(VIDEO, "Pipeline cache failed validation: Incorrect UUID");
    return false;
  }

  return true;
}

void ObjectCache::DestroyPipelineCache()
{
  vkDestroyPipelineCache(g_vulkan.device, m_pipeline_cache, nullptr);
  m_pipeline_cache = VK_NULL_HANDLE;
}

void ObjectCache::SavePipelineCache()
{
  size_t data_size;
  VkResult res = vkGetPipelineCacheData(g_vulkan.device, m_pipeline_cache, &data_size, nullptr);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData failed: ");
    return;
  }

  // A single key of 1 with the whole pipeline cache, which the driver writes where the store
  // keeps it: written only when it changed.
  const u32 key = 1;
  u8* const store = static_cast<u8*>(
      std::malloc(disk_cache_single_size(sizeof(key), static_cast<u32>(data_size))));
  if (!store)
    return;
  res = vkGetPipelineCacheData(g_vulkan.device, m_pipeline_cache, &data_size,
                               disk_cache_single_value(store, sizeof(key)));
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData failed: ");
    std::free(store);
    return;
  }
  disk_cache_write_single(m_pipeline_cache_filename.c_str(), &key, sizeof(key), store,
                          static_cast<u32>(data_size));
  std::free(store);
}

void ObjectCache::ReloadPipelineCache()
{
  SavePipelineCache();

  if (g_ActiveConfig.bShaderCache)
    LoadPipelineCache();
  else
    CreatePipelineCache();
}
}  // namespace Vulkan

uint32_t vulkan_most_descriptors_per_set(VkDescriptorType type)
{
  u32 i;
  for (i = 0; i < Vulkan::s_num_set_descriptor_types; i++)
  {
    if (Vulkan::s_set_descriptor_types[i] == type)
      return Vulkan::s_most_set_descriptors[i];
  }
  return 0;
}
