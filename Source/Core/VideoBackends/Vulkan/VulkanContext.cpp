// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Vulkan/VulkanContext.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/VideoCommon.h"

namespace Vulkan
{
static constexpr const char* VALIDATION_LAYER_NAME = "VK_LAYER_KHRONOS_validation";

static bool HasExtension(const VkExtensionProperties* list, u32 count, const char* name)
{
  u32 i;
  for (i = 0; i < count; i++)
  {
    if (!std::strcmp(list[i].extensionName, name))
      return true;
  }
  return false;
}

VulkanContext* g_vulkan_context = nullptr;

template <typename Chain, typename Element>
static void InsertIntoChain(Chain* chain, Element* element)
{
  element->pNext = chain->pNext;
  chain->pNext = element;
}

VulkanContext::PhysicalDeviceInfo::PhysicalDeviceInfo(VkPhysicalDevice device)
{
  VkPhysicalDeviceFeatures features;
  VkPhysicalDeviceProperties2 properties2;
  VkPhysicalDeviceProperties& properties = properties2.properties;

  vkGetPhysicalDeviceProperties(device, &properties);
  vkGetPhysicalDeviceFeatures(device, &features);
  apiVersion = vkGetPhysicalDeviceProperties2 ? properties.apiVersion : VK_API_VERSION_1_0;

  if (apiVersion >= VK_API_VERSION_1_1)
  {
    VkPhysicalDeviceSubgroupProperties properties_subgroup = {};
    VkPhysicalDeviceVulkan12Properties properties_vk12 = {};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = nullptr;
    properties_subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    InsertIntoChain(&properties2, &properties_subgroup);

    if (apiVersion >= VK_API_VERSION_1_2)
    {
      properties_vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
      InsertIntoChain(&properties2, &properties_vk12);
    }

    vkGetPhysicalDeviceProperties2(device, &properties2);

    if (apiVersion >= VK_API_VERSION_1_2)
    {
      driverID = properties_vk12.driverID;
    }

    subgroupSize = properties_subgroup.subgroupSize;

    // We require basic ops (for gl_SubgroupInvocationID), ballot (for subgroupBallot,
    // subgroupBallotFindLSB), and arithmetic (for subgroupMin/subgroupMax).
    // Shuffle is enabled as a workaround until SPIR-V >= 1.5 is enabled with broadcast(uniform)
    // support.
    constexpr VkSubgroupFeatureFlags required_operations =
        VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
        VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    shaderSubgroupOperations =
        (properties_subgroup.supportedOperations & required_operations) == required_operations &&
        properties_subgroup.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT;
  }

  memcpy(deviceName, properties.deviceName, sizeof(deviceName));
  memcpy(pipelineCacheUUID, properties.pipelineCacheUUID, sizeof(pipelineCacheUUID));
  vendorID = properties.vendorID;
  deviceID = properties.deviceID;
  minUniformBufferOffsetAlignment =
      std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 1);
  bufferImageGranularity = std::max<VkDeviceSize>(properties.limits.bufferImageGranularity, 1);
  maxTexelBufferElements = properties.limits.maxTexelBufferElements;
  maxImageDimension2D = properties.limits.maxImageDimension2D;
  framebufferColorSampleCounts = properties.limits.framebufferColorSampleCounts;
  framebufferDepthSampleCounts = properties.limits.framebufferDepthSampleCounts;
  memcpy(pointSizeRange, properties.limits.pointSizeRange, sizeof(pointSizeRange));
  maxSamplerAnisotropy = properties.limits.maxSamplerAnisotropy;

  dualSrcBlend = features.dualSrcBlend != VK_FALSE;
  independentBlend = features.independentBlend != VK_FALSE;
  geometryShader = features.geometryShader != VK_FALSE;
  samplerAnisotropy = features.samplerAnisotropy != VK_FALSE;
  logicOp = features.logicOp != VK_FALSE;
  fragmentStoresAndAtomics = features.fragmentStoresAndAtomics != VK_FALSE;
  sampleRateShading = features.sampleRateShading != VK_FALSE;
  largePoints = features.largePoints != VK_FALSE;
  shaderStorageImageMultisample = features.shaderStorageImageMultisample != VK_FALSE;
  shaderTessellationAndGeometryPointSize =
      features.shaderTessellationAndGeometryPointSize != VK_FALSE;
  occlusionQueryPrecise = features.occlusionQueryPrecise != VK_FALSE;
  shaderClipDistance = features.shaderClipDistance != VK_FALSE;
  depthClamp = features.depthClamp != VK_FALSE;
  textureCompressionBC = features.textureCompressionBC != VK_FALSE;
}

VkPhysicalDeviceFeatures VulkanContext::PhysicalDeviceInfo::features() const
{
  VkPhysicalDeviceFeatures features;
  memset(&features, 0, sizeof(features));
  features.dualSrcBlend = dualSrcBlend ? VK_TRUE : VK_FALSE;
  features.independentBlend = independentBlend ? VK_TRUE : VK_FALSE;
  features.geometryShader = geometryShader ? VK_TRUE : VK_FALSE;
  features.samplerAnisotropy = samplerAnisotropy ? VK_TRUE : VK_FALSE;
  features.logicOp = logicOp ? VK_TRUE : VK_FALSE;
  features.fragmentStoresAndAtomics = fragmentStoresAndAtomics ? VK_TRUE : VK_FALSE;
  features.sampleRateShading = sampleRateShading ? VK_TRUE : VK_FALSE;
  features.largePoints = largePoints ? VK_TRUE : VK_FALSE;
  features.shaderStorageImageMultisample = shaderStorageImageMultisample ? VK_TRUE : VK_FALSE;
  features.shaderTessellationAndGeometryPointSize =
      shaderTessellationAndGeometryPointSize ? VK_TRUE : VK_FALSE;
  features.occlusionQueryPrecise = occlusionQueryPrecise ? VK_TRUE : VK_FALSE;
  features.shaderClipDistance = shaderClipDistance ? VK_TRUE : VK_FALSE;
  features.depthClamp = depthClamp ? VK_TRUE : VK_FALSE;
  features.textureCompressionBC = textureCompressionBC ? VK_TRUE : VK_FALSE;
  return features;
}

