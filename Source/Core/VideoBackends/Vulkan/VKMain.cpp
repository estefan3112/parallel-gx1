// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Vulkan/VideoBackend.h"

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/MsgHandler.h"

#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VulkanContext.h"

#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfig.h"

void vulkan_pipeline_cache_path(char* path, size_t size)
{
  shader_cache_file_name(path, size, API_TYPE_VULKAN, "Pipeline", false, true);
}

namespace Vulkan
{
void VideoBackend::InitBackendInfo()
{
  uint32_t api_version;
  VkInstance instance;

  vulkan_fill_backend_info();
  if (!vulkan_load_library())
  {
    PanicAlert("Failed to load Vulkan library.");
    return;
  }

  instance = vulkan_create_instance(false, false, &api_version);
  if (instance)
  {
    if (vulkan_load_instance_functions(instance))
    {
      vulkan_gpu_list_t gpus;
      vulkan_enumerate_gpus(instance, &gpus);
      g_backend_info.num_adapters = gpus.count;
      if (gpus.count != 0)
      {
        // Use the selected adapter, or the first to fill features.
        const u32 index = static_cast<u32>(g_Config.iAdapter);
        const VkPhysicalDevice gpu = gpus.devices[index < gpus.count ? index : 0];
        vulkan_device_info_t info;
        vulkan_device_info_init(&info, gpu);
        vulkan_fill_backend_info_features(&info);
        vulkan_fill_backend_info_multisample_modes(gpu, &info);
      }
    }
    vkDestroyInstance(instance, nullptr);
  }
  else
  {
    PanicAlert("Failed to create Vulkan instance.");
  }

  vulkan_unload_library();
}

/* The frontend owns the instance, the device and the window:
 * Libretro::Video brings the backend up on the device it negotiated. */
bool VideoBackend::Initialize(float backbuffer_scale)
{
  return false;
}

void VideoBackend::Shutdown()
{
  if (g_vulkan.device)
    vkDeviceWaitIdle(g_vulkan.device);

  vulkan_save_pipeline_cache();

  ShutdownShared();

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
}  // namespace Vulkan
