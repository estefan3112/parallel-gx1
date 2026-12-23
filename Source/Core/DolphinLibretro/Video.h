#pragma once

#include <libretro.h>
#include "DolphinLibretro/Common/Globals.h"
#include "DolphinLibretro/Common/Options.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "Common/Logging/Log.h"
#ifdef _WIN32
#define HAVE_D3D11
#define HAVE_D3D12
#include <libretro_d3d.h>
#include "VideoBackends/D3D/D3DBase.h"
#include "VideoBackends/D3D/D3DState.h"
#include "VideoBackends/D3D/DXShader.h"
#include "VideoBackends/D3D/DXTexture.h"
#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#endif
#ifdef HAS_VULKAN
#ifndef __APPLE__
#include "VideoBackends/Vulkan/VulkanLoader.h"
#endif
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "DolphinLibretro/Vulkan.h"
#include <libretro_vulkan.h>
#endif

namespace Libretro
{
namespace Video
{
int GetAdjustedBaseWidth();
int GetAdjustedBaseHeight();
/* The EFB scale the pictures are drawn and handed over at: the temporal
 * upscaler's while it asks for frames (SetUpscalerScale), else the
 * option's */
int GetEFBScale();
/* The scale chosen for the temporal upscaler's request, 0 when none; kept
 * across contexts */
void SetUpscalerScale(int scale);
void Init(void);
bool Video_InitializeBackend();
bool SetHWRender(retro_hw_context_type type, const int version_major = -1, const int version_minor = -1);
void ContextReset(void);
void ContextDestroy(void);

/* Direct3D 11 version 2 shares the immediate context with the frontend
 * by taking turns: the core holds the lock around everything it does
 * with the context, and never across video_refresh or a return to the
 * frontend. Recursive; no-ops on other APIs and on version 1. */
void D3D11Lock(void);
void D3D11Unlock(void);
/* Releases every level held, for video_refresh or a wait on the
 * frontend; returns them for D3D11Resume. */
unsigned D3D11Suspend(void);
void D3D11Resume(unsigned depth);

/* At the end of each retro_run: what the GPU thread finished is handed
 * over; when nothing new was shown, the frontend is told the last picture
 * repeats, so every run reports one frame. */
void EndFrame();
/* A picture the frontend reads inside video_refresh (D3D11 version 1),
 * reported at once: the first of the run. */
void RefreshNow(unsigned width, unsigned height);

/* The GPU loop on a thread of its own, for the APIs whose frontend
 * interface lets another thread submit (Vulkan): the frontend's thread
 * starts each field and takes what is done when its frame is due, and a
 * shader compiled or anything else slow on the GPU side holds up only
 * that thread. Pictures are published by the output and handed over by
 * EndFrame. */
bool GpuThreadWanted();
bool GpuThreadRunning();
void GpuThreadEnsure();
void GpuThreadStop();
/* The longest the frontend's thread waits for a field: only a wedged CPU
 * or GPU thread reaches it, never a disc read, a compile or a slow field,
 * and what reaches it degrades to repeated frames, not a frozen frontend. */
enum
{
  FIELD_WEDGE_US = 1000000
};
/* Waits for a field to end on the GPU thread since the last call, with 0
 * for as long as it takes, else until nothing has come for wedge_us; true
 * if one did. While it waits, audio (not NULL) is called on this thread each
 * time the CPU thread has sealed a field's audio, until it returns false: the
 * frontend gets the sound when it is made, however long the picture takes. */
bool GpuThreadWaitField(int64_t wedge_us, bool (*audio)(void));
/* Stops the GPU thread between two runs of its loop, so the frontend's
 * thread may use the video state, and lets it go again. */
void GpuThreadPark();
void GpuThreadUnpark();

#ifdef HAS_VULKAN
namespace Vk
{
const VkApplicationInfo* GetApplicationInfo(void);

#ifdef __APPLE__
VkInstance CreateInstance(PFN_vkGetInstanceProcAddr get_instance_proc_addr,
                          const VkApplicationInfo* app,
                          retro_vulkan_create_instance_wrapper_t create_instance_wrapper,
                          void* opaque);
#endif
bool CreateDevice(retro_vulkan_context* context, VkInstance instance, VkPhysicalDevice gpu,
                  VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
                  const char** required_device_extensions, unsigned num_required_device_extensions,
                  const char** required_device_layers, unsigned num_required_device_layers,
                  const VkPhysicalDeviceFeatures* required_features);
bool CreateDevice2(retro_vulkan_context* context, VkInstance instance, VkPhysicalDevice gpu,
                   VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
                   retro_vulkan_create_device_wrapper_t create_device_wrapper, void* opaque);
}  // namespace Vk
#endif

}  // namespace Video
}  // namespace Libretro
