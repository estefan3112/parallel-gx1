/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>

#include "Common/CPUDetect.h"
#include "Common/FPURoundMode.h"
#include "Common/FrameClock.h"
#include "Common/HttpService.h"
#include "Common/Logging/LogC.h"
#include "Common/Logging/LogManager.h"
#include "Common/MemoryUtil.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/scmrev.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/VideoInterface.h"
#include "Core/State.h"
#include "Core/SystemC.h"
#include "DiscIO/Enums.h"
#include "DolphinLibretro/Audio.h"
#include "DolphinLibretro/Cheats.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/Common/PatchManager.h"
#include "DolphinLibretro/Disks.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/Log.h"
#include "DolphinLibretro/Settings.h"
#include "DolphinLibretro/VR.h"
#include "DolphinLibretro/Video.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/Widescreen.h"
#ifdef HAS_OPENGL
#include "VideoBackends/OGL/OGLGfx.h"
#endif

/* ---- make PERF_TEST=1: counters the frontend shows (RetroArch: Settings > Logging > Performance
 * Counters, then the quick menu) */

#ifdef PERF_TEST
static struct retro_perf_callback s_perf_cb;
/* The field: starting it and waiting for the emulation threads to finish it */
static struct retro_perf_counter s_perf_field = { "dolphin_main_func", 0, 0, 0, false };
/* Handing the frame over */
static struct retro_perf_counter s_perf_end_frame = { "dolphin_end_frame", 0, 0, 0, false };

static void perf_start(struct retro_perf_counter *counter)
{
   if (!counter->registered && s_perf_cb.perf_register)
      s_perf_cb.perf_register(counter);
   if (s_perf_cb.perf_start)
      s_perf_cb.perf_start(counter);
}

static void perf_stop(struct retro_perf_counter *counter)
{
   if (s_perf_cb.perf_stop)
      s_perf_cb.perf_stop(counter);
}
#define PERF_START(counter) perf_start(&(counter))
#define PERF_STOP(counter) perf_stop(&(counter))
#else
#define PERF_START(counter) ((void)0)
#define PERF_STOP(counter) ((void)0)
#endif

/* ---- What the frontend was told of the game */

static struct
{
   bool is_widescreen;
   /* The aspect ratio last reported */
   float aspect;
   /* Whether the geometry last reported was sized for VR */
   bool is_vr;
   /* The EFB scale the frame size was last reported for */
   int scale;
   /* The core's rate, and the one the frontend paces by: what it was last given with the AV
    * info */
   double core_rate;
   double frontend_rate;
   /* The first settling of the rate after boot must not reinitialize the frontend's video, only a
    * real 50<->60 switch in the game should. */
   bool is_rate_settled;
} s_told;

void libretro_reset_run(void)
{
   memset(&s_told, 0, sizeof(s_told));
   libretro_video_reset_run();
}

/* The aspect ratio the game is drawn for */
static float eye_aspect(void)
{
   return s_told.is_widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
}

/* The picture is stretched over the frame and the frontend gets the Aspect Ratio mode's ratio, so
 * the picture is not scaled twice; Stretch and VR give 4:3 or 16:9 by whether the game runs
 * widescreen. */
static float frame_aspect(void)
{
   const aspect_mode_t mode = (aspect_mode_t)libretro_options_get_cached_int(
         libretro_option_gfx_settings_aspect_ratio, ASPECT_MODE_STRETCH);
   if (mode != ASPECT_MODE_STRETCH && !libretro_vr_enabled() && presenter_active()
         && widescreen_active())
   {
      const float aspect = presenter_draw_aspect_ratio(mode, false);
      if (aspect > 0.0f)
         return aspect;
   }
   return eye_aspect();
}

static bool is_widescreen(void)
{
   if (widescreen_active())
      return widescreen_is_game_widescreen() || g_Config.bWidescreenHack;
   if (core_system_is_wii())
      return config_get_bool(&SYSCONF_WIDESCREEN);
   return s_told.is_widescreen;
}

/* Before the game runs the console has no fields yet: a patch that changes how many it has a
 * second gives the rate it will run at. */
