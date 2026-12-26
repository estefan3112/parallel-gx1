/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfigC.h"

#define VK_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

void vulkan_pipeline_cache_path(char *path, size_t size)
{
   shader_cache_file_name(path, size, API_TYPE_VULKAN, "Pipeline", false, true);
}

static void fill_info_of_gpu(VkInstance instance)
{
   vulkan_gpu_list_t gpus;
   vulkan_enumerate_gpus(instance, &gpus);
   g_backend_info.num_adapters = gpus.count;
   if (gpus.count != 0)
   {
      /* the one that is set, or the first */
      const u32 index = (u32)g_Config.iAdapter;
      const VkPhysicalDevice gpu = gpus.devices[index < gpus.count ? index : 0];
      vulkan_device_info_t info;
      vulkan_device_info_init(&info, gpu);
      vulkan_fill_backend_info_features(&info);
      vulkan_fill_backend_info_multisample_modes(gpu, &info);
   }
}

static void vulkan_fill_info(void)
{
   uint32_t api_version;
   VkInstance instance;

   vulkan_fill_backend_info();
   if (!vulkan_load_library())
   {
      common_msg_alert(VK_ALERT, "Failed to load Vulkan library.");
      return;
   }

   instance = vulkan_create_instance(false, false, &api_version);
   if (instance)
   {
      if (vulkan_load_instance_functions(instance))
         fill_info_of_gpu(instance);
      vkDestroyInstance(instance, NULL);
   }
   else
      common_msg_alert(VK_ALERT, "Failed to create Vulkan instance.");
   vulkan_unload_library();
}

static void vulkan_shutdown(void)
{
   if (g_vulkan.device)
      vkDeviceWaitIdle(g_vulkan.device);
   vulkan_save_pipeline_cache();

   video_backend_shutdown_shared();

   vulkan_objects_destroy();
   vulkan_state_destroy();
   /* freed now, or with the last object still out (the frontend's output textures) */
   vulkan_pipelines_shutdown();
   vulkan_shaders_shutdown();
   vulkan_textures_shutdown();
   vulkan_commands_destroy();
   vulkan_context_destroy();
   vulkan_unload_library();
}

const struct video_backend g_vulkan_backend = {
      VIDEO_BACKEND_VULKAN, "Vulkan", vulkan_fill_info, NULL, vulkan_shutdown};
