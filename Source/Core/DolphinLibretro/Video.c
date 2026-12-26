/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Video.h"

#include <stdio.h>
#include <string.h>

#ifdef HAS_VULKAN
#include "DolphinLibretro/Vulkan.h"
#endif

#include "Common/Logging/LogC.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/VideoInterface.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Output.h"
#include "DolphinLibretro/VR.h"
#include "DolphinLibretro/VideoContexts/ContextStatus.h"
#include "DolphinLibretro/VideoContexts/GLContext.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

#ifdef _WIN32
#include "VideoBackends/D3D/DX11Context.h"
#include "VideoBackends/D3D12/DX12Context.h"

#define HAVE_D3D11
#define HAVE_D3D12
#include <libretro_d3d.h>

#include "DolphinLibretro/OutputD3D.h"
#endif
#ifdef HAS_OPENGL
#include "VideoBackends/OGL/OGLGfx.h"
#endif
#ifdef HAVE_DEKO3D
#include "VideoBackends/Deko3D/DKGfx.h"
#endif

/* The frontend's callback, behind one that counts what each retro_run hands over: a run whose
 * fields only repeated the last picture, or that ran out of time before its field ended, draws
 * nothing and reports a repeat, with the last picture's size.
 *
 * A picture drawn or handed over on the hardware is reported at the end of the run, the last one
 * drawn: the GPU loop can catch up on two fields in one run, after one that ran out of time, and
 * the frontend takes one frame a run. Pictures in memory, and those the frontend reads inside the
 * callback, go to it at once, the first of a run. */
static retro_video_refresh_t s_frontend_video_cb;
static struct
{
   unsigned sent;
   bool is_drawn;
   unsigned last_width;
   unsigned last_height;
} s_frames;

static int s_upscaler_scale;

/* ---- The picture's size */

int libretro_video_efb_scale(void)
{
   if (s_upscaler_scale > 0)
      return s_upscaler_scale;
   return libretro_options_get_cached_int(libretro_option_gfx_settings_efb_scale, 1);
}

void libretro_video_set_upscaler_scale(int scale)
{
   s_upscaler_scale = scale;
   video_config_set_upscaler_scale(scale);
}

int libretro_video_base_width(void)
{
   /* VR packs both eyes side by side, each at the full width. */
   return libretro_vr_enabled() ? EFB_WIDTH * 2 : EFB_WIDTH;
}

int libretro_video_base_height(void)
{
   if (!libretro_options_get_cached_bool(libretro_option_gfx_settings_crop_overscan, false))
      return EFB_HEIGHT;
   /* A 480-line signal (native NTSC, or a PAL game that switched to PAL60/EuRGB60 at runtime)
    * should report 480 so the frontend / CRT switchres picks a 480i@60 mode instead of stretching
    * a 576-line PAL mode down to ~52 Hz. The 60 Hz output is told by the current refresh rate,
    * since the cartridge region stays PAL even after the in-game 60 Hz switch. */
   if (retro_get_region() == RETRO_REGION_NTSC
         || vi_target_refresh_rate(core_system_video_interface(core_system_instance())) > 55.0)
      return 480;
   return 576;
}

void libretro_video_attach_upscaler(void)
{
   const struct retro_hw_render_upscaler_interface *upscaler = NULL;
   int scale                                                 = 0;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void*)&upscaler)
         || !upscaler
         || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION)
      upscaler = NULL;
   upscaler_set_interface(upscaler);
   upscaler_poll(!libretro_vr_enabled(), EFB_WIDTH, libretro_video_base_height());
   if (upscaler_requested())
      scale = upscaler_efb_scale(EFB_WIDTH, libretro_video_base_height());
   libretro_video_set_upscaler_scale(scale);
}

/* ---- The context */

void libretro_video_lock(void)
{
#ifdef _WIN32
   libretro_d3d11_lock();
#endif
}

void libretro_video_unlock(void)
{
#ifdef _WIN32
   libretro_d3d11_unlock();
#endif
}