static double frame_rate(void)
{
   const double region_rate = retro_get_region() == RETRO_REGION_NTSC ? 60.0 / 1.001 : 50.0;
   const double rate = vi_target_refresh_rate(core_system_video_interface(core_system_instance()));
   if (!libretro_emuthread_launched)
   {
      const double patched = patch_manager_field_rate();
      if (patched != 1.0)
         return region_rate * patched;
   }
   return rate > 0.0 ? rate : region_rate;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   unsigned width, height, max_height;
   int scale;

   if (gbp_hle_active())
   {
      gbp_hle_get_av_info(info);
      return;
   }

   scale  = libretro_video_efb_scale();
   width  = (unsigned)libretro_video_base_width();
   height = (unsigned)libretro_video_base_height();
   /* a fixed maximum, at least any height at runtime, so the base can grow with the geometry
    * alone */
   max_height = height > 576 ? height : 576;

   s_told.scale         = scale;
   s_told.is_widescreen = is_widescreen();
   s_told.aspect        = frame_aspect();
   s_told.is_vr         = libretro_vr_enabled();

   info->geometry.base_width   = width * (unsigned)scale;
   info->geometry.base_height  = height * (unsigned)scale;
   info->geometry.max_width    = width * (unsigned)scale;
   info->geometry.max_height   = max_height * (unsigned)scale;
   /* in VR the frame holds both eyes side by side */
   info->geometry.aspect_ratio = s_told.is_vr ? s_told.aspect * 2.0f : s_told.aspect;

   info->timing.fps         = frame_rate();
   info->timing.sample_rate = libretro_audio_sample_rate();
   if (!libretro_emuthread_launched)
      s_told.frontend_rate = info->timing.fps;
}

/* RETRO_ENVIRONMENT_SET_GEOMETRY, or _SET_SYSTEM_AV_INFO, which alone carries the rate and the
 * largest size, and has the frontend make its video anew */
static void tell_av_info(unsigned command)
{
   struct retro_system_av_info info;
   retro_get_system_av_info(&info);
   libretro_environ_cb(command, &info);
}

/* ---- The core, without a game */

void retro_set_environment(retro_environment_t cb)
{
   static const struct retro_subsystem_memory_info gba_memory[] = {
      { "srm", RETRO_MEMORY_SAVE_RAM }
   };
   static const struct retro_subsystem_rom_info roms[] = {
      { "GBA ROM", "gba|gbc|gb|zip|7z", true, true, false, gba_memory, 1 },
      { "GameCube Disc", "rvz|gcm|iso|ciso|wbfs|gcz|tgc|m3u", true, false, true, NULL, 0 }
   };
   static const struct retro_subsystem_info subsystems[] = {
      { "Game Boy Player", "GBP", roms, 2, LIBRETRO_GBPLAYER_SUBSYSTEM },
      { NULL, NULL, NULL, 0, 0 }
   };

   libretro_environ_cb = cb;
   gbp_hle_set_environment(cb);
#ifdef IPHONEOS
   common_memory_set_environment(cb);
#endif
#ifdef PERF_TEST
   cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &s_perf_cb);
#endif
   cb(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void*)subsystems);
   /* before any game loads, so a frontend can list the options without one */
   libretro_options_set_variables();
}

/* The video thread, before it runs what the CPU thread asked: what was drawn goes first */
static void flush_before_requests(void)
{
   vertex_manager_flush();
}

/* The CPU thread, after it asked something of the video thread */
static void wake_for_request(void)
{
   fifo_run_gpu(core_system_fifo(core_system_instance()));
}

void retro_init(void)
{
   uint64_t quirks                = RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE;
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;

   common_cpu_detect();
   /* the frontend thread's SIMD state is the default the GPU decodes with */
   common_fpu_init();
   core_system_create();
   async_requests_init();
   async_requests_set_hooks(flush_before_requests, wake_for_request);

   libretro_environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &quirks);
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
   libretro_environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION,
         &libretro_msg_interface_version);

   http_service_init();
   libretro_disks_init();
}

void retro_deinit(void)
{
   libretro_emuthread_launched = false;
   libretro_disks_deinit();
   parallel_for_deinit();
   http_service_deinit();
   libretro_options_free_patch_options();
   async_requests_free();
   core_system_destroy();
#ifdef __SWITCH__
   common_executable_memory_release();
#endif
#ifdef PERF_TEST
   if (s_perf_cb.perf_log)
      s_perf_cb.perf_log();
#endif
}