VulkanContext::VulkanContext(VkInstance instance, VkPhysicalDevice physical_device)
    : m_instance(instance), m_physical_device(physical_device), m_device_info(physical_device)
{
}

VulkanContext::~VulkanContext()
{
  if (m_heap_ready)
    vk_heap_shutdown(&m_heap);
  if (m_device != VK_NULL_HANDLE)
    vkDestroyDevice(m_device, nullptr);

  if (m_debug_utils_messenger != VK_NULL_HANDLE)
    DisableDebugUtils();

  vkDestroyInstance(m_instance, nullptr);
}

static u32 getAPIVersion()
{
  u32 supported_version;
  u32 used_version = VK_API_VERSION_1_0;
  if (vkEnumerateInstanceVersion && vkEnumerateInstanceVersion(&supported_version) == VK_SUCCESS)
  {
    // The device itself may not support 1.1, so we check that before using any 1.1 functionality.
    if (supported_version >= VK_API_VERSION_1_2)
      used_version = VK_API_VERSION_1_2;
    else if (supported_version >= VK_API_VERSION_1_1)
      used_version = VK_API_VERSION_1_1;
    WARN_LOG(HOST_GPU, "Using Vulkan 1.%u, supported: %u.%u", VK_VERSION_MINOR(used_version),
             VK_VERSION_MAJOR(supported_version), VK_VERSION_MINOR(supported_version));
  }
  else
  {
    WARN_LOG(HOST_GPU, "Using Vulkan 1.0");
  }
  return used_version;
}

u32 VulkanContext::GetInstanceAPIVersion()
{
  return getAPIVersion();
}

VkInstance VulkanContext::CreateVulkanInstance(bool enable_debug_utils,
                                               bool enable_validation_layer,
                                               u32* out_vk_api_version)
{
  const char* enabled_extensions[MAX_EXTENSIONS];
  u32 enabled_extension_count = 0;
  if (!SelectInstanceExtensions(enabled_extensions, &enabled_extension_count, enable_debug_utils,
                                enable_validation_layer))
    return VK_NULL_HANDLE;

  VkApplicationInfo app_info = {};
  app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app_info.pNext = nullptr;
  app_info.pApplicationName = "Dolphin Emulator";
  app_info.applicationVersion = VK_MAKE_VERSION(5, 0, 0);
  app_info.pEngineName = "Dolphin Emulator";
  app_info.engineVersion = VK_MAKE_VERSION(5, 0, 0);
  app_info.apiVersion = getAPIVersion();

  *out_vk_api_version = app_info.apiVersion;

  VkInstanceCreateInfo instance_create_info = {};
  instance_create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_create_info.pNext = nullptr;
  instance_create_info.flags = 0;
  instance_create_info.pApplicationInfo = &app_info;
  instance_create_info.enabledExtensionCount = enabled_extension_count;
  instance_create_info.ppEnabledExtensionNames = enabled_extensions;
  instance_create_info.enabledLayerCount = 0;
  instance_create_info.ppEnabledLayerNames = nullptr;

  // Enable validation layer if the user enabled them in the settings
  if (enable_validation_layer)
  {
    instance_create_info.enabledLayerCount = 1;
    instance_create_info.ppEnabledLayerNames = &VALIDATION_LAYER_NAME;
  }

  VkInstance instance;
  VkResult res = vkCreateInstance(&instance_create_info, nullptr, &instance);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateInstance failed: ");
    return nullptr;
  }

  return instance;
}

bool VulkanContext::SelectInstanceExtensions(const char** extension_list, u32* extension_count_out,
                                             bool enable_debug_utils, bool validation_layer_enabled)
{
  *extension_count_out = 0;
  u32 extension_count = 0;
  VkResult res = vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, nullptr);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkEnumerateInstanceExtensionProperties failed: ");
    return false;
  }

  if (extension_count == 0)
  {
    ERROR_LOG(VIDEO, "Vulkan: No extensions supported by instance.");
    return false;
  }

  VkExtensionProperties* const available_extension_list = static_cast<VkExtensionProperties*>(
      std::calloc(extension_count, sizeof(VkExtensionProperties)));
  if (!available_extension_list)
    return false;
  res = vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, available_extension_list);
  ASSERT(res == VK_SUCCESS);

  u32 validation_layer_extension_count = 0;
  VkExtensionProperties* validation_layer_extension_list = nullptr;
  if (validation_layer_enabled)
  {
    res = vkEnumerateInstanceExtensionProperties(VALIDATION_LAYER_NAME,
                                                 &validation_layer_extension_count, nullptr);
    if (res != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR(res,
                       "vkEnumerateInstanceExtensionProperties failed for validation layers: ");
    }
    else
    {
      validation_layer_extension_list = static_cast<VkExtensionProperties*>(
          std::calloc(validation_layer_extension_count ? validation_layer_extension_count : 1,
                      sizeof(VkExtensionProperties)));
      if (!validation_layer_extension_list)
        validation_layer_extension_count = 0;
      res = vkEnumerateInstanceExtensionProperties(VALIDATION_LAYER_NAME,
                                                   &validation_layer_extension_count,
                                                   validation_layer_extension_list);
      ASSERT(res == VK_SUCCESS);
    }
  }

  for (u32 i = 0; i < extension_count; i++)
    INFO_LOG(VIDEO, "Available extension: %s", available_extension_list[i].extensionName);

  for (u32 i = 0; i < validation_layer_extension_count; i++)
  {
    INFO_LOG(VIDEO, "Available extension in validation layer: %s",
             validation_layer_extension_list[i].extensionName);
  }

  auto AddExtension = [&](const char* name, bool required) {
    bool extension_supported =
        HasExtension(available_extension_list, extension_count, name) ||
        HasExtension(validation_layer_extension_list, validation_layer_extension_count, name);

    if (extension_supported && *extension_count_out < MAX_EXTENSIONS)
    {
      INFO_LOG(VIDEO, "Enabling extension: %s", name);
      extension_list[(*extension_count_out)++] = name;
      return true;
    }

    if (required)
      ERROR_LOG(VIDEO, "Vulkan: Missing required extension %s.", name);

    return false;
  };

  /* no surface: the frontend presents */
  AddExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, false);

  // VK_EXT_debug_utils
  if (AddExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME, false))
  {
    g_backend_info.bSupportsSettingObjectNames = true;
  }
  else if (enable_debug_utils)
  {
    WARN_LOG(VIDEO, "Vulkan: Debug utils requested, but extension is not available.");
  }

  std::free(validation_layer_extension_list);
  std::free(available_extension_list);
  return true;
}