static void context_destroy(void)
{
   /* the backend goes away with the context: its thread first */
   libretro_gpu_thread_stop();
   libretro_gpu_thread_set_wanted(false);
   upscaler_set_interface(NULL);

   libretro_context_mark_destroyed();

   /* the backend's teardown uses the context */
   libretro_video_lock();
#ifdef HAS_OPENGL
   if (g_gfx && config_string_is(&MAIN_GFX_BACKEND, "OGL"))
      ogl_set_system_framebuffer(0);
#endif
   if (g_video_backend)
      g_video_backend->shutdown();
#ifdef _WIN32
   if (libretro_hw_render.context_type == RETRO_HW_CONTEXT_D3D12)
      dx12_context_destroy();
   if (libretro_hw_render.context_type == RETRO_HW_CONTEXT_D3D11)
      dx11_context_clear();
#endif
#ifdef HAS_VULKAN
   libretro_vulkan_drop_interface();
#endif
   libretro_video_unlock();
#ifdef _WIN32
   libretro_d3d11_forget_context();
#endif
}

#ifdef HAVE_DEKO3D
/* The deko3d backend on the frontend's device, on a queue of its own */
static bool start_deko3d(int scale)
{
   const struct retro_hw_render_interface_deko3d *iface = NULL;
   struct deko_gfx_links links;
   struct gfx_device *gfx;

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&iface) || !iface
         || iface->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D
         || iface->interface_version != RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to get the deko3d rendering interface!");
      return false;
   }
   video_config_activate();

   gfx_links_fill(&links.common);
   links.video_refresh = libretro_video_cb;
   links.shader_cache  = g_ActiveConfig.bShaderCache;

   gfx = gfx_device_new();
   if (!deko_gfx_create(gfx, iface, (uint32_t)(libretro_video_base_width() * scale),
            (uint32_t)(libretro_video_base_height() * scale), (float)scale, &links))
   {
      gfx_device_delete(gfx);
      return false;
   }
   return video_backend_init_shared(gfx, gfx_perf_query_new(), bounding_box_new());
}
#endif

static bool start_backend(void)
{
   switch (libretro_hw_render.context_type)
   {
#ifdef HAS_VULKAN
      case RETRO_HW_CONTEXT_VULKAN:
         if (!libretro_vulkan_take_interface())
            return false;
         libretro_video_attach_upscaler();
         return libretro_vulkan_start((float)libretro_video_efb_scale());
#endif
#ifdef _WIN32
      case RETRO_HW_CONTEXT_D3D11:
         return libretro_d3d11_context_reset();
      case RETRO_HW_CONTEXT_D3D12:
         return libretro_d3d12_context_reset();
#endif
#ifdef HAVE_DEKO3D
      case RETRO_HW_CONTEXT_DEKO3D:
         return start_deko3d(libretro_video_efb_scale());
#endif
      default:
         break;
   }
   /* the backend fills its info and brings itself up, where it needs no device of the
    * frontend's */
   return g_video_backend && g_video_backend->init
         && g_video_backend->init((float)libretro_video_efb_scale());
}

void libretro_video_context_reset(void)
{
   libretro_context_mark_reset();
   if (start_backend())
      libretro_context_mark_initialized(true);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "The video backend did not come up");
}

/* ---- What context there is */

/* The interface a context is negotiated with, where the frontend knows of one */
#ifdef _WIN32
static void offer_negotiation(enum retro_hw_render_context_negotiation_interface_type type,
      const void *negotiation)
{
   struct retro_hw_render_context_negotiation_interface probe;
   probe.interface_type    = type;
   probe.interface_version = 0;
   if (libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT,
            &probe)
         && probe.interface_version >= 1)
      libretro_environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
            (void*)negotiation);
}
#endif

#if defined(HAS_VULKAN) || defined(_WIN32)
/* Tells the frontend to ready its temporal upscaler for the context; the interface comes after
 * context_reset */
