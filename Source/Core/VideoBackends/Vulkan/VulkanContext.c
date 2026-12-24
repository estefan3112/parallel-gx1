/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Vulkan/VulkanContext.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/VideoConfigC.h"

#define VULKAN_ERROR COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__
#define VULKAN_WARN COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__
#define VULKAN_INFO COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__

#define MAX_QUEUE_FAMILIES 32 /* that are looked at */

static const char *const validation_layer_name = "VK_LAYER_KHRONOS_validation";

vulkan_context_t g_vulkan;

/* The features used where a device has them: their places in VkPhysicalDeviceFeatures */
#define FEATURE(name) offsetof(VkPhysicalDeviceFeatures, name)
static const size_t used_features[] = {
   FEATURE(dualSrcBlend), FEATURE(independentBlend), FEATURE(geometryShader),
   FEATURE(samplerAnisotropy), FEATURE(logicOp), FEATURE(fragmentStoresAndAtomics),
   FEATURE(sampleRateShading), FEATURE(largePoints), FEATURE(shaderStorageImageMultisample),
   FEATURE(shaderTessellationAndGeometryPointSize), FEATURE(occlusionQueryPrecise),
   FEATURE(shaderClipDistance), FEATURE(depthClamp), FEATURE(textureCompressionBC)
};
#undef FEATURE

/* The extensions there are to have, freed by who asks for them */
typedef struct extension_list
{
   VkExtensionProperties *properties;
   uint32_t count;
} extension_list_t;

static bool has_extension(const extension_list_t *list, const char *name)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
   {
      if (!strcmp(list->properties[i].extensionName, name))
         return true;
   }
   return false;
}

static void log_extensions(const extension_list_t *list, const char *where)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
      common_log(VULKAN_INFO, "Available extension%s: %s", where,
            list->properties[i].extensionName);
}

/* Into names, which has room for VULKAN_MAX_EXTENSIONS, where it is there to have */
static bool enable_extension(const extension_list_t *list, const char **names, uint32_t *count,
      const char *name)
{
   if (!has_extension(list, name) || *count >= VULKAN_MAX_EXTENSIONS)
      return false;
   common_log(VULKAN_INFO, "Enabling extension: %s", name);
   names[(*count)++] = name;
   return true;
}

/* Those of an instance, with layer's (NULL for none), or of a GPU */
static VkResult list_extensions(extension_list_t *list, VkPhysicalDevice gpu, const char *layer)
{
   VkResult res;
   list->properties = NULL;
   list->count      = 0;
   res = gpu ? vkEnumerateDeviceExtensionProperties(gpu, NULL, &list->count, NULL)
             : vkEnumerateInstanceExtensionProperties(layer, &list->count, NULL);
   if (res != VK_SUCCESS || !list->count)
   {
      list->count = 0;
      return res;
   }
   list->properties = (VkExtensionProperties*)calloc(list->count, sizeof(*list->properties));
   if (!list->properties)
   {
      list->count = 0;
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   res = gpu ? vkEnumerateDeviceExtensionProperties(gpu, NULL, &list->count, list->properties)
             : vkEnumerateInstanceExtensionProperties(layer, &list->count, list->properties);
   VULKAN_ASSERT(res == VK_SUCCESS);
   return VK_SUCCESS;
}

void vulkan_device_info_init(vulkan_device_info_t *info, VkPhysicalDevice gpu)
{
   VkPhysicalDeviceFeatures features;
   VkPhysicalDeviceProperties2 properties2;
   const VkPhysicalDeviceProperties *const properties = &properties2.properties;
   const VkPhysicalDeviceLimits *const limits         = &properties->limits;
   size_t i;

   memset(info, 0, sizeof(*info));
   info->subgroup_size = 1;

   vkGetPhysicalDeviceProperties(gpu, &properties2.properties);
   vkGetPhysicalDeviceFeatures(gpu, &features);
   info->api_version =
         vkGetPhysicalDeviceProperties2 ? properties->apiVersion : VK_API_VERSION_1_0;

   if (info->api_version >= VK_API_VERSION_1_1)
   {
      /* gl_SubgroupInvocationID, subgroupBallot and subgroupBallotFindLSB, and subgroupMin and
       * subgroupMax. Shuffle is a workaround until SPIR-V >= 1.5 is enabled with
       * broadcast(uniform) support. */
      const VkSubgroupFeatureFlags needed = VK_SUBGROUP_FEATURE_BASIC_BIT
         | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT
         | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
      VkPhysicalDeviceSubgroupProperties subgroup;
      VkPhysicalDeviceVulkan12Properties vk12;

      memset(&subgroup, 0, sizeof(subgroup));
      memset(&vk12, 0, sizeof(vk12));
      subgroup.sType    = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
      vk12.sType        = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
      vk12.pNext        = &subgroup;
      properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
      properties2.pNext = &subgroup;
      if (info->api_version >= VK_API_VERSION_1_2)
         properties2.pNext = &vk12;

      vkGetPhysicalDeviceProperties2(gpu, &properties2);

      info->driver_id               = vk12.driverID;
      info->subgroup_size           = subgroup.subgroupSize;
      info->has_subgroup_operations = (subgroup.supportedOperations & needed) == needed
         && (subgroup.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT);
   }

   memcpy(info->device_name, properties->deviceName, sizeof(info->device_name));
   memcpy(info->pipeline_cache_uuid, properties->pipelineCacheUUID,
         sizeof(info->pipeline_cache_uuid));
   info->driver_version            = properties->driverVersion;
   info->vendor_id                 = properties->vendorID;
   info->device_id                 = properties->deviceID;
   info->uniform_buffer_alignment  = limits->minUniformBufferOffsetAlignment;
   if (info->uniform_buffer_alignment < 1)
      info->uniform_buffer_alignment = 1;
   info->buffer_image_granularity  = limits->bufferImageGranularity;
   if (info->buffer_image_granularity < 1)
      info->buffer_image_granularity = 1;
   info->max_texel_buffer_elements = limits->maxTexelBufferElements;
   info->max_image_dimension_2d    = limits->maxImageDimension2D;
   info->color_sample_counts       = limits->framebufferColorSampleCounts;
   info->depth_sample_counts       = limits->framebufferDepthSampleCounts;
   memcpy(info->point_size_range, limits->pointSizeRange, sizeof(info->point_size_range));
   info->max_sampler_anisotropy    = limits->maxSamplerAnisotropy;

   for (i = 0; i < sizeof(used_features) / sizeof(used_features[0]); i++)
   {
      const VkBool32 *const has = (const VkBool32*)((const uint8_t*)&features + used_features[i]);
      if (*has)
         *(VkBool32*)((uint8_t*)&info->features + used_features[i]) = VK_TRUE;
   }
}

uint32_t vulkan_instance_api_version(void)
{
   uint32_t supported;
   uint32_t used = VK_API_VERSION_1_0;
   if (!vkEnumerateInstanceVersion || vkEnumerateInstanceVersion(&supported) != VK_SUCCESS)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_HOST_GPU, __FILE__, __LINE__, "Using Vulkan 1.0");
      return used;
   }
   /* The GPU itself may not have 1.1, which is checked before anything of 1.1 is used. */
   if (supported >= VK_API_VERSION_1_2)
      used = VK_API_VERSION_1_2;
   else if (supported >= VK_API_VERSION_1_1)
      used = VK_API_VERSION_1_1;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_HOST_GPU, __FILE__, __LINE__,
         "Using Vulkan 1.%u, supported: %u.%u", (unsigned)VK_VERSION_MINOR(used),
         (unsigned)VK_VERSION_MAJOR(supported), (unsigned)VK_VERSION_MINOR(supported));
   return used;
}

