/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Vulkan.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Video.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VKGfx.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

/* The interface of the context there is, NULL without one */
static const struct retro_hw_render_interface_vulkan *s_iface;

/* The instance the frontend makes for the core: the version the loader has, up to 1.2, as the
 * backend calls the 1.1 functions (the Properties2 and Features2 queries and the feature chain
 * they fill) where the device has them, which a 1.0 instance leaves the loader emulating without
 * the chain. */
static uint32_t s_instance_api_version = VK_API_VERSION_1_0;

/* What the device is made with, from the frontend: its own wrapper (version 2 of the negotiation),
 * or what it needs of the device (version 1) */
typedef struct device_request
{
   VkInstance instance;
   const char **extensions;
   unsigned num_extensions;
   const char **layers;
   unsigned num_layers;
   const VkPhysicalDeviceFeatures *features;
   retro_vulkan_create_device_wrapper_t create;
   void *opaque;
} device_request_t;

static device_request_t s_request;

static void log_error(const char *text)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__, "%s", text);
}

/* ---- The functions the backend has in place of the library's. The instance, device and surface
 * are the frontend's, and so is the queue, which the frontend submits to from its own thread. */

static PFN_vkGetInstanceProcAddr s_vkGetInstanceProcAddr;
static PFN_vkGetDeviceProcAddr s_vkGetDeviceProcAddr;
static PFN_vkCreateDevice s_vkCreateDevice;
static PFN_vkQueueSubmit s_vkQueueSubmit;
static PFN_vkQueueWaitIdle s_vkQueueWaitIdle;

static VKAPI_ATTR VkResult VKAPI_CALL wrap_vkCreateInstance(const VkInstanceCreateInfo *info,
      const VkAllocationCallbacks *allocator, VkInstance *instance)
{
   (void)info;
   (void)allocator;
   *instance = s_request.instance;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL wrap_vkDestroyInstance(VkInstance instance,
      const VkAllocationCallbacks *allocator)
{
   (void)instance;
   (void)allocator;
}

static VKAPI_ATTR void VKAPI_CALL wrap_vkDestroyDevice(VkDevice device,
      const VkAllocationCallbacks *allocator)
{
   (void)device;
   (void)allocator;
}

static VKAPI_ATTR void VKAPI_CALL wrap_vkDestroySurfaceKHR(VkInstance instance,
      VkSurfaceKHR surface, const VkAllocationCallbacks *allocator)
{
   (void)instance;
   (void)surface;
   (void)allocator;
}

static VKAPI_ATTR VkResult VKAPI_CALL wrap_vkQueueSubmit(VkQueue queue, uint32_t count,
      const VkSubmitInfo *submits, VkFence fence)
{
   VkResult result;
   s_iface->lock_queue(s_iface->handle);
   result = s_vkQueueSubmit(queue, count, submits, fence);
   s_iface->unlock_queue(s_iface->handle);
   return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL wrap_vkQueueWaitIdle(VkQueue queue)
{
   VkResult result;
   s_iface->lock_queue(s_iface->handle);
   result = s_vkQueueWaitIdle(queue);
   s_iface->unlock_queue(s_iface->handle);
   return result;
}

/* A list of names, as Vulkan takes them, with room for every one it is given */
typedef struct name_list
{
   const char **names;
   uint32_t count;
} name_list_t;

/* Unless it is there */
static void add_name(name_list_t *list, const char *name)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
   {
      if (!strcmp(name, list->names[i]))
         return;
   }
   list->names[list->count++] = name;
}

static void add_names(name_list_t *list, const char *const *names, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      if (names[i])
         add_name(list, names[i]);
   }
}

static bool has_extension(const VkExtensionProperties *props, uint32_t count, const char *name)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      if (!strcmp(name, props[i].extensionName))
         return true;
   }
   return false;
}

/* The backend's extensions and the frontend's, and one more; without the frontend's wrapper, which
 * sees to that itself, those the device does not have are left out */