VulkanContext::GPUList VulkanContext::EnumerateGPUs(VkInstance instance)
{
  GPUList gpus = {};
  u32 gpu_count = MAX_GPUS;
  // VK_INCOMPLETE: more than MAX_GPUS, the first of which are listed
  VkResult res = vkEnumeratePhysicalDevices(instance, &gpu_count, gpus.devices);
  if (res != VK_SUCCESS && res != VK_INCOMPLETE)
  {
    LOG_VULKAN_ERROR(res, "vkEnumeratePhysicalDevices failed: ");
    return {};
  }

  gpus.count = gpu_count;
  return gpus;
}

void VulkanContext::PopulateBackendInfo(BackendInfo* backend_info)
{
  backend_info->api_type = APIType::Vulkan;
  backend_info->bSupports3DVision = false;                  // D3D-exclusive.
  backend_info->bSupportsEarlyZ = true;                     // Assumed support.
  backend_info->bSupportsPrimitiveRestart = true;           // Assumed support.
  backend_info->bSupportsBindingLayout = false;             // Assumed support.
  backend_info->bSupportsPaletteConversion = true;          // Assumed support.
  backend_info->bSupportsClipControl = true;                // Assumed support.
  backend_info->bSupportsMultithreading = true;             // Assumed support.
  backend_info->bSupportsComputeShaders = true;             // Assumed support.
  backend_info->bSupportsGPUTextureDecoding = true;         // Assumed support.
  backend_info->bSupportsBitfield = true;                   // Assumed support.
  backend_info->bSupportsPartialDepthCopies = true;         // Assumed support.
  backend_info->bSupportsShaderBinaries = true;             // Assumed support.
  backend_info->bSupportsPipelineCacheData = false;         // Handled via pipeline caches.
  backend_info->bSupportsDynamicSamplerIndexing = true;     // Assumed support.
  backend_info->bSupportsBackgroundCompiling = true;        // Assumed support.
  backend_info->bSupportsCopyToVram = true;                 // Assumed support.
  backend_info->bSupportsReversedDepthRange = true;         // Assumed support.
  backend_info->bSupportsExclusiveFullscreen = false;       // Dependent on OS and features.
  backend_info->bSupportsDualSourceBlend = false;           // Dependent on features.
  backend_info->bSupportsGeometryShaders = false;           // Dependent on features.
  backend_info->bSupportsGSInstancing = false;              // Dependent on features.
  backend_info->bSupportsBBox = false;                      // Dependent on features.
  backend_info->bSupportsFragmentStoresAndAtomics = false;  // Dependent on features.
  backend_info->bSupportsSSAA = false;                      // Dependent on features.
  backend_info->bSupportsDepthClamp = false;                // Dependent on features.
  backend_info->bSupportsST3CTextures = false;              // Dependent on features.
  backend_info->bSupportsBPTCTextures = false;              // Dependent on features.
  backend_info->bSupportsLogicOp = false;                   // Dependent on features.
  backend_info->bSupportsLargePoints = false;               // Dependent on features.
  backend_info->bSupportsCoarseDerivatives = true;          // Assumed support.
  backend_info->bSupportsTextureQueryLevels = true;         // Assumed support.
  backend_info->bSupportsLodBiasInSampler = false;          // Dependent on OS.
  backend_info->bSupportsSettingObjectNames = false;        // Dependent on features.
  backend_info->bSupportsPartialMultisampleResolve = true;  // Assumed support.
  backend_info->bSupportsDynamicVertexLoader = true;        // Assumed support.
  backend_info->bSupportsVSLinePointExpand = true;          // Assumed support.
  backend_info->bSupportsHDROutput = true;                  // Assumed support.
  backend_info->bSupportsUnrestrictedDepthRange = false;    // Dependent on features.
}

void VulkanContext::PopulateBackendInfoAdapters(BackendInfo* backend_info, const GPUList& gpu_list)
{
  backend_info->Adapters.clear();
  for (u32 i = 0; i < gpu_list.count; i++)
  {
    VkPhysicalDevice physical_device = gpu_list.devices[i];
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical_device, &properties);
    backend_info->Adapters.push_back(properties.deviceName);
  }
}