static bool select_instance_extensions(const char **names, uint32_t *count,
      bool enable_debug_utils, bool enable_validation_layer)
{
   extension_list_t list;
   extension_list_t layer_list;
   VkResult res = list_extensions(&list, VK_NULL_HANDLE, NULL);

   *count = 0;
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkEnumerateInstanceExtensionProperties failed: ");
      return false;
   }
   if (!list.count)
   {
      common_log(VULKAN_ERROR, "Vulkan: No extensions supported by instance.");
      return false;
   }

   layer_list.properties = NULL;
   layer_list.count      = 0;
   if (enable_validation_layer)
   {
      res = list_extensions(&layer_list, VK_NULL_HANDLE, validation_layer_name);
      if (res != VK_SUCCESS)
         LOG_VULKAN_ERROR(res,
               "vkEnumerateInstanceExtensionProperties failed for validation layers: ");
   }
   log_extensions(&list, "");
   log_extensions(&layer_list, " in validation layer");

   /* no surface: the frontend presents */
   if (!enable_extension(&list, names, count,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
      enable_extension(&layer_list, names, count,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

   if (enable_extension(&list, names, count, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)
         || enable_extension(&layer_list, names, count, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
      g_backend_info.bSupportsSettingObjectNames = true;
   else if (enable_debug_utils)
      common_log(VULKAN_WARN, "Vulkan: Debug utils requested, but extension is not available.");

   free(layer_list.properties);
   free(list.properties);
   return true;
}

VkInstance vulkan_create_instance(bool enable_debug_utils, bool enable_validation_layer,
      uint32_t *api_version)
{
   const char *extensions[VULKAN_MAX_EXTENSIONS];
   VkApplicationInfo app_info;
   VkInstanceCreateInfo info;
   VkInstance instance;
   VkResult res;

   memset(&app_info, 0, sizeof(app_info));
   memset(&info, 0, sizeof(info));
   if (!select_instance_extensions(extensions, &info.enabledExtensionCount, enable_debug_utils,
            enable_validation_layer))
      return VK_NULL_HANDLE;

   app_info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app_info.pApplicationName   = "Dolphin Emulator";
   app_info.applicationVersion = VK_MAKE_VERSION(5, 0, 0);
   app_info.pEngineName        = "Dolphin Emulator";
   app_info.engineVersion      = VK_MAKE_VERSION(5, 0, 0);
   app_info.apiVersion         = vulkan_instance_api_version();
   *api_version                = app_info.apiVersion;

   info.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   info.pApplicationInfo        = &app_info;
   info.ppEnabledExtensionNames = extensions;
   if (enable_validation_layer)
   {
      info.enabledLayerCount   = 1;
      info.ppEnabledLayerNames = &validation_layer_name;
   }

   res = vkCreateInstance(&info, NULL, &instance);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateInstance failed: ");
      return VK_NULL_HANDLE;
   }
   return instance;
}

void vulkan_enumerate_gpus(VkInstance instance, vulkan_gpu_list_t *gpus)
{
   VkResult res;
   gpus->count = VULKAN_MAX_GPUS;
   res         = vkEnumeratePhysicalDevices(instance, &gpus->count, gpus->devices);
   /* VK_INCOMPLETE: there are more, the first of which are listed */
   if (res == VK_SUCCESS || res == VK_INCOMPLETE)
      return;
   LOG_VULKAN_ERROR(res, "vkEnumeratePhysicalDevices failed: ");
   gpus->count = 0;
}

void vulkan_fill_backend_info(void)
{
   /* On every GPU */
   g_backend_info.api_type                           = API_TYPE_VULKAN;
   g_backend_info.bSupports3DVision                  = false;
   g_backend_info.bSupportsEarlyZ                    = true;
   g_backend_info.bSupportsPrimitiveRestart          = true;
   g_backend_info.bSupportsBindingLayout             = false;
   g_backend_info.bSupportsPaletteConversion         = true;
   g_backend_info.bSupportsClipControl               = true;
   g_backend_info.bSupportsMultithreading            = true;
   g_backend_info.bSupportsComputeShaders            = true;
   g_backend_info.bSupportsGPUTextureDecoding        = true;
   g_backend_info.bSupportsBitfield                  = true;
   g_backend_info.bSupportsPartialDepthCopies        = true;
   g_backend_info.bSupportsShaderBinaries            = true;
   g_backend_info.bSupportsPipelineCacheData         = false;
   g_backend_info.bSupportsDynamicSamplerIndexing    = true;
   g_backend_info.bSupportsBackgroundCompiling       = true;
   g_backend_info.bSupportsCopyToVram                = true;
   g_backend_info.bSupportsReversedDepthRange        = true;
   g_backend_info.bSupportsCoarseDerivatives         = true;
   g_backend_info.bSupportsTextureQueryLevels        = true;
   g_backend_info.bSupportsPartialMultisampleResolve = true;
   g_backend_info.bSupportsDynamicVertexLoader       = true;
   g_backend_info.bSupportsVSLinePointExpand         = true;
   g_backend_info.bSupportsHDROutput                 = true;

   /* Until it is known what the one in use can do */
   g_backend_info.bSupportsExclusiveFullscreen       = false;
   g_backend_info.bSupportsDualSourceBlend           = false;
   g_backend_info.bSupportsGeometryShaders           = false;
   g_backend_info.bSupportsGSInstancing              = false;
   g_backend_info.bSupportsBBox                      = false;
   g_backend_info.bSupportsFragmentStoresAndAtomics  = false;
   g_backend_info.bSupportsSSAA                      = false;
   g_backend_info.bSupportsDepthClamp                = false;
   g_backend_info.bSupportsST3CTextures              = false;
   g_backend_info.bSupportsBPTCTextures              = false;
   g_backend_info.bSupportsLogicOp                   = false;
   g_backend_info.bSupportsLargePoints               = false;
   g_backend_info.bSupportsLodBiasInSampler          = false;
   g_backend_info.bSupportsSettingObjectNames        = false;
   g_backend_info.bSupportsUnrestrictedDepthRange    = false;
}

void vulkan_fill_backend_info_features(const vulkan_device_info_t *info)
{
   backend_info_t *const backend               = &g_backend_info;
   const VkPhysicalDeviceFeatures *const f     = &info->features;

   backend->MaxTextureSize                     = info->max_image_dimension_2d;
   backend->bUsesLowerLeftOrigin               = false;
   backend->bSupportsDualSourceBlend           = f->dualSrcBlend != VK_FALSE;
   backend->bSupportsBBox                      = f->fragmentStoresAndAtomics != VK_FALSE;
   backend->bSupportsFragmentStoresAndAtomics  = backend->bSupportsBBox;
   backend->bSupportsSSAA                      = f->sampleRateShading != VK_FALSE;
   backend->bSupportsLogicOp                   = f->logicOp != VK_FALSE;

   /* Metal has none. */
   backend->bSupportsLodBiasInSampler          = info->driver_id != VK_DRIVER_ID_MOLTENVK;

   /* gl_Layer seems to need shaderTessellationAndGeometryPointSize. */
   backend->bSupportsGeometryShaders           =
         f->geometryShader && f->shaderTessellationAndGeometryPointSize;
   backend->bSupportsGSInstancing              = backend->bSupportsGeometryShaders;

   /* The temporal upscaler's motion vectors: a second target, written apart from the colour's
    * blending, the varyings through the geometry shaders' block */
   backend->bSupportsMotionVectors             =
         f->independentBlend && backend->bSupportsGeometryShaders;

   backend->bSupportsDepthClamp                = f->depthClamp && f->shaderClipDistance;

   /* BC1 to BC7: more than the DXT1, 3 and 5 that are needed */
   backend->bSupportsST3CTextures              = f->textureCompressionBC != VK_FALSE;
   backend->bSupportsBPTCTextures              = f->textureCompressionBC != VK_FALSE;

   /* Some devices have no point sizes above 1 (e.g. Adreno). Without one as large as the highest
    * internal resolution, EFB pokes are triangles, which is 6 times the vertices. */
   backend->bSupportsLargePoints = f->largePoints && info->point_size_range[0] <= 1.0f
      && info->point_size_range[1] >= 16;

   /* The way primitive restart is used here is broken on AMD's binary drivers: it seems to be fine
    * on GCN 1 and 2, is not known of on GCN 3, and causes driver resets on GCN 4. */
   if (driver_has_bug(DRIVER_BUG_PRIMITIVE_RESTART))
      backend->bSupportsPrimitiveRestart = false;

   /* Broken, or broken with depth clamping, on some drivers: an inverted depth range then */
   if (driver_has_bug(DRIVER_BUG_BROKEN_REVERSED_DEPTH_RANGE))
      backend->bSupportsReversedDepthRange = false;

   /* Locks up Intel GPUs on MoltenVK/Metal */
   if (driver_has_bug(DRIVER_BUG_BROKEN_DYNAMIC_SAMPLER_INDEXING))
      backend->bSupportsDynamicSamplerIndexing = false;

   if (driver_has_bug(DRIVER_BUG_BROKEN_DISCARD_WITH_EARLY_Z))
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "You are attempting to use the Vulkan backend on an unsupported operating system. "
            "To prevent visual glitches and artifacts, please use the Metal backend or update "
            "to macOS Sonoma 14 or newer.");
}

static VkSampleCountFlags sample_counts_of(VkPhysicalDevice gpu, VkFormat format,
      VkImageUsageFlags usage)
{
   VkImageFormatProperties properties;
   memset(&properties, 0, sizeof(properties));
   vkGetPhysicalDeviceImageFormatProperties(gpu, format, VK_IMAGE_TYPE_2D,
         VK_IMAGE_TILING_OPTIMAL, usage, 0, &properties);
   return properties.sampleCounts;
}

void vulkan_fill_backend_info_multisample_modes(VkPhysicalDevice gpu,
      const vulkan_device_info_t *info)
{
   /* Those that the EFB's formats have too */
   const VkSampleCountFlags supported = info->color_sample_counts & info->depth_sample_counts
      & sample_counts_of(gpu, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      & sample_counts_of(gpu, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
   uint32_t samples;

   g_backend_info.AAModes = backend_aa_mode_bit(1);
   /* a flag's value is its samples */
   for (samples = 2; samples <= 64; samples *= 2)
   {
      if (supported & samples)
         g_backend_info.AAModes |= backend_aa_mode_bit(samples);
   }
}

/* The features of an extension, asked for with its structure, whose type is set */
static void get_extension_features(void *features)
{
   VkPhysicalDeviceFeatures2 features2;
   memset(&features2, 0, sizeof(features2));
   features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
   features2.pNext = features;
   vkGetPhysicalDeviceFeatures2(g_vulkan.physical_device, &features2);
}

static bool enable_device_extension(const extension_list_t *list, const char *name)
{
   return enable_extension(list, g_vulkan.device_extensions, &g_vulkan.num_device_extensions, name);
}

/* An extension is enabled only with its feature there to enable. */
static void select_dynamic_state(const extension_list_t *list)
{
   VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds;
   VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3;
   VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2;

   if (g_vulkan.info.api_version < VK_API_VERSION_1_1 || !vkGetPhysicalDeviceFeatures2
         || !has_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME))
      return;
   memset(&eds, 0, sizeof(eds));
   eds.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
   get_extension_features(&eds);
   g_vulkan.has_dynamic_state = eds.extendedDynamicState
      && enable_device_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);

   if (!g_vulkan.has_dynamic_state
         || !has_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME))
      return;
   memset(&eds3, 0, sizeof(eds3));
   eds3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
   get_extension_features(&eds3);
   g_vulkan.has_dynamic_blending = eds3.extendedDynamicState3ColorBlendEnable
      && eds3.extendedDynamicState3ColorBlendEquation && eds3.extendedDynamicState3ColorWriteMask
      && enable_device_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);

   if (!g_vulkan.has_dynamic_blending || !g_vulkan.info.features.logicOp
         || !eds3.extendedDynamicState3LogicOpEnable
         || !has_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME))
      return;
   memset(&eds2, 0, sizeof(eds2));
   eds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
   get_extension_features(&eds2);
   g_vulkan.has_dynamic_logic_op = eds2.extendedDynamicState2LogicOp
      && enable_device_extension(list, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
}