/* A semantic version from the revision's description ("2512-226" is "2512.0.226"), with the short
 * hash as build metadata ("+13192dec3d") */
static const char *library_version(void)
{
   static char version[128];
   const char *const desc = SCM_DESC_STR;
   const char *const dash = strchr(desc, '-');
   if (version[0])
      return version;
   if (dash)
      snprintf(version, sizeof(version), "%.*s.0.%.*s+%.10s", (int)(dash - desc), desc,
            (int)strcspn(dash + 1, "-"), dash + 1, SCM_REV_STR);
   else
      snprintf(version, sizeof(version), "%s.0.0+%.10s", desc, SCM_REV_STR);
   return version;
}

void retro_get_system_info(struct retro_system_info *info)
{
   info->library_name     = "ParaLLEl GX1";
   info->library_version  = library_version();
   info->valid_extensions = "elf|dol|gcm|iso|tgc|wbfs|ciso|gcz|wad|wia|rvz|m3u|gba|gbc|gb";
   info->need_fullpath    = true;
   info->block_extract    = true;
}

unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

unsigned retro_get_region(void)
{
   if (gbp_hle_active() || disc_region_is_ntsc(g_core_config.region)
         || (core_system_is_wii() && config_get_bool(&SYSCONF_PAL60)) || core_system_is_triforce())
      return RETRO_REGION_NTSC;
   return RETRO_REGION_PAL;
}

void retro_reset(void)
{
   if (gbp_hle_active())
      gbp_hle_reset();
   else
      pi_reset_button_tap(core_system_processor_interface(core_system_instance()));
}

/* ---- The field in flight */

void libretro_finish_field(void)
{
   core_system_t *const system = core_system_instance();

   /* without the video backend, after the context is gone, there is no GPU to run */
   if (!core_system_is_dual_core(system) || !core_is_running(system) || !g_vertex_manager.created)
      return;
   if (libretro_gpu_thread_running())
   {
      /* the GPU thread finishes the field; parked then, until libretro_resume_after_field, so this
       * thread has the video state */
      while (core_is_field_in_flight() && core_get_state(system) == CORE_STATE_RUNNING)
         libretro_gpu_thread_wait_field(LIBRETRO_FIELD_WEDGE_US, NULL);
      libretro_gpu_thread_park();
      return;
   }
   /* stepping is what the end of a field leaves; a field's end already asked for stops the loop at
    * once, so it is run until the CPU thread has really stopped */
   while (core_is_field_in_flight() && core_get_state(system) == CORE_STATE_RUNNING)
      fifo_run_gpu_loop(core_system_fifo(system), 0);
}

void libretro_resume_after_field(void)
{
   libretro_gpu_thread_unpark();
}

/* ---- retro_run */

/* The console's memories, for the frontend's achievements and cheats */
static void tell_memory_map(core_system_t *system)
{
   memory_manager_t *const memory = core_system_memory(system);
   struct retro_memory_descriptor banks[2];
   struct retro_memory_map map;

   memset(banks, 0, sizeof(banks));
   banks[0].flags     = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
   banks[0].ptr       = memory->ram;
   banks[0].start     = 0x80000000;
   banks[0].len       = memory->ram_size_real;
   banks[0].addrspace = "MEM1";
   banks[1].flags     = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
   banks[1].ptr       = memory->exram;
   banks[1].start     = 0x90000000;
   banks[1].len       = memory->exram_size_real;
   banks[1].addrspace = "MEM2";

   map.descriptors     = banks;
   map.num_descriptors = core_system_is_wii() ? 2 : 1;
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

static bool refuse_to_run(const char *why)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "%s", why);
   libretro_log_frontend(RETRO_LOG_ERROR, why, 5000);
   libretro_environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   return false;
}