void VulkanContext::PopulateBackendInfoFeatures(BackendInfo* backend_info, VkPhysicalDevice gpu,
                                                const PhysicalDeviceInfo& info)
{
  backend_info->MaxTextureSize = info.maxImageDimension2D;
  backend_info->bUsesLowerLeftOrigin = false;
  backend_info->bSupportsDualSourceBlend = info.dualSrcBlend;
  backend_info->bSupportsGeometryShaders = info.geometryShader;
  backend_info->bSupportsGSInstancing = info.geometryShader;
  backend_info->bSupportsBBox = backend_info->bSupportsFragmentStoresAndAtomics =
      info.fragmentStoresAndAtomics;
  backend_info->bSupportsSSAA = info.sampleRateShading;
  backend_info->bSupportsLogicOp = info.logicOp;

  // Metal doesn't support this.
  backend_info->bSupportsLodBiasInSampler = info.driverID != VK_DRIVER_ID_MOLTENVK;

  // Disable geometry shader when shaderTessellationAndGeometryPointSize is not supported.
  // Seems this is needed for gl_Layer.
  if (!info.shaderTessellationAndGeometryPointSize)
  {
    backend_info->bSupportsGeometryShaders = VK_FALSE;
    backend_info->bSupportsGSInstancing = VK_FALSE;
  }

  // The temporal upscaler's motion vectors: a second target, written apart from the colour's
  // blending, the varyings through the geometry shaders' block
  backend_info->bSupportsMotionVectors =
      info.independentBlend && backend_info->bSupportsGeometryShaders;

  // Depth clamping implies shaderClipDistance and depthClamp
  backend_info->bSupportsDepthClamp = info.depthClamp && info.shaderClipDistance;

  // textureCompressionBC implies BC1 through BC7, which is a superset of DXT1/3/5, which we need.
  backend_info->bSupportsST3CTextures = info.textureCompressionBC;
  backend_info->bSupportsBPTCTextures = info.textureCompressionBC;

  // Some devices don't support point sizes >1 (e.g. Adreno).
  // If we can't use a point size above our maximum IR, use triangles instead for EFB pokes.
  // This means a 6x increase in the size of the vertices, though.
  backend_info->bSupportsLargePoints =
      info.largePoints && info.pointSizeRange[0] <= 1.0f && info.pointSizeRange[1] >= 16;

  // Our usage of primitive restart appears to be broken on AMD's binary drivers.
  // Seems to be fine on GCN Gen 1-2, unconfirmed on GCN Gen 3, causes driver resets on GCN Gen 4.
  if (DriverDetails::HasBug(DriverDetails::BUG_PRIMITIVE_RESTART))
    backend_info->bSupportsPrimitiveRestart = false;

  // Reversed depth range is broken on some drivers, or is broken when used in combination
  // with depth clamping. Fall back to inverted depth range for these.
  if (DriverDetails::HasBug(DriverDetails::BUG_BROKEN_REVERSED_DEPTH_RANGE))
    backend_info->bSupportsReversedDepthRange = false;

  // Dynamic sampler indexing locks up Intel GPUs on MoltenVK/Metal
  if (DriverDetails::HasBug(DriverDetails::BUG_BROKEN_DYNAMIC_SAMPLER_INDEXING))
    backend_info->bSupportsDynamicSamplerIndexing = false;

  if (DriverDetails::HasBug(DriverDetails::BUG_BROKEN_DISCARD_WITH_EARLY_Z))
  {
    PanicAlert("You are attempting to use the Vulkan backend on an unsupported operating system. "
               "To prevent visual glitches and artifacts, please use the Metal backend or update "
               "to macOS Sonoma 14 or newer.");
  }
}

void VulkanContext::PopulateBackendInfoMultisampleModes(BackendInfo* backend_info,
                                                        VkPhysicalDevice gpu,
                                                        const PhysicalDeviceInfo& info)
{
  // Query image support for the EFB texture formats.
  VkImageFormatProperties efb_color_properties = {};
  vkGetPhysicalDeviceImageFormatProperties(
      gpu, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, &efb_color_properties);
  VkImageFormatProperties efb_depth_properties = {};
  vkGetPhysicalDeviceImageFormatProperties(
      gpu, VK_FORMAT_D32_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, &efb_depth_properties);

  // We can only support MSAA if it's supported on our render target formats.
  VkSampleCountFlags supported_sample_counts =
      info.framebufferColorSampleCounts & info.framebufferDepthSampleCounts &
      efb_color_properties.sampleCounts & efb_depth_properties.sampleCounts;

  // No AA
  backend_info->AAModes = AAModeBit(1);

  // 2xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_2_BIT)
    backend_info->AAModes |= AAModeBit(2);

  // 4xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_4_BIT)
    backend_info->AAModes |= AAModeBit(4);

  // 8xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_8_BIT)
    backend_info->AAModes |= AAModeBit(8);

  // 16xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_16_BIT)
    backend_info->AAModes |= AAModeBit(16);

  // 32xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_32_BIT)
    backend_info->AAModes |= AAModeBit(32);

  // 64xMSAA/SSAA
  if (supported_sample_counts & VK_SAMPLE_COUNT_64_BIT)
    backend_info->AAModes |= AAModeBit(64);
}

VulkanContext* VulkanContext::Create(VkInstance instance, VkPhysicalDevice gpu,
                                     VkSurfaceKHR surface, bool enable_debug_utils,
                                     bool enable_validation_layer, u32 vk_api_version)
{
  VulkanContext* const context = new VulkanContext(instance, gpu);

  // Initialize DriverDetails so that we can check for bugs to disable features if needed.
  context->InitDriverDetails();

  // Enable debug messages if the "Host GPU" log category is enabled.
  if (enable_debug_utils)
    context->EnableDebugUtils();

  // Attempt to create the device.
  if (!context->CreateDevice(surface, enable_validation_layer) ||
      !context->CreateAllocator(std::min(
          vk_api_version, VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(context->m_device_info.apiVersion),
                                              VK_API_VERSION_MINOR(context->m_device_info.apiVersion), 0))))
  {
    // Since we are destroying the instance, we're also responsible for destroying the surface.
    if (surface != VK_NULL_HANDLE)
      vkDestroySurfaceKHR(instance, surface, nullptr);

    delete context;
    return nullptr;
  }

  return context;
}

