/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Vulkan/VulkanLoader.h"

#include <stddef.h>

#include "Common/CommonFuncs.h"
#include "Common/DynamicLibrary.h"
#include "Common/MsgHandler.h"

#define VULKAN_MODULE_ENTRY_POINT(name, required) PFN_##name name;
#define VULKAN_INSTANCE_ENTRY_POINT(name, required) PFN_##name name;
#define VULKAN_DEVICE_ENTRY_POINT(name, required) PFN_##name name;
#include "VideoBackends/Vulkan/VulkanEntryPoints.inl"
#undef VULKAN_DEVICE_ENTRY_POINT
#undef VULKAN_INSTANCE_ENTRY_POINT
#undef VULKAN_MODULE_ENTRY_POINT

/* Where a function goes. Pointers to functions differ in type only. */
typedef struct vulkan_entry_point
{
   PFN_vkVoidFunction *function;
   const char *name;
   bool is_required;
} vulkan_entry_point_t;

static const vulkan_entry_point_t module_entry_points[] = {
#define VULKAN_MODULE_ENTRY_POINT(name, required) {(PFN_vkVoidFunction*)&name, #name, required},
#include "VideoBackends/Vulkan/VulkanEntryPoints.inl"
#undef VULKAN_MODULE_ENTRY_POINT
   {NULL, NULL, false}
};

static const vulkan_entry_point_t instance_entry_points[] = {
#define VULKAN_INSTANCE_ENTRY_POINT(name, required) {(PFN_vkVoidFunction*)&name, #name, required},
#include "VideoBackends/Vulkan/VulkanEntryPoints.inl"
#undef VULKAN_INSTANCE_ENTRY_POINT
   {NULL, NULL, false}
};

static const vulkan_entry_point_t device_entry_points[] = {
#define VULKAN_DEVICE_ENTRY_POINT(name, required) {(PFN_vkVoidFunction*)&name, #name, required},
#include "VideoBackends/Vulkan/VulkanEntryPoints.inl"
#undef VULKAN_DEVICE_ENTRY_POINT
   {NULL, NULL, false}
};

static common_dynamic_library_t s_library;

static void vulkan_forget(const vulkan_entry_point_t *entry)
{
   for (; entry->function; entry++)
      *entry->function = NULL;
}

static void vulkan_forget_functions(void)
{
   vulkan_forget(module_entry_points);
   vulkan_forget(instance_entry_points);
   vulkan_forget(device_entry_points);
}

static bool vulkan_open_library(void)
{
   char filename[64];
   common_dynamic_library_versioned_filename(filename, sizeof(filename), "vulkan", 1, -1);
   if (common_dynamic_library_open(&s_library, filename))
      return true;

   /* Android devices may not have libvulkan.so.1, only libvulkan.so. */
   common_dynamic_library_versioned_filename(filename, sizeof(filename), "vulkan", -1, -1);
   return common_dynamic_library_open(&s_library, filename);
}

bool vulkan_load_library(void)
{
   const vulkan_entry_point_t *entry;

   if (!s_library.handle && !vulkan_open_library())
      return false;

   for (entry = module_entry_points; entry->function; entry++)
   {
      *entry->function = (PFN_vkVoidFunction)common_dynamic_library_symbol(&s_library, entry->name);
      if (*entry->function || !entry->is_required)
         continue;
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Vulkan: Failed to load required module function %s", entry->name);
      vulkan_forget_functions();
      common_dynamic_library_close(&s_library);
      return false;
   }
   return true;
}

void vulkan_unload_library(void)
{
   common_dynamic_library_close(&s_library);
   if (!s_library.handle)
      vulkan_forget_functions();
}

static bool vulkan_check_function(const vulkan_entry_point_t *entry, const char *owner)
{
   if (*entry->function || !entry->is_required)
      return true;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_HOST_GPU, __FILE__, __LINE__,
         "Vulkan: Failed to load required %s function %s", owner, entry->name);
   return false;
}

bool vulkan_load_instance_functions(VkInstance instance)
{
   const vulkan_entry_point_t *entry;
   bool has_all = true;
   for (entry = instance_entry_points; entry->function; entry++)
   {
      *entry->function = vkGetInstanceProcAddr(instance, entry->name);
      has_all         &= vulkan_check_function(entry, "instance");
   }
   return has_all;
}

bool vulkan_load_device_functions(VkDevice device)
{
   const vulkan_entry_point_t *entry;
   bool has_all = true;
   for (entry = device_entry_points; entry->function; entry++)
   {
      *entry->function = vkGetDeviceProcAddr(device, entry->name);
      has_all         &= vulkan_check_function(entry, "device");
   }
   return has_all;
}

const char *vulkan_result_string(VkResult res)
{
   switch (res)
   {
#define VULKAN_RESULT_NAME(name) \
      case name:                 \
         return #name;
      VULKAN_RESULT_NAME(VK_SUCCESS)
      VULKAN_RESULT_NAME(VK_NOT_READY)
      VULKAN_RESULT_NAME(VK_TIMEOUT)
      VULKAN_RESULT_NAME(VK_EVENT_SET)
      VULKAN_RESULT_NAME(VK_EVENT_RESET)
      VULKAN_RESULT_NAME(VK_INCOMPLETE)
      VULKAN_RESULT_NAME(VK_ERROR_OUT_OF_HOST_MEMORY)
      VULKAN_RESULT_NAME(VK_ERROR_OUT_OF_DEVICE_MEMORY)
      VULKAN_RESULT_NAME(VK_ERROR_INITIALIZATION_FAILED)
      VULKAN_RESULT_NAME(VK_ERROR_DEVICE_LOST)
      VULKAN_RESULT_NAME(VK_ERROR_MEMORY_MAP_FAILED)
      VULKAN_RESULT_NAME(VK_ERROR_LAYER_NOT_PRESENT)
      VULKAN_RESULT_NAME(VK_ERROR_EXTENSION_NOT_PRESENT)
      VULKAN_RESULT_NAME(VK_ERROR_FEATURE_NOT_PRESENT)
      VULKAN_RESULT_NAME(VK_ERROR_INCOMPATIBLE_DRIVER)
      VULKAN_RESULT_NAME(VK_ERROR_TOO_MANY_OBJECTS)
      VULKAN_RESULT_NAME(VK_ERROR_FORMAT_NOT_SUPPORTED)
      VULKAN_RESULT_NAME(VK_ERROR_SURFACE_LOST_KHR)
      VULKAN_RESULT_NAME(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
      VULKAN_RESULT_NAME(VK_SUBOPTIMAL_KHR)
      VULKAN_RESULT_NAME(VK_ERROR_OUT_OF_DATE_KHR)
      VULKAN_RESULT_NAME(VK_ERROR_INCOMPATIBLE_DISPLAY_KHR)
      VULKAN_RESULT_NAME(VK_ERROR_VALIDATION_FAILED_EXT)
      VULKAN_RESULT_NAME(VK_ERROR_INVALID_SHADER_NV)
#undef VULKAN_RESULT_NAME
      default:
         return "UNKNOWN_VK_RESULT";
   }
}

void vulkan_log_result(int level, const char *file, int line, VkResult res, const char *msg)
{
   common_log(level, COMMON_LOG_VIDEO, file, line, "%s (%d: %s)", msg, (int)res,
         vulkan_result_string(res));
}

void vulkan_assert_failed(const char *condition, const char *file, int line)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, file, line,
            "An error occurred.\n\n  Condition: %s\n  File: %s\n  Line: %d\n\n"
            "Ignore and continue?", condition, file, line))
      Crash();
}