/* The first run with a context: the console starts. False where it cannot, the log saying why. */
static bool launch(core_system_t *system)
{
   /* Booting would draw through the video backend at once */
   if (!g_vertex_manager.created)
      return refuse_to_run("The video driver failed to initialize; see the log.");
   core_start(system);
   if (core_system_is_dual_core(system))
   {
      /* Until the CPU thread has reached its run loop, this thread runs the GPU: what the CPU
       * thread does first may wait on it, as the FIFO player clearing the EFB does. The CPU thread
       * interrupts the loop as it gets there. */
      libretro_video_lock();
      while (!cpu_run_state_reached(core_system_cpu(system))
            && core_get_state(system) != CORE_STATE_UNINITIALIZED)
         fifo_run_gpu_loop(core_system_fifo(system), LIBRETRO_FIELD_WEDGE_US);
      libretro_video_unlock();
   }
   /* The DSP or the disc did not come up: the emulation thread has shut the hardware down again, so
    * there is no CPU to run. */
   if (core_get_state(system) == CORE_STATE_UNINITIALIZED)
      return refuse_to_run("The boot failed; see the log.");

   libretro_emuthread_launched = true;
   s_told.core_rate            = vi_target_refresh_rate(core_system_video_interface(system));
   s_told.is_rate_settled      = false;
   tell_memory_map(system);
   return true;
}

/* The frontend's temporal upscaler: while it asks, frames are drawn at the size it wants, jittered,
 * with motion vectors and without MSAA of their own. The frame size follows
 * (libretro_video_efb_scale), so the pictures go to the frontend as drawn. */
static void update_upscaler(void)
{
   const unsigned height = (unsigned)libretro_video_base_height();
   const bool can_upscale = g_video_backend_kind == VIDEO_BACKEND_VULKAN
         || g_video_backend_kind == VIDEO_BACKEND_D3D12;
   int scale = 0;
   upscaler_poll(can_upscale && !libretro_vr_enabled(), EFB_WIDTH, height);
   if (upscaler_requested())
      scale = upscaler_efb_scale(EFB_WIDTH, height);
   if (scale > 0)
   {
      g_Config.bMotionVectors = true;
      g_Config.iMultisamples  = 1;
      g_Config.iEFBScale      = scale;
   }
   else if (g_Config.bMotionVectors)
   {
      g_Config.bMotionVectors = false;
      g_Config.iMultisamples  = config_get_uint(&GFX_MSAA);
      video_config_verify_validity(&g_Config);
   }
   libretro_video_set_upscaler_scale(scale);
}

/* The size the frames are made at: the option's, the upscaler's, and VR's two eyes */
static void update_frame_size(void)
{
   bool is_resized = false;
   if (libretro_options_is_updated(libretro_option_gfx_settings_vr_mode))
   {
      const bool is_vr = libretro_vr_enabled();
      if (is_vr || s_told.is_vr)
         libretro_vr_apply_config();
      is_resized = is_vr != s_told.is_vr;
   }
   update_upscaler();
   if (libretro_video_efb_scale() != s_told.scale)
      is_resized = true;
   if (libretro_options_is_updated(libretro_option_gfx_settings_efb_scale) || is_resized)
   {
      const enum retro_hw_context_type type = libretro_hw_render.context_type;
      g_Config.iEFBScale                    = libretro_video_efb_scale();
      tell_av_info(type == RETRO_HW_CONTEXT_D3D11 || type == RETRO_HW_CONTEXT_D3D12
                  ? RETRO_ENVIRONMENT_SET_GEOMETRY
                  : RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO);
   }
}

/* The rate changed, as when the user chose 60 Hz in a PAL game */
static void update_rate(core_system_t *system)
{
   const double rate = vi_target_refresh_rate(core_system_video_interface(system));
   /* A rate other than the one the frontend paces by, a 50<->60 switch or a savestate of another
    * rate, needs the whole AV info: only that carries the rate, which switchres uses too; then the
    * geometry rebuilds the surface its reinit drops. The first settling after boot keeps the
    * initial mode, so it is the geometry alone. */
   const bool is_new_mode = s_told.is_rate_settled && fabs(rate - s_told.frontend_rate) > 1.0;
   if (fabs(s_told.core_rate - rate) < 1e-6)
      return;
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Target refresh rate changed: %.4f Hz -> %.4f Hz", s_told.core_rate, rate);
   s_told.core_rate       = rate;
   s_told.is_rate_settled = true;
   if (is_new_mode)
   {
      s_told.frontend_rate = rate;
      tell_av_info(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO);
   }
   tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
}

static void update_geometry(core_system_t *system)
{
   update_frame_size();
   /* the geometry alone for the crop: a reinit would drop KMS to 240p */
   if (libretro_options_is_updated(libretro_option_gfx_settings_crop_overscan)
         || s_told.is_widescreen != is_widescreen()
         || fabs(frame_aspect() - s_told.aspect) > 0.001)
      tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
   update_rate(system);
   if (libretro_options_is_updated(libretro_option_gfx_settings_aspect_ratio))
   {
      /* VR sets the aspect ratio together with its stereoscopy settings */
      if (libretro_vr_enabled())
         libretro_vr_apply_config();
      else
         config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_ASPECT_RATIO, ASPECT_MODE_STRETCH);
      tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
   }
}