bool VulkanContext::SelectDeviceExtensions(bool enable_surface)
{
  u32 extension_count = 0;
  VkResult res =
      vkEnumerateDeviceExtensionProperties(m_physical_device, nullptr, &extension_count, nullptr);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkEnumerateDeviceExtensionProperties failed: ");
    return false;
  }

  if (extension_count == 0)
  {
    ERROR_LOG(VIDEO, "Vulkan: No extensions supported by device.");
    return false;
  }

  VkExtensionProperties* const available_extension_list = static_cast<VkExtensionProperties*>(
      std::calloc(extension_count, sizeof(VkExtensionProperties)));
  if (!available_extension_list)
    return false;
  res = vkEnumerateDeviceExtensionProperties(m_physical_device, nullptr, &extension_count,
                                             available_extension_list);
  ASSERT(res == VK_SUCCESS);

  for (u32 i = 0; i < extension_count; i++)
    INFO_LOG(VIDEO, "Available extension: %s", available_extension_list[i].extensionName);

  m_device_extension_count = 0;
  auto AddExtension = [&](const char* name, bool required) {
    if (HasExtension(available_extension_list, extension_count, name) &&
        m_device_extension_count < MAX_EXTENSIONS)
    {
      INFO_LOG(VIDEO, "Enabling extension: %s", name);
      m_device_extensions[m_device_extension_count++] = name;
      return true;
    }

    if (required)
      ERROR_LOG(VIDEO, "Vulkan: Missing required extension %s.", name);

    return false;
  };

  if (enable_surface && !AddExtension(VK_KHR_SWAPCHAIN_EXTENSION_NAME, true))
  {
    std::free(available_extension_list);
    return false;
  }

  AddExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, false);
  AddExtension("VK_KHR_portability_subset", false);

  /* the extension is enabled only with its feature there to enable */
  m_extended_dynamic_state = false;
  if (m_device_info.apiVersion >= VK_API_VERSION_1_1 && vkGetPhysicalDeviceFeatures2 &&
      HasExtension(available_extension_list, extension_count,
                   VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME))
  {
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds = {};
    VkPhysicalDeviceFeatures2 features2 = {};
    eds.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &eds;
    vkGetPhysicalDeviceFeatures2(m_physical_device, &features2);
    if (eds.extendedDynamicState)
      m_extended_dynamic_state = AddExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME, false);
  }
  m_dynamic_blending = false;
  m_dynamic_logic_op = false;
  if (m_extended_dynamic_state && HasExtension(available_extension_list, extension_count,
                                               VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME))
  {
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3 = {};
    VkPhysicalDeviceFeatures2 features2 = {};
    eds3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &eds3;
    vkGetPhysicalDeviceFeatures2(m_physical_device, &features2);
    if (eds3.extendedDynamicState3ColorBlendEnable && eds3.extendedDynamicState3ColorBlendEquation &&
        eds3.extendedDynamicState3ColorWriteMask)
    {
      m_dynamic_blending = AddExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, false);
    }
    m_dynamic_logic_op = m_dynamic_blending && m_device_info.logicOp &&
                         eds3.extendedDynamicState3LogicOpEnable;
  }
  if (m_dynamic_logic_op)
  {
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2 = {};
    VkPhysicalDeviceFeatures2 features2 = {};
    m_dynamic_logic_op = false;
    if (HasExtension(available_extension_list, extension_count,
                     VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME))
    {
      eds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
      features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
      features2.pNext = &eds2;
      vkGetPhysicalDeviceFeatures2(m_physical_device, &features2);
      if (eds2.extendedDynamicState2LogicOp)
        m_dynamic_logic_op = AddExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME, false);
    }
  }

  m_fast_linking = false;
  if (m_extended_dynamic_state && vkGetPhysicalDeviceProperties2 &&
      HasExtension(available_extension_list, extension_count,
                   VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) &&
      HasExtension(available_extension_list, extension_count,
                   VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME))
  {
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl = {};
    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gpl_props = {};
    VkPhysicalDeviceFeatures2 features2 = {};
    VkPhysicalDeviceProperties2 properties2 = {};
    gpl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &gpl;
    vkGetPhysicalDeviceFeatures2(m_physical_device, &features2);
    gpl_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &gpl_props;
    vkGetPhysicalDeviceProperties2(m_physical_device, &properties2);
    /* without fast linking, a link may cost what a whole pipeline does */
    if (gpl.graphicsPipelineLibrary && gpl_props.graphicsPipelineLibraryFastLinking)
    {
      m_fast_linking = AddExtension(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME, false) &&
                       AddExtension(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME, false);
    }
  }

  if (!DriverDetails::HasBug(DriverDetails::BUG_BROKEN_DEPTH_CLAMP_CONTROL))
  {
    // Unrestricted depth range is one of the few extensions that changes the behavior
    // of Vulkan just by being enabled, so we rely on lazy evaluation to ensure it is
    // not enabled unless depth clamp control is supported.
    g_backend_info.bSupportsUnrestrictedDepthRange =
        AddExtension(VK_EXT_DEPTH_CLAMP_CONTROL_EXTENSION_NAME, false) &&
        AddExtension(VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME, false);
  }

  std::free(available_extension_list);
  return true;
}

void VulkanContext::WarnMissingDeviceFeatures()
{
  if (!m_device_info.largePoints)
    WARN_LOG(VIDEO, "Vulkan: Missing large points feature. CPU EFB writes will be slower.");
  if (!m_device_info.occlusionQueryPrecise)
  {
    WARN_LOG(VIDEO, "Vulkan: Missing precise occlusion queries. Perf queries will be inaccurate.");
  }
}