static void announce_upscaler(void)
{
   const struct retro_hw_render_upscaler_interface *upscaler = NULL;
   libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void*)&upscaler);
}
#endif

/* What goes with the context granted, and the backend that draws with it */
static const char *finish_context(enum retro_hw_context_type type)
{
#ifdef _WIN32
   /* Version 2 of the interfaces, when the frontend has it: the frame is read where it is drawn,
    * and with Direct3D 11 from whichever thread presents */
   static const struct retro_hw_render_context_negotiation_interface_d3d11 d3d11 = {
      RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11,
      RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION,
      RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2
   };
   static const struct retro_hw_render_context_negotiation_interface_d3d12 d3d12 = {
      RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12,
      RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION,
      RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2
   };
#endif
   switch (type)
   {
#ifdef _WIN32
      case RETRO_HW_CONTEXT_D3D11:
         offer_negotiation(RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11, &d3d11);
         return "D3D";
      case RETRO_HW_CONTEXT_D3D12:
         offer_negotiation(RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12, &d3d12);
         announce_upscaler();
         return "D3D12";
#endif
#ifdef HAS_VULKAN
      case RETRO_HW_CONTEXT_VULKAN:
         libretro_environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
               (void*)&libretro_vulkan_negotiation);
         announce_upscaler();
         return "Vulkan";
#endif
      case RETRO_HW_CONTEXT_DEKO3D:
         return "Deko3D";
      case RETRO_HW_CONTEXT_OPENGL_CORE:
         return "OGL";
      default:
         /* a shared context is required with the "gl" video driver */
         if (!libretro_environ_cb(RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT, NULL))
            common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Unable to set a shared OpenGL context");
         return "OGL";
   }
}

typedef struct context_kind
{
   enum retro_hw_context_type type;
   unsigned major;
   unsigned minor;
   const char *name;
} context_kind_t;

/* In the order they are asked for. OpenGL 3.3 is the least the backend runs on, and OpenGL ES 3.0;
 * the frontend gives the highest version it has, but for a context that is not a core one, which is
 * not to be asked for above 3.0. */
static const context_kind_t s_contexts[] = {
#ifdef HAS_OPENGL
#if !defined(ANDROID) && !defined(__WEBOS__)
   { RETRO_HW_CONTEXT_OPENGL_CORE, 3, 3, "OpenGL Core" },
   { RETRO_HW_CONTEXT_OPENGL, 3, 0, "OpenGL" },
#endif
   { RETRO_HW_CONTEXT_OPENGLES_VERSION, 3, 2, "OpenGL ES" },
   { RETRO_HW_CONTEXT_OPENGLES_VERSION, 3, 1, "OpenGL ES" },
   { RETRO_HW_CONTEXT_OPENGLES3, 3, 0, "OpenGL ES" },
#endif
#ifdef _WIN32
   { RETRO_HW_CONTEXT_D3D12, 12, 0, "Direct3D" },
   { RETRO_HW_CONTEXT_D3D11, 11, 0, "Direct3D" },
#endif
#ifdef HAS_VULKAN
   { RETRO_HW_CONTEXT_VULKAN, VK_API_VERSION_1_0, 0, "Vulkan" },
#endif
#ifdef HAVE_DEKO3D
   { RETRO_HW_CONTEXT_DEKO3D, 1, 0, "deko3d" },
#endif
   { RETRO_HW_CONTEXT_NONE, 0, 0, NULL }
};

