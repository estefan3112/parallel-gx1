/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VULKAN_CONTEXT_H
#define VIDEOBACKENDS_VULKAN_VULKAN_CONTEXT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoBackends/Vulkan/VulkanLoader.h"

RETRO_BEGIN_DECLS

/* The GPUs looked at, and the names of extensions kept, at most */
#define VULKAN_MAX_GPUS 16
#define VULKAN_MAX_EXTENSIONS 16

/* What is used of what a GPU is and can do */
typedef struct vulkan_device_info
{
   char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
   uint8_t pipeline_cache_uuid[VK_UUID_SIZE];
   uint32_t api_version;
   uint32_t driver_version;
   uint32_t vendor_id;
   uint32_t device_id;
   VkDeviceSize uniform_buffer_alignment;
   VkDeviceSize buffer_image_granularity;
   uint32_t max_texel_buffer_elements;
   uint32_t max_image_dimension_2d;
   VkSampleCountFlags color_sample_counts;
   VkSampleCountFlags depth_sample_counts;
   float point_size_range[2];
   float max_sampler_anisotropy;
   uint32_t subgroup_size;
   VkDriverId driver_id;              /* 0 before Vulkan 1.2 */
   VkPhysicalDeviceFeatures features; /* those that are used, which a device is made with */
   bool has_subgroup_operations;
} vulkan_device_info_t;

typedef struct vulkan_gpu_list
{
   VkPhysicalDevice devices[VULKAN_MAX_GPUS];
   uint32_t count;
} vulkan_gpu_list_t;

/* The instance, the GPU and the device in use; with no instance there is none */
typedef struct vulkan_context
{
   VkDevice device;
   vk_heap_t heap;
   VkQueue graphics_queue;
   uint32_t graphics_queue_family_index;
   uint32_t present_queue_family_index;
   VkQueue present_queue;
   VkInstance instance;
   VkPhysicalDevice physical_device;
   VkDebugUtilsMessengerEXT debug_utils_messenger;
   vulkan_device_info_t info;
   const char *device_extensions[VULKAN_MAX_EXTENSIONS]; /* literals */
   uint32_t num_device_extensions;
   bool has_heap;
   /* cull mode and depth test, write and compare set per draw (VK_EXT_extended_dynamic_state):
    * pipelines differing only there are one pipeline */
   bool has_dynamic_state;
   /* blending, its equation and the colour write mask set per draw as well
    * (VK_EXT_extended_dynamic_state3), with the state above */
   bool has_dynamic_blending;
   /* logic op enable and mode set per draw, with blending */
   bool has_dynamic_logic_op;
   /* pipelines linked fast from libraries of their parts (VK_EXT_graphics_pipeline_library with
    * fast linking), with the state above set per draw */
   bool has_fast_linking;
} vulkan_context_t;

extern vulkan_context_t g_vulkan;

/* The instance version to ask for: the highest up to 1.2 the loader has (the library loaded). */
uint32_t vulkan_instance_api_version(void);
/* VK_NULL_HANDLE where it fails, else with the version it was made for */
VkInstance vulkan_create_instance(bool enable_debug_utils, bool enable_validation_layer,
      uint32_t *api_version);
/* The first VULKAN_MAX_GPUS of them */
void vulkan_enumerate_gpus(VkInstance instance, vulkan_gpu_list_t *gpus);
void vulkan_device_info_init(vulkan_device_info_t *info, VkPhysicalDevice gpu);

/* Into g_backend_info: what is so on every GPU, then what one of them can do, which needs no
 * device made on it */
void vulkan_fill_backend_info(void);
void vulkan_fill_backend_info_features(const vulkan_device_info_t *info);
void vulkan_fill_backend_info_multisample_modes(VkPhysicalDevice gpu,
      const vulkan_device_info_t *info);

/* Makes the device. The instance and the surface are the context's from here on, also where this
 * fails. */
bool vulkan_context_create(VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
      bool enable_debug_utils, bool enable_validation_layer, uint32_t api_version);
void vulkan_context_destroy(void);

/* Whether the extension is there and enabled */
bool vulkan_has_device_extension(const char *name);

RETRO_END_DECLS

#endif