bool VulkanContext::CreateDevice(VkSurfaceKHR surface, bool enable_validation_layer)
{
  u32 queue_family_count;
  vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &queue_family_count, nullptr);
  if (queue_family_count == 0)
  {
    ERROR_LOG(VIDEO, "No queue families found on specified vulkan physical device.");
    return false;
  }

  // Only the first MAX_QUEUE_FAMILIES are looked at
  constexpr u32 MAX_QUEUE_FAMILIES = 32;
  VkQueueFamilyProperties queue_family_properties[MAX_QUEUE_FAMILIES];
  if (queue_family_count > MAX_QUEUE_FAMILIES)
    queue_family_count = MAX_QUEUE_FAMILIES;
  vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &queue_family_count,
                                           queue_family_properties);
  INFO_LOG(VIDEO, "%u vulkan queue families", queue_family_count);

  // Find graphics and present queues.
  m_graphics_queue_family_index = queue_family_count;
  m_present_queue_family_index = queue_family_count;
  for (uint32_t i = 0; i < queue_family_count; i++)
  {
    VkBool32 graphics_supported = queue_family_properties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT;
    if (graphics_supported)
    {
      m_graphics_queue_family_index = i;
      // Quit now, no need for a present queue.
      if (!surface)
      {
        break;
      }
    }

    if (surface)
    {
      VkBool32 present_supported;
      VkResult res =
          vkGetPhysicalDeviceSurfaceSupportKHR(m_physical_device, i, surface, &present_supported);
      if (res != VK_SUCCESS)
      {
        LOG_VULKAN_ERROR(res, "vkGetPhysicalDeviceSurfaceSupportKHR failed: ");
        return false;
      }

      if (present_supported)
      {
        m_present_queue_family_index = i;
      }

      // Prefer one queue family index that does both graphics and present.
      if (graphics_supported && present_supported)
      {
        break;
      }
    }
  }
  if (m_graphics_queue_family_index == queue_family_count)
  {
    ERROR_LOG(VIDEO, "Vulkan: Failed to find an acceptable graphics queue.");
    return false;
  }
  if (surface && m_present_queue_family_index == queue_family_count)
  {
    ERROR_LOG(VIDEO, "Vulkan: Failed to find an acceptable present queue.");
    return false;
  }

  VkDeviceCreateInfo device_info = {};
  device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  device_info.pNext = nullptr;
  device_info.flags = 0;

  static constexpr float queue_priorities[] = {1.0f};
  VkDeviceQueueCreateInfo graphics_queue_info = {};
  graphics_queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  graphics_queue_info.pNext = nullptr;
  graphics_queue_info.flags = 0;
  graphics_queue_info.queueFamilyIndex = m_graphics_queue_family_index;
  graphics_queue_info.queueCount = 1;
  graphics_queue_info.pQueuePriorities = queue_priorities;

  VkDeviceQueueCreateInfo present_queue_info = {};
  present_queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  present_queue_info.pNext = nullptr;
  present_queue_info.flags = 0;
  present_queue_info.queueFamilyIndex = m_present_queue_family_index;
  present_queue_info.queueCount = 1;
  present_queue_info.pQueuePriorities = queue_priorities;

  VkDeviceQueueCreateInfo queue_infos[2] = {
      graphics_queue_info,
      present_queue_info,
  };

  device_info.queueCreateInfoCount = 1;
  if (m_graphics_queue_family_index != m_present_queue_family_index &&
      m_present_queue_family_index != queue_family_count)
  {
    device_info.queueCreateInfoCount = 2;
  }
  device_info.pQueueCreateInfos = queue_infos;

  if (!SelectDeviceExtensions(surface != VK_NULL_HANDLE))
    return false;

  device_info.enabledLayerCount = 0;
  device_info.ppEnabledLayerNames = nullptr;
  device_info.enabledExtensionCount = m_device_extension_count;
  device_info.ppEnabledExtensionNames = m_device_extensions;

  WarnMissingDeviceFeatures();

  VkPhysicalDeviceFeatures device_features = m_device_info.features();
  device_info.pEnabledFeatures = &device_features;

  VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds_features = {};
  if (m_extended_dynamic_state)
  {
    eds_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
    eds_features.extendedDynamicState = VK_TRUE;
    eds_features.pNext = const_cast<void*>(device_info.pNext);
    device_info.pNext = &eds_features;
  }
  VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl_features = {};
  if (m_fast_linking)
  {
    gpl_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
    gpl_features.graphicsPipelineLibrary = VK_TRUE;
    gpl_features.pNext = const_cast<void*>(device_info.pNext);
    device_info.pNext = &gpl_features;
  }
  VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3_features = {};
  if (m_dynamic_blending)
  {
    eds3_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
    eds3_features.extendedDynamicState3ColorBlendEnable = VK_TRUE;
    eds3_features.extendedDynamicState3ColorBlendEquation = VK_TRUE;
    eds3_features.extendedDynamicState3ColorWriteMask = VK_TRUE;
    eds3_features.extendedDynamicState3LogicOpEnable = m_dynamic_logic_op ? VK_TRUE : VK_FALSE;
    eds3_features.pNext = const_cast<void*>(device_info.pNext);
    device_info.pNext = &eds3_features;
  }
  VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2_features = {};
  if (m_dynamic_logic_op)
  {
    eds2_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
    eds2_features.extendedDynamicState2LogicOp = VK_TRUE;
    eds2_features.pNext = const_cast<void*>(device_info.pNext);
    device_info.pNext = &eds2_features;
  }

  // Enable debug layer on debug builds
  if (enable_validation_layer)
  {
    device_info.enabledLayerCount = 1;
    device_info.ppEnabledLayerNames = &VALIDATION_LAYER_NAME;
  }

  VkResult res = vkCreateDevice(m_physical_device, &device_info, nullptr, &m_device);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateDevice failed: ");
    return false;
  }

  // With the device created, we can fill the remaining entry points.
  if (!LoadVulkanDeviceFunctions(m_device))
    return false;
  m_extended_dynamic_state = m_extended_dynamic_state && vkCmdSetCullModeEXT &&
                             vkCmdSetDepthTestEnableEXT && vkCmdSetDepthWriteEnableEXT &&
                             vkCmdSetDepthCompareOpEXT;
  m_dynamic_blending = m_extended_dynamic_state && m_dynamic_blending &&
                       vkCmdSetColorBlendEnableEXT && vkCmdSetColorBlendEquationEXT &&
                       vkCmdSetColorWriteMaskEXT;
  m_dynamic_logic_op = m_dynamic_blending && m_dynamic_logic_op && vkCmdSetLogicOpEXT &&
                       vkCmdSetLogicOpEnableEXT;
  m_fast_linking = m_fast_linking && m_extended_dynamic_state;
  INFO_LOG(VIDEO, "Vulkan: cull mode and depth state %s, blending %s, logic op %s, pipelines %s",
           m_extended_dynamic_state ? "set per draw" : "in each pipeline",
           m_dynamic_blending ? "set per draw" : "in each pipeline",
           m_dynamic_logic_op ? "set per draw" : "in each pipeline",
           m_fast_linking ? "linked from libraries" : "built whole");

  // Grab the graphics and present queues.
  vkGetDeviceQueue(m_device, m_graphics_queue_family_index, 0, &m_graphics_queue);
  if (surface)
  {
    vkGetDeviceQueue(m_device, m_present_queue_family_index, 0, &m_present_queue);
  }
  return true;
}