static void collect_extensions(name_list_t *list, const VkDeviceCreateInfo *info,
      const VkExtensionProperties *props, uint32_t num_props)
{
   uint32_t kept = 0;
   uint32_t i;
   add_names(list, info->ppEnabledExtensionNames, info->enabledExtensionCount);
   add_names(list, s_request.extensions, s_request.num_extensions);
   if (has_extension(props, num_props, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME))
      add_name(list, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
   if (s_request.create)
      return;
   for (i = 0; i < list->count; i++)
   {
      if (has_extension(props, num_props, list->names[i]))
         list->names[kept++] = list->names[i];
      else
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Dropping unsupported device extension: %s", list->names[i]);
   }
   list->count = kept;
}

/* What this device offers, on the heap; false when out of memory */
static bool read_extensions(VkPhysicalDevice gpu, VkExtensionProperties **props, uint32_t *count)
{
   *props = NULL;
   *count = 0;
   vkEnumerateDeviceExtensionProperties(gpu, NULL, count, NULL);
   if (!*count)
      return true;
   *props = (VkExtensionProperties*)malloc(*count * sizeof(**props));
   if (!*props)
      return false;
   vkEnumerateDeviceExtensionProperties(gpu, NULL, count, *props);
   return true;
}

/* The features are a struct of VkBool32 */
static void add_features(VkPhysicalDeviceFeatures *features,
      const VkPhysicalDeviceFeatures *more)
{
   VkBool32 *const out      = (VkBool32*)features;
   const VkBool32 *const in = (const VkBool32*)more;
   size_t i;
   for (i = 0; i < sizeof(*features) / sizeof(*out); i++)
   {
      if (in[i])
         out[i] = VK_TRUE;
   }
}

static VKAPI_ATTR VkResult VKAPI_CALL wrap_vkCreateDevice(VkPhysicalDevice gpu,
      const VkDeviceCreateInfo *create_info, const VkAllocationCallbacks *allocator,
      VkDevice *device)
{
   VkDeviceCreateInfo info = *create_info;
   VkPhysicalDeviceFeatures features;
   VkExtensionProperties *props = NULL;
   VkResult result             = VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t num_props          = 0;
   name_list_t layers, extensions;

   /* These live through the call alone, with room for the backend's names, the frontend's, and
    * one more */
   layers.count     = 0;
   extensions.count = 0;
   layers.names     = (const char**)malloc(
         (info.enabledLayerCount + s_request.num_layers + 1) * sizeof(*layers.names));
   extensions.names = (const char**)malloc(
         (info.enabledExtensionCount + s_request.num_extensions + 1) * sizeof(*extensions.names));

   if (layers.names && extensions.names && read_extensions(gpu, &props, &num_props))
   {
      add_names(&layers, info.ppEnabledLayerNames, info.enabledLayerCount);
      add_names(&layers, s_request.layers, s_request.num_layers);
      collect_extensions(&extensions, &info, props, num_props);
      info.enabledLayerCount       = layers.count;
      info.ppEnabledLayerNames     = layers.count ? layers.names : NULL;
      info.enabledExtensionCount   = extensions.count;
      info.ppEnabledExtensionNames = extensions.count ? extensions.names : NULL;

      if (s_request.create)
      {
         *device = s_request.create(gpu, s_request.opaque, &info);
         result  = *device != VK_NULL_HANDLE ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
      }
      else
      {
         if (info.pEnabledFeatures)
            features = *info.pEnabledFeatures;
         else
            memset(&features, 0, sizeof(features));
         if (s_request.features)
            add_features(&features, s_request.features);
         info.pEnabledFeatures = &features;
         result                = s_vkCreateDevice(gpu, &info, allocator, device);
      }
   }
   free(props);
   free(extensions.names);
   free(layers.names);
   return result;
}

/* The function in place of the library's of that name, which is kept for it; or the library's */
static PFN_vkVoidFunction wrap_function(const char *name, PFN_vkVoidFunction function)
{
   if (!function)
      return NULL;
   if (!strcmp(name, "vkDestroyInstance"))
      return (PFN_vkVoidFunction)wrap_vkDestroyInstance;
   if (!strcmp(name, "vkDestroyDevice"))
      return (PFN_vkVoidFunction)wrap_vkDestroyDevice;
   if (!strcmp(name, "vkDestroySurfaceKHR"))
      return (PFN_vkVoidFunction)wrap_vkDestroySurfaceKHR;
   if (!strcmp(name, "vkCreateDevice"))
   {
      s_vkCreateDevice = (PFN_vkCreateDevice)function;
      return (PFN_vkVoidFunction)wrap_vkCreateDevice;
   }
   if (!strcmp(name, "vkQueueSubmit"))
   {
      s_vkQueueSubmit = (PFN_vkQueueSubmit)function;
      return (PFN_vkVoidFunction)wrap_vkQueueSubmit;
   }
   if (!strcmp(name, "vkQueueWaitIdle"))
   {
      s_vkQueueWaitIdle = (PFN_vkQueueWaitIdle)function;
      return (PFN_vkVoidFunction)wrap_vkQueueWaitIdle;
   }
   return function;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL wrap_vkGetInstanceProcAddr(VkInstance instance,
      const char *name)
{
   return wrap_function(name, s_vkGetInstanceProcAddr(instance, name));
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL wrap_vkGetDeviceProcAddr(VkDevice device,
      const char *name)
{
   return wrap_function(name, s_vkGetDeviceProcAddr(device, name));
}

/* ---- The frontend's negotiation */

static const VkApplicationInfo *get_application_info(void)
{
   static VkApplicationInfo info;
   s_instance_api_version =
         vulkan_load_library() ? vulkan_instance_api_version() : VK_API_VERSION_1_0;
   info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   info.pApplicationName   = "Dolphin-Emu";
   info.applicationVersion = 5; /* TODO: extract from Common::scm_desc_str */
   info.pEngineName        = "Dolphin-Emu";
   info.engineVersion      = 2;
   info.apiVersion         = s_instance_api_version;
   return &info;
}

#ifdef __APPLE__
/* VK_EXT_layer_settings only tunes MoltenVK; other Apple drivers such as KosmicKrisp don't offer
 * it, and requesting it anyway makes instance creation fail with VK_ERROR_EXTENSION_NOT_PRESENT. */
static bool has_layer_settings(PFN_vkGetInstanceProcAddr get_instance_proc_addr)
{
   const PFN_vkEnumerateInstanceExtensionProperties enumerate =
         (PFN_vkEnumerateInstanceExtensionProperties)get_instance_proc_addr(VK_NULL_HANDLE,
               "vkEnumerateInstanceExtensionProperties");
   VkExtensionProperties *props;
   uint32_t count = 0;
   bool found;
   if (!enumerate || enumerate(NULL, &count, NULL) != VK_SUCCESS || !count)
      return false;
   props = (VkExtensionProperties*)malloc(count * sizeof(*props));
   found = props && enumerate(NULL, &count, props) == VK_SUCCESS
         && has_extension(props, count, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
   free(props);
   return found;
}

static VkInstance create_instance(PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      const VkApplicationInfo *app, retro_vulkan_create_instance_wrapper_t create, void *opaque)
{
   static const char *const extensions[]     = { VK_EXT_LAYER_SETTINGS_EXTENSION_NAME };
   static const VkBool32 use_argument_buffers = VK_FALSE;
   VkLayerSettingsCreateInfoEXT settings;
   VkLayerSettingEXT setting;
   VkInstanceCreateInfo info;

   memset(&info, 0, sizeof(info));
   info.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   info.pApplicationInfo = app;
   if (has_layer_settings(get_instance_proc_addr))
   {
      memset(&setting, 0, sizeof(setting));
      setting.pLayerName   = "MoltenVK";
      setting.pSettingName = "MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS";
      setting.type         = VK_LAYER_SETTING_TYPE_BOOL32_EXT;
      setting.valueCount   = 1;
      setting.pValues      = &use_argument_buffers;
      memset(&settings, 0, sizeof(settings));
      settings.sType               = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT;
      settings.settingCount        = 1;
      settings.pSettings           = &setting;
      info.enabledExtensionCount   = 1;
      info.ppEnabledExtensionNames = extensions;
      info.pNext                   = &settings;
   }
   return create(opaque, &info);
}
#endif

/* The device for s_request; its functions go through this file from here on */
static bool make_device(struct retro_vulkan_context *context, VkPhysicalDevice gpu,
      VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr)
{
   const VkInstance instance = s_request.instance;
   vulkan_gpu_list_t gpus;

   vulkan_load_library();
   s_vkGetInstanceProcAddr = get_instance_proc_addr;
   s_vkGetDeviceProcAddr   = (PFN_vkGetDeviceProcAddr)get_instance_proc_addr(instance,
         "vkGetDeviceProcAddr");
   vkGetInstanceProcAddr   = wrap_vkGetInstanceProcAddr;
   vkGetDeviceProcAddr     = wrap_vkGetDeviceProcAddr;
   vkCreateInstance        = wrap_vkCreateInstance;

   if (!vulkan_load_instance_functions(instance))
   {
      log_error("Failed to load Vulkan instance functions.");
      return false;
   }
   vulkan_enumerate_gpus(instance, &gpus);
   if (gpus.count == 0)
   {
      log_error("No Vulkan physical devices available.");
      return false;
   }

   vulkan_fill_backend_info();
   g_backend_info.num_adapters = gpus.count;
   if (!vulkan_context_create(instance, gpu != VK_NULL_HANDLE ? gpu : gpus.devices[0], surface,
            false, false, s_instance_api_version))
   {
      log_error("Failed to create Vulkan device");
      return false;
   }

   context->gpu                = g_vulkan.physical_device;
   context->device             = g_vulkan.device;
   context->queue              = g_vulkan.graphics_queue;
   context->queue_family_index = g_vulkan.graphics_queue_family_index;
   /* the frontend presents; the queue the surface takes may be another family's */
   context->presentation_queue              = context->queue;
   context->presentation_queue_family_index = context->queue_family_index;
   if (g_vulkan.present_queue != VK_NULL_HANDLE)
   {
      context->presentation_queue              = g_vulkan.present_queue;
      context->presentation_queue_family_index = g_vulkan.present_queue_family_index;
   }
   return true;
}

static bool make_requested_device(struct retro_vulkan_context *context, VkPhysicalDevice gpu,
      VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr)
{
   const bool made = make_device(context, gpu, surface, get_instance_proc_addr);
   if (!made)
      vulkan_unload_library();
   /* the names are the frontend's, for this call */
   memset(&s_request, 0, sizeof(s_request));
   return made;
}

static bool create_device(struct retro_vulkan_context *context, VkInstance instance,
      VkPhysicalDevice gpu, VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **required_extensions,
      unsigned num_required_extensions, const char **required_layers,
      unsigned num_required_layers, const VkPhysicalDeviceFeatures *required_features)
{
   memset(&s_request, 0, sizeof(s_request));
   s_request.instance       = instance;
   s_request.extensions     = required_extensions;
   s_request.num_extensions = num_required_extensions;
   s_request.layers         = required_layers;
   s_request.num_layers     = num_required_layers;
   s_request.features       = required_features;
   return make_requested_device(context, gpu, surface, get_instance_proc_addr);
}

static bool create_device2(struct retro_vulkan_context *context, VkInstance instance,
      VkPhysicalDevice gpu, VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      retro_vulkan_create_device_wrapper_t create, void *opaque)
{
   if (!create)
   {
      log_error("Vulkan negotiation v2 requires a device creation wrapper.");
      return false;
   }
   memset(&s_request, 0, sizeof(s_request));
   s_request.instance = instance;
   s_request.create   = create;
   s_request.opaque   = opaque;
   return make_requested_device(context, gpu, surface, get_instance_proc_addr);
}

const struct retro_hw_render_context_negotiation_interface_vulkan libretro_vulkan_negotiation = {
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION,
   get_application_info,
   create_device,
   NULL, /* destroy_device */
#ifdef __APPLE__
   create_instance,
#else
   NULL,
#endif
   create_device2
};

/* ---- The context */

bool libretro_vulkan_take_interface(void)
{
   const struct retro_hw_render_interface *iface = NULL;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&iface) || !iface)
   {
      log_error("Failed to get HW rendering interface!");
      return false;
   }
   if (iface->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "HW render interface mismatch, expected %d, got %u",
            RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION, iface->interface_version);
      return false;
   }
   s_iface = (const struct retro_hw_render_interface_vulkan*)iface;
   return true;
}

void libretro_vulkan_drop_interface(void)
{
   s_iface = NULL;
}

static bool start_failed(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Failed to create %s", what);
   return false;
}

bool libretro_vulkan_start(float scale)
{
   const bool threaded = config_get_bool(&MAIN_CPU_THREAD);
   libretro_output_t *output;
   struct gfx_device *gfx;

   /* The context keeps a copy of the device's features and properties: nothing is enumerated
    * again */
   vulkan_fill_backend_info_features(&g_vulkan.info);
   vulkan_fill_backend_info_multisample_modes(g_vulkan.physical_device, &g_vulkan.info);
   vulkan_fill_backend_info_draw_state(&g_backend_info);
   video_config_activate();

   /* each of these is there for the ones after it */
   if (!vulkan_objects_create())
      return start_failed("the Vulkan object cache");
   if (!vulkan_commands_create(g_Config.bBackendMultithreading))
      return start_failed("the Vulkan command buffers");
   if (!vulkan_state_create())
      return start_failed("the Vulkan state tracker");

   /* Where the picture goes: the frontend's sync images, sized as the frame the frontend was told
    * of */
   libretro_gpu_thread_set_wanted(threaded);
   output = libretro_vulkan_output_new(s_iface, (uint32_t)(libretro_video_base_width() * scale),
         (uint32_t)(libretro_video_base_height() * scale), threaded);
   if (!output)
      return false;

   gfx = gfx_device_new();
   vulkan_gfx_install(gfx, output, scale);
   video_config_activate();
   return video_backend_init_shared(gfx, gfx_perf_query_new(), bounding_box_new());
}