static void select_fast_linking(const extension_list_t *list)
{
   VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl;
   VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gpl_properties;
   VkPhysicalDeviceProperties2 properties2;

   if (!g_vulkan.has_dynamic_state || !vkGetPhysicalDeviceProperties2
         || !has_extension(list, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
         || !has_extension(list, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME))
      return;
   memset(&gpl, 0, sizeof(gpl));
   memset(&gpl_properties, 0, sizeof(gpl_properties));
   memset(&properties2, 0, sizeof(properties2));
   gpl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
   get_extension_features(&gpl);
   gpl_properties.sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
   properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
   properties2.pNext = &gpl_properties;
   vkGetPhysicalDeviceProperties2(g_vulkan.physical_device, &properties2);
   /* without fast linking, a link may cost what a whole pipeline does */
   g_vulkan.has_fast_linking = gpl.graphicsPipelineLibrary
      && gpl_properties.graphicsPipelineLibraryFastLinking
      && enable_device_extension(list, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
      && enable_device_extension(list, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
}

static bool select_device_extensions(bool enable_surface)
{
   extension_list_t list;
   const VkResult res = list_extensions(&list, g_vulkan.physical_device, NULL);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkEnumerateDeviceExtensionProperties failed: ");
      return false;
   }
   if (!list.count)
   {
      common_log(VULKAN_ERROR, "Vulkan: No extensions supported by device.");
      return false;
   }
   log_extensions(&list, "");

   if (enable_surface && !enable_device_extension(&list, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
   {
      common_log(VULKAN_ERROR, "Vulkan: Missing required extension %s.",
            VK_KHR_SWAPCHAIN_EXTENSION_NAME);
      free(list.properties);
      return false;
   }

   enable_device_extension(&list, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
   enable_device_extension(&list, "VK_KHR_portability_subset");
   select_dynamic_state(&list);
   select_fast_linking(&list);

   /* An unrestricted depth range is one of the few extensions that change what Vulkan does just by
    * being enabled, so it is only with depth clamp control there. */
   if (!driver_has_bug(DRIVER_BUG_BROKEN_DEPTH_CLAMP_CONTROL))
      g_backend_info.bSupportsUnrestrictedDepthRange =
            enable_device_extension(&list, VK_EXT_DEPTH_CLAMP_CONTROL_EXTENSION_NAME)
            && enable_device_extension(&list, VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME);

   free(list.properties);
   return true;
}

/* The families for graphics and, with a surface, to present to it: one for both where there is
 * one. The present one is the number of families where there is none. */
static bool select_queue_families(VkSurfaceKHR surface, uint32_t *num_families)
{
   VkQueueFamilyProperties families[MAX_QUEUE_FAMILIES];
   uint32_t count = 0;
   uint32_t i;

   vkGetPhysicalDeviceQueueFamilyProperties(g_vulkan.physical_device, &count, NULL);
   if (!count)
   {
      common_log(VULKAN_ERROR, "No queue families found on specified vulkan physical device.");
      return false;
   }
   if (count > MAX_QUEUE_FAMILIES)
      count = MAX_QUEUE_FAMILIES;
   vkGetPhysicalDeviceQueueFamilyProperties(g_vulkan.physical_device, &count, families);
   common_log(VULKAN_INFO, "%u vulkan queue families", (unsigned)count);

   *num_families                        = count;
   g_vulkan.graphics_queue_family_index = count;
   g_vulkan.present_queue_family_index  = count;
   for (i = 0; i < count; i++)
   {
      const bool has_graphics = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
      VkBool32 has_present    = VK_FALSE;
      if (has_graphics)
         g_vulkan.graphics_queue_family_index = i;
      if (surface)
      {
         const VkResult res = vkGetPhysicalDeviceSurfaceSupportKHR(g_vulkan.physical_device, i,
               surface, &has_present);
         if (res != VK_SUCCESS)
         {
            LOG_VULKAN_ERROR(res, "vkGetPhysicalDeviceSurfaceSupportKHR failed: ");
            return false;
         }
         if (has_present)
            g_vulkan.present_queue_family_index = i;
      }
      if (has_graphics && (has_present || !surface))
         break;
   }

   if (g_vulkan.graphics_queue_family_index == count)
   {
      common_log(VULKAN_ERROR, "Vulkan: Failed to find an acceptable graphics queue.");
      return false;
   }
   if (surface && g_vulkan.present_queue_family_index == count)
   {
      common_log(VULKAN_ERROR, "Vulkan: Failed to find an acceptable present queue.");
      return false;
   }
   return true;
}

static bool create_device(VkSurfaceKHR surface, bool enable_validation_layer)
{
   static const float priority = 1.0f;
   VkDeviceQueueCreateInfo queues[2];
   VkDeviceCreateInfo info;
   VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds;
   VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2;
   VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3;
   VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl;
   void *next = NULL;
   uint32_t num_families;
   VkResult res;

   if (!select_queue_families(surface, &num_families)
         || !select_device_extensions(surface != VK_NULL_HANDLE))
      return false;

   memset(queues, 0, sizeof(queues));
   queues[0].sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   queues[0].queueFamilyIndex = g_vulkan.graphics_queue_family_index;
   queues[0].queueCount       = 1;
   queues[0].pQueuePriorities = &priority;
   queues[1]                  = queues[0];
   queues[1].queueFamilyIndex = g_vulkan.present_queue_family_index;

   if (!g_vulkan.info.features.largePoints)
      common_log(VULKAN_WARN,
            "Vulkan: Missing large points feature. CPU EFB writes will be slower.");
   if (!g_vulkan.info.features.occlusionQueryPrecise)
      common_log(VULKAN_WARN,
            "Vulkan: Missing precise occlusion queries. Perf queries will be inaccurate.");

   if (g_vulkan.has_dynamic_state)
   {
      memset(&eds, 0, sizeof(eds));
      eds.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
      eds.extendedDynamicState = VK_TRUE;
      eds.pNext                = next;
      next                     = &eds;
   }
   if (g_vulkan.has_fast_linking)
   {
      memset(&gpl, 0, sizeof(gpl));
      gpl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
      gpl.graphicsPipelineLibrary = VK_TRUE;
      gpl.pNext                   = next;
      next                        = &gpl;
   }
   if (g_vulkan.has_dynamic_blending)
   {
      memset(&eds3, 0, sizeof(eds3));
      eds3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
      eds3.extendedDynamicState3ColorBlendEnable   = VK_TRUE;
      eds3.extendedDynamicState3ColorBlendEquation = VK_TRUE;
      eds3.extendedDynamicState3ColorWriteMask     = VK_TRUE;
      eds3.extendedDynamicState3LogicOpEnable      = g_vulkan.has_dynamic_logic_op;
      eds3.pNext                                   = next;
      next                                         = &eds3;
   }
   if (g_vulkan.has_dynamic_logic_op)
   {
      memset(&eds2, 0, sizeof(eds2));
      eds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
      eds2.extendedDynamicState2LogicOp = VK_TRUE;
      eds2.pNext                        = next;
      next                              = &eds2;
   }

   memset(&info, 0, sizeof(info));
   info.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   info.pNext                = next;
   info.queueCreateInfoCount = 1;
   if (g_vulkan.present_queue_family_index != g_vulkan.graphics_queue_family_index
         && g_vulkan.present_queue_family_index != num_families)
      info.queueCreateInfoCount = 2;
   info.pQueueCreateInfos       = queues;
   info.enabledExtensionCount   = g_vulkan.num_device_extensions;
   info.ppEnabledExtensionNames = g_vulkan.device_extensions;
   info.pEnabledFeatures        = &g_vulkan.info.features;
   if (enable_validation_layer)
   {
      info.enabledLayerCount   = 1;
      info.ppEnabledLayerNames = &validation_layer_name;
   }

   res = vkCreateDevice(g_vulkan.physical_device, &info, NULL, &g_vulkan.device);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateDevice failed: ");
      return false;
   }

   /* With the device made, the remaining entry points can be had. */
   if (!vulkan_load_device_functions(g_vulkan.device))
      return false;
   g_vulkan.has_dynamic_state = g_vulkan.has_dynamic_state && vkCmdSetCullModeEXT
      && vkCmdSetDepthTestEnableEXT && vkCmdSetDepthWriteEnableEXT && vkCmdSetDepthCompareOpEXT;
   g_vulkan.has_dynamic_blending = g_vulkan.has_dynamic_state && g_vulkan.has_dynamic_blending
      && vkCmdSetColorBlendEnableEXT && vkCmdSetColorBlendEquationEXT && vkCmdSetColorWriteMaskEXT;
   g_vulkan.has_dynamic_logic_op = g_vulkan.has_dynamic_blending && g_vulkan.has_dynamic_logic_op
      && vkCmdSetLogicOpEXT && vkCmdSetLogicOpEnableEXT;
   g_vulkan.has_fast_linking = g_vulkan.has_fast_linking && g_vulkan.has_dynamic_state;
   common_log(VULKAN_INFO,
         "Vulkan: cull mode and depth state %s, blending %s, logic op %s, pipelines %s",
         g_vulkan.has_dynamic_state ? "set per draw" : "in each pipeline",
         g_vulkan.has_dynamic_blending ? "set per draw" : "in each pipeline",
         g_vulkan.has_dynamic_logic_op ? "set per draw" : "in each pipeline",
         g_vulkan.has_fast_linking ? "linked from libraries" : "built whole");

   vkGetDeviceQueue(g_vulkan.device, g_vulkan.graphics_queue_family_index, 0,
         &g_vulkan.graphics_queue);
   if (surface)
      vkGetDeviceQueue(g_vulkan.device, g_vulkan.present_queue_family_index, 0,
            &g_vulkan.present_queue);
   return true;
}

static bool create_heap(uint32_t api_version)
{
   VkPhysicalDeviceMemoryProperties memory;
   VkPhysicalDeviceProperties properties;
   PFN_vkGetDeviceProcAddr get_proc_addr = vkGetDeviceProcAddr;
   vk_heap_fns_t fns;

   vkGetPhysicalDeviceMemoryProperties(g_vulkan.physical_device, &memory);
   vkGetPhysicalDeviceProperties(g_vulkan.physical_device, &properties);

   fns.allocate_memory      = vkAllocateMemory;
   fns.free_memory          = vkFreeMemory;
   fns.map_memory           = vkMapMemory;
   fns.unmap_memory         = vkUnmapMemory;
   fns.flush_ranges         = vkFlushMappedMemoryRanges;
   fns.invalidate_ranges    = vkInvalidateMappedMemoryRanges;
   fns.create_buffer        = vkCreateBuffer;
   fns.destroy_buffer       = vkDestroyBuffer;
   fns.create_image         = vkCreateImage;
   fns.destroy_image        = vkDestroyImage;
   fns.buffer_requirements  = vkGetBufferMemoryRequirements;
   fns.image_requirements   = vkGetImageMemoryRequirements;
   fns.buffer_requirements2 = NULL;
   fns.image_requirements2  = NULL;
   fns.bind_buffer          = vkBindBufferMemory;
   fns.bind_image           = vkBindImageMemory;

   /* Dedicated allocations: core in 1.1, or the two KHR extensions on 1.0. The frontend may hand
    * over vkGetInstanceProcAddr alone. */
   if (!get_proc_addr && vkGetInstanceProcAddr)
      get_proc_addr = (PFN_vkGetDeviceProcAddr)vkGetInstanceProcAddr(g_vulkan.instance,
            "vkGetDeviceProcAddr");
   if (get_proc_addr && api_version >= VK_API_VERSION_1_1)
   {
      fns.buffer_requirements2 = (PFN_vkGetBufferMemoryRequirements2)get_proc_addr(
            g_vulkan.device, "vkGetBufferMemoryRequirements2");
      fns.image_requirements2 = (PFN_vkGetImageMemoryRequirements2)get_proc_addr(
            g_vulkan.device, "vkGetImageMemoryRequirements2");
   }
   else if (get_proc_addr
         && vulkan_has_device_extension(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME)
         && vulkan_has_device_extension(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
   {
      fns.buffer_requirements2 = (PFN_vkGetBufferMemoryRequirements2)get_proc_addr(
            g_vulkan.device, "vkGetBufferMemoryRequirements2KHR");
      fns.image_requirements2 = (PFN_vkGetImageMemoryRequirements2)get_proc_addr(
            g_vulkan.device, "vkGetImageMemoryRequirements2KHR");
   }
   if (!fns.buffer_requirements2 || !fns.image_requirements2)
   {
      fns.buffer_requirements2 = NULL;
      fns.image_requirements2  = NULL;
   }

   g_vulkan.has_heap = vk_heap_init(&g_vulkan.heap, g_vulkan.device, &memory,
         properties.limits.nonCoherentAtomSize, &fns, 0, 0) != 0;
   if (!g_vulkan.has_heap)
      common_log(VULKAN_ERROR, "Vulkan: device memory entry points are missing");
   return g_vulkan.has_heap;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_utils_callback(
      VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
      const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
   int level = COMMON_LOG_LDEBUG;
   (void)types;
   (void)user;
   if (severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
      level = COMMON_LOG_LERROR;
   else if (severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
      level = COMMON_LOG_LWARNING;
   else if (severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
      level = COMMON_LOG_LINFO;
   if (level <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
      common_log(level, COMMON_LOG_HOST_GPU, __FILE__, __LINE__, "Vulkan debug message: %s",
            data->pMessage);
   return VK_FALSE;
}

static void enable_debug_messages(void)
{
   VkDebugUtilsMessengerCreateInfoEXT info;
   VkResult res;

   if (!vkCreateDebugUtilsMessengerEXT || !vkDestroyDebugUtilsMessengerEXT
         || !vkSubmitDebugUtilsMessageEXT)
      return;

   memset(&info, 0, sizeof(info));
   info.sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
   info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT
      | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
      | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT
      | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
   info.messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
      | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
      | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
   info.pfnUserCallback = debug_utils_callback;

   res = vkCreateDebugUtilsMessengerEXT(g_vulkan.instance, &info, NULL,
         &g_vulkan.debug_utils_messenger);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateDebugUtilsMessengerEXT failed: ");
      g_vulkan.debug_utils_messenger = VK_NULL_HANDLE;
   }
}

/* The driver of Mesa's that it is, or 0 (DRIVER_NAME_ALL) for one that is not Mesa's */
static enum driver_name mesa_driver(VkDriverId id)
{
   switch (id)
   {
      case VK_DRIVER_ID_MESA_RADV:
         return DRIVER_NAME_R600;
      case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA:
         return DRIVER_NAME_I965;
      case VK_DRIVER_ID_MESA_NVK:
         return DRIVER_NAME_NOUVEAU;
      case VK_DRIVER_ID_MESA_TURNIP:
         return DRIVER_NAME_FREEDRENO;
      case VK_DRIVER_ID_MESA_LLVMPIPE:
      case VK_DRIVER_ID_MESA_V3DV:
      case VK_DRIVER_ID_MESA_PANVK:
      case VK_DRIVER_ID_MESA_VENUS:
      case VK_DRIVER_ID_MESA_DOZEN:
      case VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA:
      case VK_DRIVER_ID_MESA_HONEYKRISP:
         return DRIVER_NAME_UNKNOWN;
      default:
         return DRIVER_NAME_ALL;
   }
}

static void init_driver_details(void)
{
   const vulkan_device_info_t *const info = &g_vulkan.info;
   const char *const device               = info->device_name;
   const uint32_t id                      = info->vendor_id;
   enum driver_vendor vendor              = DRIVER_VENDOR_UNKNOWN;
   enum driver_name name                  = mesa_driver(info->driver_id);

   /* Before Vulkan 1.2 only the names tell whose driver it is: these are from the reports sent to
    * vulkan.gpuinfo.org, as of 19/09/2017. */
   if (name != DRIVER_NAME_ALL)
      vendor = DRIVER_VENDOR_MESA;
   else if (id == 0x10DE)
   {
      /* The official binary driver. "NVIDIA" is not in the device's name. */
      vendor = DRIVER_VENDOR_NVIDIA;
      name   = DRIVER_NAME_NVIDIA;
   }
   else if (id == 0x1002 || id == 0x1022 || strstr(device, "AMD"))
   {
      /* RADV always has its name in the device's; else it is taken to be AMD's binary driver. */
      const bool is_radv = strstr(device, "RADV") != NULL;
      vendor             = is_radv ? DRIVER_VENDOR_MESA : DRIVER_VENDOR_ATI;
      name               = is_radv ? DRIVER_NAME_R600 : DRIVER_NAME_ATI;
   }
   else if (id == 0x8086 || id == 0x8087 || strstr(device, "Intel"))
   {
      /* But for the version nothing tells anv and the binary driver (Skylake+) apart: it is taken
       * to be anv on what is neither Windows nor macOS. */
#if defined(WIN32) || defined(__APPLE__)
      vendor = DRIVER_VENDOR_INTEL;
      name   = DRIVER_NAME_INTEL;
#else
      vendor = DRIVER_VENDOR_MESA;
      name   = DRIVER_NAME_I965;
#endif
   }
   else if (id == 0x5143 || strstr(device, "Adreno"))
   {
      vendor = DRIVER_VENDOR_QUALCOMM;
      name   = DRIVER_NAME_QUALCOMM;
   }
   else if (id == 0x13B6 || strstr(device, "Mali"))
   {
      vendor = DRIVER_VENDOR_ARM;
      name   = DRIVER_NAME_ARM;
   }
   else if (id == 0x1010 || strstr(device, "PowerVR"))
   {
      vendor = DRIVER_VENDOR_IMGTEC;
      name   = DRIVER_NAME_IMGTEC;
   }
   else if (id == 0x14E4 || strstr(device, "V3D 4.2"))
   {
      /* The VideoCore IV found in the RPI4 and upwards */
      vendor = DRIVER_VENDOR_MESA;
      name   = DRIVER_NAME_V3D;
   }
   else if (strstr(device, "Apple"))
   {
      vendor = DRIVER_VENDOR_APPLE;
      name   = DRIVER_NAME_PORTABILITY;
   }
   else
   {
      common_log(VULKAN_WARN, "Unknown Vulkan driver vendor, please report it to us.");
      common_log(VULKAN_WARN, "Vendor ID: %#X, Device Name: %s", (unsigned)id, device);
      name = DRIVER_NAME_UNKNOWN;
   }

   /* Vulkan on macOS goes through Metal, without the bugs of the vendor's own Vulkan drivers. */
   if (info->driver_id == VK_DRIVER_ID_MOLTENVK)
      name = DRIVER_NAME_PORTABILITY;

   driver_details_init(DRIVER_API_VULKAN, vendor, name, (double)info->driver_version,
         DRIVER_FAMILY_UNKNOWN);
}

bool vulkan_context_create(VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
      bool enable_debug_utils, bool enable_validation_layer, uint32_t api_version)
{
   memset(&g_vulkan, 0, sizeof(g_vulkan));
   g_vulkan.instance        = instance;
   g_vulkan.physical_device = gpu;
   vulkan_device_info_init(&g_vulkan.info, gpu);

   /* First, so that what is broken can be left alone */
   init_driver_details();
   if (enable_debug_utils)
      enable_debug_messages();

   if (create_device(surface, enable_validation_layer))
   {
      /* without the patch level */
      const uint32_t device_version = VK_MAKE_API_VERSION(0,
            VK_API_VERSION_MAJOR(g_vulkan.info.api_version),
            VK_API_VERSION_MINOR(g_vulkan.info.api_version), 0);
      if (create_heap(api_version < device_version ? api_version : device_version))
         return true;
   }

   /* With the instance goes the surface. */
   if (surface != VK_NULL_HANDLE)
      vkDestroySurfaceKHR(instance, surface, NULL);
   vulkan_context_destroy();
   return false;
}

void vulkan_context_destroy(void)
{
   if (!g_vulkan.instance)
      return;
   if (g_vulkan.has_heap)
      vk_heap_shutdown(&g_vulkan.heap);
   if (g_vulkan.device != VK_NULL_HANDLE)
      vkDestroyDevice(g_vulkan.device, NULL);
   if (g_vulkan.debug_utils_messenger != VK_NULL_HANDLE)
      vkDestroyDebugUtilsMessengerEXT(g_vulkan.instance, g_vulkan.debug_utils_messenger, NULL);
   vkDestroyInstance(g_vulkan.instance, NULL);
   memset(&g_vulkan, 0, sizeof(g_vulkan));
}

bool vulkan_has_device_extension(const char *name)
{
   uint32_t i;
   for (i = 0; i < g_vulkan.num_device_extensions; i++)
   {
      if (!strcmp(g_vulkan.device_extensions[i], name))
         return true;
   }
   return false;
}