bool VulkanContext::CreateAllocator(u32 vk_api_version)
{
  VkPhysicalDeviceMemoryProperties props;
  VkPhysicalDeviceProperties device_props;
  vk_heap_fns_t fns;

  vkGetPhysicalDeviceMemoryProperties(m_physical_device, &props);
  vkGetPhysicalDeviceProperties(m_physical_device, &device_props);

  fns.allocate_memory = vkAllocateMemory;
  fns.free_memory = vkFreeMemory;
  fns.map_memory = vkMapMemory;
  fns.unmap_memory = vkUnmapMemory;
  fns.flush_ranges = vkFlushMappedMemoryRanges;
  fns.invalidate_ranges = vkInvalidateMappedMemoryRanges;
  fns.create_buffer = vkCreateBuffer;
  fns.destroy_buffer = vkDestroyBuffer;
  fns.create_image = vkCreateImage;
  fns.destroy_image = vkDestroyImage;
  fns.buffer_requirements = vkGetBufferMemoryRequirements;
  fns.image_requirements = vkGetImageMemoryRequirements;
  fns.buffer_requirements2 = nullptr;
  fns.image_requirements2 = nullptr;
  fns.bind_buffer = vkBindBufferMemory;
  fns.bind_image = vkBindImageMemory;

  // Dedicated allocations: core in 1.1, or the two KHR extensions on 1.0.
  // The frontend may hand over vkGetInstanceProcAddr alone.
  PFN_vkGetDeviceProcAddr gdp = vkGetDeviceProcAddr;
  if (!gdp && vkGetInstanceProcAddr)
  {
    gdp = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        vkGetInstanceProcAddr(m_instance, "vkGetDeviceProcAddr"));
  }
  if (gdp && vk_api_version >= VK_API_VERSION_1_1)
  {
    fns.buffer_requirements2 = reinterpret_cast<PFN_vkGetBufferMemoryRequirements2>(
        gdp(m_device, "vkGetBufferMemoryRequirements2"));
    fns.image_requirements2 = reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(
        gdp(m_device, "vkGetImageMemoryRequirements2"));
  }
  else if (gdp && SupportsDeviceExtension(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME) &&
           SupportsDeviceExtension(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
  {
    fns.buffer_requirements2 = reinterpret_cast<PFN_vkGetBufferMemoryRequirements2>(
        gdp(m_device, "vkGetBufferMemoryRequirements2KHR"));
    fns.image_requirements2 = reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(
        gdp(m_device, "vkGetImageMemoryRequirements2KHR"));
  }
  if (!fns.buffer_requirements2 || !fns.image_requirements2)
  {
    fns.buffer_requirements2 = nullptr;
    fns.image_requirements2 = nullptr;
  }

  if (!vk_heap_init(&m_heap, m_device, &props, device_props.limits.nonCoherentAtomSize, &fns, 0,
                    0))
  {
    ERROR_LOG(VIDEO, "Vulkan: device memory entry points are missing");
    return false;
  }
  m_heap_ready = true;
  return true;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL
DebugUtilsCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                   VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                   const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData, void* pUserData)
{
  const char* const message = pCallbackData->pMessage;
  if (messageSeverity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    ERROR_LOG(HOST_GPU, "Vulkan debug message: %s", message);
  else if (messageSeverity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    WARN_LOG(HOST_GPU, "Vulkan debug message: %s", message);
  else if (messageSeverity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
    INFO_LOG(HOST_GPU, "Vulkan debug message: %s", message);
  else
    DEBUG_LOG(HOST_GPU, "Vulkan debug message: %s", message);

  return VK_FALSE;
}

bool VulkanContext::EnableDebugUtils()
{
  // Already enabled?
  if (m_debug_utils_messenger != VK_NULL_HANDLE)
    return true;

  // Check for presence of the functions before calling
  if (!vkCreateDebugUtilsMessengerEXT || !vkDestroyDebugUtilsMessengerEXT ||
      !vkSubmitDebugUtilsMessageEXT)
  {
    return false;
  }

  VkDebugUtilsMessengerCreateInfoEXT messenger_info = {
      VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      nullptr,
      0,
      VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT,
      VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
      DebugUtilsCallback,
      nullptr};

  VkResult res = vkCreateDebugUtilsMessengerEXT(m_instance, &messenger_info, nullptr,
                                                &m_debug_utils_messenger);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateDebugUtilsMessengerEXT failed: ");
    return false;
  }

  return true;
}

void VulkanContext::DisableDebugUtils()
{
  if (m_debug_utils_messenger != VK_NULL_HANDLE)
  {
    vkDestroyDebugUtilsMessengerEXT(m_instance, m_debug_utils_messenger, nullptr);
    m_debug_utils_messenger = VK_NULL_HANDLE;
  }
}

bool VulkanContext::SupportsDeviceExtension(const char* name) const
{
  for (u32 i = 0; i < m_device_extension_count; i++)
  {
    if (!std::strcmp(m_device_extensions[i], name))
      return true;
  }
  return false;
}

static bool DriverIsMesa(VkDriverId driver_id)
{
  switch (driver_id)
  {
  case VK_DRIVER_ID_MESA_RADV:
  case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA:
  case VK_DRIVER_ID_MESA_LLVMPIPE:
  case VK_DRIVER_ID_MESA_TURNIP:
  case VK_DRIVER_ID_MESA_V3DV:
  case VK_DRIVER_ID_MESA_PANVK:
  case VK_DRIVER_ID_MESA_VENUS:
  case VK_DRIVER_ID_MESA_DOZEN:
  case VK_DRIVER_ID_MESA_NVK:
  case VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA:
  case VK_DRIVER_ID_MESA_HONEYKRISP:
    return true;
  default:
    return false;
  }
}

static DriverDetails::Driver GetMesaDriver(VkDriverId driver_id)
{
  switch (driver_id)
  {
    // clang-format off
  case VK_DRIVER_ID_MESA_RADV:              return DriverDetails::DRIVER_R600;
  case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA: return DriverDetails::DRIVER_I965;
  case VK_DRIVER_ID_MESA_NVK:               return DriverDetails::DRIVER_NOUVEAU;
  case VK_DRIVER_ID_MESA_TURNIP:            return DriverDetails::DRIVER_FREEDRENO;
  default:                                  return DriverDetails::DRIVER_UNKNOWN;
    // clang-format on
  }
}

void VulkanContext::InitDriverDetails()
{
  DriverDetails::Vendor vendor;
  DriverDetails::Driver driver;

  // String comparisons aren't ideal, but there doesn't seem to be any other way to tell
  // which vendor a driver is for. These names are based on the reports submitted to
  // vulkan.gpuinfo.org, as of 19/09/2017.
  std::string device_name = m_device_info.deviceName;
  u32 vendor_id = m_device_info.vendorID;
  // Note: driver_id may be 0 on vulkan < 1.2
  VkDriverId driver_id = m_device_info.driverID;

  if (DriverIsMesa(driver_id))
  {
    vendor = DriverDetails::VENDOR_MESA;
    driver = GetMesaDriver(driver_id);
  }
  else if (vendor_id == 0x10DE)
  {
    // Currently, there is only the official NV binary driver.
    // "NVIDIA" does not appear in the device name.
    vendor = DriverDetails::VENDOR_NVIDIA;
    driver = DriverDetails::DRIVER_NVIDIA;
  }
  else if (vendor_id == 0x1002 || vendor_id == 0x1022 || device_name.contains("AMD"))
  {
    // RADV always advertises its name in the device string.
    // If not RADV, assume the AMD binary driver.
    if (device_name.contains("RADV"))
    {
      vendor = DriverDetails::VENDOR_MESA;
      driver = DriverDetails::DRIVER_R600;
    }
    else
    {
      vendor = DriverDetails::VENDOR_ATI;
      driver = DriverDetails::DRIVER_ATI;
    }
  }
  else if (vendor_id == 0x8086 || vendor_id == 0x8087 || device_name.contains("Intel"))
  {
// Apart from the driver version, Intel does not appear to provide a way to
// differentiate between anv and the binary driver (Skylake+). Assume to be
// using anv if we're not running on Windows or macOS.
#if defined(WIN32) || defined(__APPLE__)
    vendor = DriverDetails::VENDOR_INTEL;
    driver = DriverDetails::DRIVER_INTEL;
#else
    vendor = DriverDetails::VENDOR_MESA;
    driver = DriverDetails::DRIVER_I965;
#endif
  }
  else if (vendor_id == 0x5143 || device_name.contains("Adreno"))
  {
    // Currently only the Qualcomm binary driver exists for Adreno.
    vendor = DriverDetails::VENDOR_QUALCOMM;
    driver = DriverDetails::DRIVER_QUALCOMM;
  }
  else if (vendor_id == 0x13B6 || device_name.contains("Mali"))
  {
    // Currently only the ARM binary driver exists for Mali.
    vendor = DriverDetails::VENDOR_ARM;
    driver = DriverDetails::DRIVER_ARM;
  }
  else if (vendor_id == 0x1010 || device_name.contains("PowerVR"))
  {
    // Currently only the binary driver exists for PowerVR.
    vendor = DriverDetails::VENDOR_IMGTEC;
    driver = DriverDetails::DRIVER_IMGTEC;
  }
  else if (vendor_id == 0x14E4 || device_name.find("V3D 4.2") != std::string::npos)
  {
    // Supported by the videocore IV found in the RPI4 and upwards.
    vendor = DriverDetails::VENDOR_MESA;
    driver = DriverDetails::DRIVER_V3D;
  }
  else if (device_name.contains("Apple"))
  {
    vendor = DriverDetails::VENDOR_APPLE;
    driver = DriverDetails::DRIVER_PORTABILITY;
  }
  else
  {
    WARN_LOG(VIDEO, "Unknown Vulkan driver vendor, please report it to us.");
    WARN_LOG(VIDEO, "Vendor ID: %#X, Device Name: %s", vendor_id, device_name.c_str());
    vendor = DriverDetails::VENDOR_UNKNOWN;
    driver = DriverDetails::DRIVER_UNKNOWN;
  }

  // Vulkan on macOS goes through Metal, and is not susceptible to the same bugs
  // as the vendor's native Vulkan drivers. We use a different driver fields to
  // differentiate MoltenVK.
  if (driver_id == VK_DRIVER_ID_MOLTENVK)
    driver = DriverDetails::DRIVER_PORTABILITY;

  DriverDetails::Init(DriverDetails::API_VULKAN, vendor, driver,
                      static_cast<double>(m_device_info.driverVersion),
                      DriverDetails::Family::UNKNOWN, std::move(device_name));
}

}  // namespace Vulkan
