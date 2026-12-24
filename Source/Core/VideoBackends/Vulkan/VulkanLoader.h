/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VULKAN_LOADER_H
#define VIDEOBACKENDS_VULKAN_VULKAN_LOADER_H

/* The Vulkan library and its functions, as pointers of the functions' own names */

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#if defined(_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#if defined(HAVE_X11)
#define VK_USE_PLATFORM_XLIB_KHR
#endif

#if defined(ANDROID)
#define VK_USE_PLATFORM_ANDROID_KHR
#endif

#if defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT
#endif

#include "vulkan/vulkan.h"
#undef Success

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Logging/LogC.h"
#include "VideoBackends/Vulkan/VKHeap.h"

RETRO_BEGIN_DECLS

#define VULKAN_MODULE_ENTRY_POINT(name, required) extern PFN_##name name;
#define VULKAN_INSTANCE_ENTRY_POINT(name, required) extern PFN_##name name;
#define VULKAN_DEVICE_ENTRY_POINT(name, required) extern PFN_##name name;
#include "VideoBackends/Vulkan/VulkanEntryPoints.inl"
#undef VULKAN_DEVICE_ENTRY_POINT
#undef VULKAN_INSTANCE_ENTRY_POINT
#undef VULKAN_MODULE_ENTRY_POINT

/* The library, unless it is open already, with the functions that need no instance; no function is
 * there any more once it is unloaded */
bool vulkan_load_library(void);
void vulkan_unload_library(void);
/* The functions of an instance and of a device. False where one that is needed is missing. */
bool vulkan_load_instance_functions(VkInstance instance);
bool vulkan_load_device_functions(VkDevice device);

const char *vulkan_result_string(VkResult res);
void vulkan_log_result(int level, const char *file, int line, VkResult res, const char *msg);

#define LOG_VULKAN_ERROR(res, msg) \
   vulkan_log_result(COMMON_LOG_LERROR, __FILE__, __LINE__, res, msg)

/* Asks whether to go on where what must hold does not */
void vulkan_assert_failed(const char *condition, const char *file, int line);
#define VULKAN_ASSERT(condition) \
   ((condition) ? (void)0 : vulkan_assert_failed(#condition, __FILE__, __LINE__))

RETRO_END_DECLS

#endif