/* What does not wait for the game to run */
static void update_before_launch(void)
{
   libretro_options_check_for_updated_variables();
   if (libretro_options_is_updated(libretro_option_main_interface_log_level))
   {
#ifdef _DEBUG
      common_log_set_config_level(COMMON_LOG_LDEBUG);
#else
      common_log_set_config_level(libretro_options_get_cached_int(
            libretro_option_main_interface_log_level, COMMON_LOG_LINFO));
#endif
   }
   if (libretro_options_is_updated(libretro_option_gfx_settings_widescreen_hack))
      g_Config.bWidescreenHack = libretro_options_get_cached_bool(
            libretro_option_gfx_settings_widescreen_hack, false);
   /* Cropped to 4:3 where the geometry told is 480 lines (NTSC / PAL60), tracked per frame */
   g_Config.bCropToAspectRatio = libretro_video_base_height() == 480;
}

/* One field of the console. The field is waited for as long as it takes: the frontend owns the
 * pace, and nothing here decides it by the clock. Only a wedged thread, nothing for
 * LIBRETRO_FIELD_WEDGE_US, leaves this run a repeat and the field to a later one. */
static void run_field(core_system_t *system)
{
   fifo_manager_t *const fifo = core_system_fifo(system);
   const bool is_dual_core    = core_system_is_dual_core(system);

   if (is_dual_core)
   {
      libretro_gpu_thread_ensure();
      if (libretro_gpu_thread_running())
      {
         /* the GPU thread runs the field, and libretro_video_end_frame hands it over */
         fifo_arm_gpu_loop(fifo);
         core_run_field(system);
         libretro_gpu_thread_wait_field(LIBRETRO_FIELD_WEDGE_US, libretro_audio_push_fields_early);
         return;
      }
   }

   libretro_video_lock();
   g_frontend_takes_frames = true;
   if (is_dual_core)
   {
      fifo_arm_gpu_loop(fifo);
      core_run_field(system);
      while (fifo_run_gpu_loop(fifo, LIBRETRO_FIELD_WEDGE_US) == FIFO_GPU_LOOP_INTERRUPTED)
         ;
   }
   else
      cpu_run_single_frame(core_system_cpu(system));
   g_frontend_takes_frames = false;
   libretro_video_unlock();
}

void retro_run(void)
{
   core_system_t *const system = core_system_instance();
   double hz;

   if (gbp_hle_active())
   {
      gbp_hle_run();
      return;
   }

   /* One retro_run is one frame of the core's timebase, as long as the frontend was told */
   hz = s_told.core_rate > 1.0 ? s_told.core_rate : 60.0;
   frame_clock_advance((unsigned)(1e6 / hz + 0.5));
   upscaler_frame_shown(hz);

   if (libretro_take_shutdown_request())
      libretro_environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);

   libretro_input_init_sensors();
   update_before_launch();
   libretro_input_update();

   if (!libretro_emuthread_launched
         && (core_get_state(system) != CORE_STATE_STARTING || !launch(system)))
      return;

#ifdef HAS_OPENGL
   if (g_gfx && g_video_backend_kind == VIDEO_BACKEND_OGL)
      ogl_set_system_framebuffer((GLuint)libretro_hw_render.get_current_framebuffer());
#endif

   update_geometry(system);
   libretro_input_apply_options();
   libretro_settings_update();
   if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
      libretro_input_poll_sync_button();
   libretro_vr_update(eye_aspect());

   PERF_START(s_perf_field);
   run_field(system);
   PERF_STOP(s_perf_field);

   /* The field's audio before its picture: handing the picture over can take the frontend a while,
    * and the sound is already late by then. */
   libretro_audio_push_fields_early();

   PERF_START(s_perf_end_frame);
   libretro_video_end_frame();
   PERF_STOP(s_perf_end_frame);

   if (libretro_has_microphone_support)
   {
      /* as the field was run, which can have changed the rate */
      hz = vi_target_refresh_rate(core_system_video_interface(system));
      libretro_input_poll_microphones(hz > 1.0 ? hz : 60.0);
   }

   /* What the frame produced for the frontend, handed over from its own thread: the rumble asked
    * for and the field's audio */
   libretro_input_flush_devices();
   libretro_audio_push_fields();
}