static bool ask_context(const context_kind_t *kind)
{
   struct retro_hw_render_callback *const hw = &libretro_hw_render;
#ifdef HAVE_DEKO3D
   if (kind->type == RETRO_HW_CONTEXT_DEKO3D && !deko_have_library())
      return false;
#endif
   hw->context_type    = kind->type;
   hw->context_reset   = libretro_video_context_reset;
   hw->context_destroy = context_destroy;
   hw->version_major   = kind->major;
   hw->version_minor   = kind->minor;
   /* deko3d draws y down on a device with its origin at the lower left: the top row comes first */
   hw->bottom_left_origin = kind->type != RETRO_HW_CONTEXT_DEKO3D;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, hw))
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "The frontend has no %s context", kind->name);
      return false;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__, "Using a %s context",
         kind->name);
   config_set_string(CONFIG_LAYER_BASE, &MAIN_GFX_BACKEND, finish_context(kind->type));
   return true;
}

/* The one the frontend prefers, and then any */
static bool ask_contexts(void)
{
   enum retro_hw_context_type preferred = RETRO_HW_CONTEXT_NONE;
   const context_kind_t *kind;
   if (libretro_environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred))
   {
      for (kind = s_contexts; kind->name; kind++)
      {
         if (kind->type == preferred && ask_context(kind))
            return true;
      }
   }
   for (kind = s_contexts; kind->name; kind++)
   {
      if (ask_context(kind))
         return true;
   }
   return false;
}

void libretro_video_init(void)
{
   const char *const renderer =
         libretro_options_get_cached_string(libretro_option_gfx_settings_renderer, "");
   if (!strcmp(renderer, "Hardware") && ask_contexts())
      return;
   libretro_hw_render.context_type = RETRO_HW_CONTEXT_NONE;
   config_set_string(CONFIG_LAYER_BASE, &MAIN_GFX_BACKEND,
         strcmp(renderer, "Software") ? "Null" : "Software Renderer");
}

bool libretro_gl_context(gl_context_t *context)
{
   const int scale = libretro_video_efb_scale();
   const enum retro_hw_context_type type = libretro_hw_render.context_type;

   context->get_proc_address  = libretro_hw_render.get_proc_address;
   context->video_cb          = libretro_video_cb;
   context->backbuffer_width  = libretro_video_base_width() * scale;
   context->backbuffer_height = libretro_video_base_height() * scale;
   context->is_gles           = type == RETRO_HW_CONTEXT_OPENGLES_VERSION
         || type == RETRO_HW_CONTEXT_OPENGLES3;
   return libretro_context_is_ready();
}

/* ---- The pictures */

static void count_video_refresh(const void *data, unsigned width, unsigned height, size_t pitch)
{
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
      s_frames.is_drawn = true;
   else if (s_frames.sent)
      return;
   if (data)
   {
      s_frames.last_width  = width;
      s_frames.last_height = height;
   }
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
      return;
   s_frames.sent++;
   s_frontend_video_cb(data, width, height, pitch);
}

void libretro_video_refresh_now(unsigned width, unsigned height)
{
   if (s_frames.sent)
      return;
   s_frames.sent++;
   s_frames.is_drawn    = false;
   s_frames.last_width  = width;
   s_frames.last_height = height;
   s_frontend_video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

void libretro_video_end_frame(void)
{
   libretro_output_hand_over();
   if (!s_frames.sent)
   {
      /* before the first picture, the size the frontend was told */
      if (!s_frames.last_width || !s_frames.last_height)
      {
         struct retro_system_av_info info;
         retro_get_system_av_info(&info);
         s_frames.last_width  = info.geometry.base_width;
         s_frames.last_height = info.geometry.base_height;
      }
      libretro_output_keep_readable();
      s_frontend_video_cb(s_frames.is_drawn ? RETRO_HW_FRAME_BUFFER_VALID : NULL,
            s_frames.last_width, s_frames.last_height, 0);
   }
   s_frames.is_drawn = false;
   s_frames.sent     = 0;
}

void libretro_video_reset_run(void)
{
   memset(&s_frames, 0, sizeof(s_frames));
   libretro_video_set_upscaler_scale(0);
}

void retro_set_video_refresh(retro_video_refresh_t cb)
{
   s_frontend_video_cb = cb;
   libretro_video_cb   = count_video_refresh;
   gbp_hle_set_video_refresh(cb);
}