/* ---- Savestates */

/* The whole state goes through data in mode, on this thread, which is the CPU thread meanwhile and
 * the video thread too: it is written and read in place. False when it did not fit, or something in
 * it refused. */
static bool do_state(uint8_t **data, size_t size, enum pointer_wrap_mode mode)
{
   core_system_t *const system = core_system_instance();
   const bool is_dual_core     = core_system_is_dual_core(system);
   const bool was_cpu          = core_is_cpu_thread();
   pointer_wrap_t p;

   if (!core_is_running(system))
      return false;

   libretro_finish_field();
   if (is_dual_core)
      async_requests_set_passthrough(true);
   if (!was_cpu)
      core_declare_cpu_thread(true);

   libretro_video_lock();
   pointer_wrap_init(&p, data, size, mode);
   core_do_state(system, &p);
   if (mode == POINTER_WRAP_READ)
   {
      /* run-ahead and netplay load what they ran before, a frame at a time: what is shown goes
       * on */
      int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
      if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context)
            || context == RETRO_SAVESTATE_CONTEXT_NORMAL)
         upscaler_reset();
      else
         upscaler_rewound();
   }
   libretro_video_unlock();

   if (!was_cpu)
      core_declare_cpu_thread(false);
   if (is_dual_core)
      async_requests_set_passthrough(false);
   libretro_resume_after_field();
   return p.mode == mode;
}

size_t retro_serialize_size(void)
{
   /* counted up from 0 */
   uint8_t *end = NULL;
   if (gbp_hle_active())
      return gbp_hle_serialize_size();
   do_state(&end, 0, POINTER_WRAP_MEASURE);
   return (size_t)(uintptr_t)end;
}

bool retro_serialize(void *data, size_t size)
{
   uint8_t *at = (uint8_t*)data;
   if (gbp_hle_active())
      return gbp_hle_serialize(data, size) != 0;
   return do_state(&at, size, POINTER_WRAP_WRITE);
}

bool retro_unserialize(const void *data, size_t size)
{
   uint8_t *at = (uint8_t*)data;
   if (gbp_hle_active())
      return gbp_hle_unserialize(data, size) != 0;
   return do_state(&at, size, POINTER_WRAP_READ);
}

/* ---- Memory */

size_t retro_get_memory_size(unsigned id)
{
   if (gbp_hle_active())
      return gbp_hle_memory_size(id);
   if (id != RETRO_MEMORY_SYSTEM_RAM)
      return 0;
   return core_system_memory(core_system_instance())->ram_size_real;
}

void *retro_get_memory_data(unsigned id)
{
   if (gbp_hle_active())
      return gbp_hle_memory_data(id);
   if (id != RETRO_MEMORY_SYSTEM_RAM)
      return NULL;
   return core_system_memory(core_system_instance())->ram;
}

/* ---- Cheats */

static bool are_cheats_imported(void)
{
   return libretro_options_get_bool(libretro_option_retroarch_core_cheats_import, true);
}

void retro_cheat_reset(void)
{
   if (gbp_hle_active())
   {
      gbp_hle_cheat_reset();
      return;
   }
   if (!config_get_bool(&MAIN_ENABLE_CHEATS) || !are_cheats_imported())
      return;
   libretro_finish_field();
   libretro_cheats_reset();
   libretro_resume_after_field();
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   if (gbp_hle_active())
   {
      gbp_hle_cheat_set(index, enabled, code);
      return;
   }
   if (!config_get_bool(&MAIN_ENABLE_CHEATS))
   {
      core_display_message("You cannot apply any cheats until you have enabled the following "
                           "option:\nCore > Internal Cheats - set this to ON");
      return;
   }
   if (!are_cheats_imported())
   {
      core_display_message("You cannot apply any cheats until you enabled the following option:\n"
                           "Core > Automatically Import Cheats into RetroArch - set this to ON");
      return;
   }
   libretro_finish_field();
   /* by code, as the index is unreliable */
   libretro_cheats_set(code, enabled);
   libretro_resume_after_field();
}
