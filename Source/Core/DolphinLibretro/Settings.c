/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Settings.h"

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCode.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"
#include "DiscIO/Enums.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/Common/PatchManager.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/VR.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/VideoConfig.h"

/* ---- The options that are a setting */

/* An option that is on or off, or a number; def is for a frontend without a value for it. Those
 * that are live change while the game runs. */
typedef struct bool_option
{
   config_bool_t *setting;
   const char *key;
   bool def;
   bool is_live;
} bool_option_t;

typedef struct int_option
{
   config_int_t *setting;
   const char *key;
   int def;
   bool is_live;
} int_option_t;

static const bool_option_t s_bool_options[] = {
   /* the core */
   { &MAIN_ACCURATE_CPU_CACHE, libretro_option_core_main_accurate_cpu_cache, false, false },
#if !defined(_DEBUG) && !defined(__SWITCH__)
   { &MAIN_FASTMEM, libretro_option_core_fastmem, true, false },
   { &MAIN_FASTMEM_ARENA, libretro_option_core_fastmem_arena, true, false },
#endif
   { &MAIN_CPU_THREAD, libretro_option_core_main_cpu_thread, true, false },
   /* dual core's GPU thread kept in step with the CPU thread */
   { &MAIN_SYNC_GPU, libretro_option_core_main_sync_gpu, false, false },
   { &MAIN_LOAD_GAME_INTO_MEMORY, libretro_option_core_main_load_game_into_memory, false, false },
   { &MAIN_ENABLE_CHEATS, libretro_option_core_cheats_enabled, false, false },
   { &MAIN_SKIP_IPL, libretro_option_core_skip_gc_bios, true, false },
   { &MAIN_MMU, libretro_option_core_main_mmu, false, false },
   { &MAIN_FAST_DISC_SPEED, libretro_option_core_fast_disc_speed, false, false },
   { &MAIN_DSP_HLE, libretro_option_audio_dsp_hle, true, false },
   { &MAIN_DSP_JIT, libretro_option_audio_dsp_jit, true, false },
   { &MAIN_BLUETOOTH_PASSTHROUGH_ENABLED, libretro_option_main_bluetooth_bluetooth_passthrough,
     false, false },
   /* the Wii's own */
   { &SYSCONF_WIDESCREEN, libretro_option_sysconf_widescreen, true, false },
   { &SYSCONF_PROGRESSIVE_SCAN, libretro_option_sysconf_progressive_scan, true, false },
   { &SYSCONF_PAL60, libretro_option_sysconf_pal60, true, false },
   { &SYSCONF_WIIMOTE_MOTOR, libretro_option_sysconf_enable_rumble, true, false },
   /* the picture */
   { &GFX_WIDESCREEN_HACK, libretro_option_gfx_settings_widescreen_hack, false, false },
   { &GFX_ENABLE_PIXEL_LIGHTING, libretro_option_gfx_settings_enable_pixel_lighting, false,
     false },
   { &GFX_FAST_DEPTH_CALC, libretro_option_gfx_settings_fast_depth_calculation, true, false },
   { &GFX_WAIT_FOR_SHADERS_BEFORE_STARTING, libretro_option_gfx_settings_wait_for_shaders, false,
     false },
   { &GFX_MODS_ENABLE, libretro_option_gfx_settings_mods_enable, false, false },
   { &GFX_PERF_QUERIES_ENABLE, libretro_option_gfx_gamespecific_gfx_perf_queries_enable, false,
     false },
   { &GFX_HIRES_TEXTURES, libretro_option_gfx_enhancements_load_custom_textures, false, false },
   { &GFX_CACHE_HIRES_TEXTURES, libretro_option_gfx_enhancements_cache_custom_textures, false,
     false },
   { &GFX_ENHANCE_FORCE_TRUE_COLOR, libretro_option_gfx_enhancements_force_true_color, true,
     true },
   { &GFX_ENHANCE_DISABLE_COPY_FILTER,
     libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter, true, true },
   { &GFX_ENHANCE_HDR_OUTPUT, libretro_option_gfx_enhancements_gfx_enhance_hdr_output, false,
     false },
   { &GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION,
     libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection, false, true },
   { &GFX_HACK_EFB_ACCESS_ENABLE, libretro_option_gfx_hacks_efb_access_enable, false, true },
   { &GFX_HACK_EFB_DEFER_INVALIDATION, libretro_option_gfx_hacks_efb_access_defer_invalidation,
     false, true },
   { &GFX_HACK_BBOX_ENABLE, libretro_option_gfx_hacks_bbox_enabled, false, true },
   { &GFX_HACK_FORCE_PROGRESSIVE, libretro_option_gfx_hacks_force_progressive, true, false },
   { &GFX_HACK_SKIP_EFB_COPY_TO_RAM, libretro_option_gfx_hacks_efb_to_texture, true, true },
   { &GFX_HACK_SKIP_XFB_COPY_TO_RAM, libretro_option_gfx_hacks_xfb_to_texture_enable, true, true },
   { &GFX_HACK_DISABLE_COPY_TO_VRAM, libretro_option_gfx_hacks_efb_to_vram, false, true },
   { &GFX_HACK_DEFER_EFB_COPIES, libretro_option_gfx_hacks_defer_efb_copies, true, true },
   { &GFX_HACK_IMMEDIATE_XFB, libretro_option_gfx_hacks_immediate_xfb, false, true },
   { &GFX_HACK_SKIP_DUPLICATE_XFBS, libretro_option_gfx_hacks_skip_dupe_frames, true, true },
   { &GFX_HACK_EARLY_XFB_OUTPUT, libretro_option_gfx_hacks_early_xfb_output, true, false },
   { &GFX_HACK_COPY_EFB_SCALED, libretro_option_gfx_hacks_efb_scaled_copy, true, true },
   { &GFX_HACK_EFB_EMULATE_FORMAT_CHANGES, libretro_option_gfx_hacks_efb_emulate_format_changes,
     false, true },
   { &GFX_HACK_VERTEX_ROUNDING, libretro_option_gfx_hacks_vertex_rounding, false, true },
   { &GFX_HACK_FAST_TEXTURE_SAMPLING, libretro_option_gfx_hacks_fast_texture_sampling, true,
     true },
#ifdef __APPLE__
   { &GFX_HACK_NO_MIPMAPPING, libretro_option_gfx_hacks_no_mipmapping, false, true },
#endif
};

static const int_option_t s_int_options[] = {
   { &MAIN_CPU_CORE, libretro_option_core_cpu_core, CPU_CORE_PLATFORM_DEFAULT, false },
   { &GFX_EFB_SCALE, libretro_option_gfx_settings_efb_scale, 1, false },
   { &GFX_SHADER_COMPILATION_MODE, libretro_option_gfx_settings_shader_compilation_mode,
     SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS, false },
   { &GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES, libretro_option_gfx_settings_texture_cache_accuracy,
     128, true },
   { &GFX_ENHANCE_FORCE_TEXTURE_FILTERING,
     libretro_option_gfx_enhancements_force_texture_filtering_mode, TEXTURE_FILTERING_DEFAULT,
     true },
   { &GFX_ENHANCE_MAX_ANISOTROPY, libretro_option_gfx_enhancements_max_anisotropy,
     ANISOTROPIC_FILTERING_1X, true },
   { &GFX_HACK_EFB_ACCESS_TILE_SIZE, libretro_option_gfx_hacks_efb_access_tile_size, 64, true },
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static void load_options(void)
{
   size_t i;
   for (i = 0; i < COUNT(s_bool_options); i++)
   {
      const bool_option_t *const option = &s_bool_options[i];
      config_set_bool(CONFIG_LAYER_BASE, option->setting,
            libretro_options_get_bool(option->key, option->def));
   }
   for (i = 0; i < COUNT(s_int_options); i++)
   {
      const int_option_t *const option = &s_int_options[i];
      config_set_int(CONFIG_LAYER_BASE, option->setting,
            libretro_options_get_int(option->key, option->def));
   }
}

/* ---- The ones that are more than that */

/* 1 to 3: 2x, 4x and 8x MSAA, 4 to 6: the same with SSAA; anything else is none */
static void load_anti_aliasing(void)
{
   static const unsigned samples[] = { 1, 2, 4, 8, 2, 4, 8 };
   const int mode                  =
         libretro_options_get_int(libretro_option_gfx_settings_anti_aliasing, 0);
   const bool is_known             = mode > 0 && mode < (int)COUNT(samples);
   config_set_uint(CONFIG_LAYER_BASE, &GFX_MSAA, is_known ? samples[mode] : 1);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_SSAA, is_known && mode > 3);
}

static void load_language(void)
{
   const int language =
         libretro_options_get_int(libretro_option_core_language, DISC_LANGUAGE_ENGLISH);
   config_set_uint(CONFIG_LAYER_BASE, &SYSCONF_LANGUAGE, (uint32_t)language);
   config_set_int(CONFIG_LAYER_BASE, &MAIN_GC_LANGUAGE,
         disc_language_to_gamecube((disc_language_t)language));
}

/* The device under the console; a value that is not a number is none, as the option's default */
static void load_serial_port(void)
{
   const char *const value =
         libretro_options_get_string(libretro_option_sysconf_gc_sp1_device, "");
   char *end;
   long device = strtol(value, &end, 10);
   if (end == value || *end)
      device = EXI_DEVICE_NONE;
   config_set_int(CONFIG_LAYER_BASE, &MAIN_EXI_DEVICE[EXI_SLOT_SP1], (int32_t)device);
}

static void set_clock(int layer)
{
   const double clock = patch_manager_cpu_clock(
         libretro_options_get_double(libretro_option_core_cpu_clock_rate, 0.0));
   config_set_float(layer, &MAIN_OVERCLOCK, (float)clock);
   config_set_bool(layer, &MAIN_OVERCLOCK_ENABLE, clock != 1.0);
}

#if defined(IPHONEOS) || defined(__SWITCH__)
static bool can_run_jit(void)
{
#ifdef IPHONEOS
   struct retro_exec_mem_alloc probe;
   bool is_capable = false;
   memset(&probe, 0, sizeof(probe));
   probe.version = 1;
   if (libretro_environ_cb(RETRO_ENVIRONMENT_EXEC_MEM_ALLOC, &probe))
      return probe.mode != RETRO_EXEC_MEM_MODE_UNAVAILABLE;
   return libretro_environ_cb(RETRO_ENVIRONMENT_GET_JIT_CAPABLE, &is_capable) && is_capable;
#else
   return common_executable_memory_available();
#endif
}

static void go_without_jit(void)
{
   const int core = config_get_int(&MAIN_CPU_CORE);
   if (core == CPU_CORE_JIT64 || core == CPU_CORE_JITARM64)
      config_set_int(CONFIG_LAYER_BASE, &MAIN_CPU_CORE, CPU_CORE_CACHED_INTERPRETER);
   config_set_int(CONFIG_LAYER_BASE, &GFX_VERTEX_LOADER_TYPE, VERTEX_LOADER_SOFTWARE);
   core_display_message("CPU: Just in time compiler disabled as unavailable on your system");
}
#endif

/* Slot A holds the game's own card. Set for this run alone: the shared card is back once the option
 * is. */
static void insert_game_card(const char *path)
{
   config_set_string(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEMCARD_PATH[EXI_SLOT_A], path);
   config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_EXI_DEVICE[EXI_SLOT_A],
         EXI_DEVICE_MEMORY_CARD);
}

void libretro_settings_load(const char *game_card)
{
   /* What follows the settings is told of them once, when all are there */
   common_config_guard_begin();

   load_options();
   load_language();
   load_serial_port();
   load_anti_aliasing();
   set_clock(CONFIG_LAYER_BASE);
   gecko_set_code_handler_enabled(
         libretro_options_get_bool(libretro_option_core_gecko_code_handler, true));
   gba_screens_set_shown(
         libretro_options_get_bool(libretro_option_sysconf_gc_gba_screens, true));
#if defined(_DEBUG) || defined(__SWITCH__)
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_FASTMEM, false);
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_FASTMEM_ARENA, false);
#endif
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_WIIMOTE_CONTINUOUS_SCANNING,
         libretro_options_get_bool(libretro_option_sysconf_wiimote_continuous_scanning, false)
         || !strcmp(libretro_options_get_string(libretro_option_wiimote_default_device, ""),
               "real"));
   config_set_uint(CONFIG_LAYER_BASE, &SYSCONF_SENSOR_BAR_POSITION,
         (uint32_t)libretro_options_get_int(libretro_option_sysconf_sensor_bar_position, 0));
   if (game_card)
      insert_game_card(game_card);

   /* The picture is stretched over the frame; the Aspect Ratio option sets the aspect ratio the
    * frontend shows it at (Main.c, frame_aspect) */
   config_set_int(CONFIG_LAYER_BASE, &GFX_ASPECT_RATIO, ASPECT_MODE_STRETCH);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_BACKEND_MULTITHREADING, false);
   /* as many compiler threads as the machine has to spare, for building pipelines both before the
    * game starts and while it runs */
   config_set_int(CONFIG_LAYER_BASE, &GFX_SHADER_COMPILER_THREADS, -1);
   config_set_int(CONFIG_LAYER_BASE, &GFX_SHADER_PRECOMPILER_THREADS, -1);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_SHADER_CACHE,
         libretro_options_get_bool(libretro_option_gfx_settings_shader_cache, false)
         && !common_is_uwp());

   if (libretro_vr_enabled())
      libretro_vr_apply_config();
   g_core_config.boot_to_pause = true;
#if defined(IPHONEOS) || defined(__SWITCH__)
   if (!can_run_jit())
      go_without_jit();
#endif

   common_config_guard_end();
}

void libretro_settings_load_for_context(void)
{
   const bool is_vulkan = libretro_hw_render.context_type == RETRO_HW_CONTEXT_VULKAN;
   const char *const decoding =
         libretro_options_get_string(libretro_option_gfx_settings_gpu_texture_decoding, "auto");
   /* GPU texture decoding, auto: with Vulkan, which decodes ahead of the frame's draws */
   config_set_bool(CONFIG_LAYER_BASE, &GFX_ENABLE_GPU_TEXTURE_DECODING,
         strcmp(decoding, "auto")
               ? libretro_options_get_bool(libretro_option_gfx_settings_gpu_texture_decoding, false)
               : is_vulkan);
   /* Lines and points expanded to triangles in the vertex shader with Vulkan: their pipelines have
    * no geometry shader stage, and the ubershader ones are the triangles' (a third as many). */
   config_set_bool(CONFIG_LAYER_BASE, &GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION, is_vulkan);
}

void libretro_settings_load_microphones(void)
{
   if (!libretro_has_microphone_support)
      return;
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_EMULATE_WII_SPEAK,
         libretro_options_get_bool(libretro_option_sysconf_wii_speak_enable, false));
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WII_SPEAK_MUTED,
         libretro_options_get_bool(libretro_option_sysconf_wii_speak_muted, false));
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_EMULATE_LOGITECH_MIC[0],
         libretro_options_get_bool(libretro_option_sysconf_wii_logi_microphone_enable, false));
}

void libretro_settings_apply_clocks(void)
{
   const double rate = patch_manager_field_rate();
   set_clock(CONFIG_LAYER_CURRENT_RUN);
   config_set_float(CONFIG_LAYER_CURRENT_RUN, &MAIN_VI_OVERCLOCK, (float)rate);
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_VI_OVERCLOCK_ENABLE, rate != 1.0);
   config_set_float(CONFIG_LAYER_CURRENT_RUN, &MAIN_SYNC_GPU_OVERCLOCK,
         (float)patch_manager_gpu_clock());
}

/* ---- While the game runs */

static void update_wiimotes(void)
{
   const bool has_new_device =
         libretro_options_is_updated(libretro_option_wiimote_default_device);
   const bool has_new_scanning =
         libretro_options_is_updated(libretro_option_sysconf_wiimote_continuous_scanning);
   if (!has_new_device && !has_new_scanning)
      return;
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WIIMOTE_CONTINUOUS_SCANNING,
         libretro_options_get_cached_bool(libretro_option_sysconf_wiimote_continuous_scanning,
               false)
         || !strcmp(libretro_options_get_cached_string(libretro_option_wiimote_default_device, ""),
               "real"));
   wiimote_real_init();
   if (has_new_device)
      libretro_input_reset_ports();
}

void libretro_settings_update(void)
{
   size_t i;
   for (i = 0; i < COUNT(s_bool_options); i++)
   {
      const bool_option_t *const option = &s_bool_options[i];
      if (option->is_live && libretro_options_is_updated(option->key))
         config_set_bool(CONFIG_LAYER_BASE, option->setting,
               libretro_options_get_cached_bool(option->key, option->def));
   }
   for (i = 0; i < COUNT(s_int_options); i++)
   {
      const int_option_t *const option = &s_int_options[i];
      if (option->is_live && libretro_options_is_updated(option->key))
         config_set_int(CONFIG_LAYER_BASE, option->setting,
               libretro_options_get_cached_int(option->key, option->def));
   }
   if (libretro_options_is_updated(libretro_option_core_cpu_clock_rate))
      set_clock(CONFIG_LAYER_CURRENT_RUN);
   if (libretro_options_is_updated(libretro_option_sysconf_gc_gba_screens))
      gba_screens_set_shown(
            libretro_options_get_cached_bool(libretro_option_sysconf_gc_gba_screens, true));
   if (libretro_options_is_updated(libretro_option_sysconf_wii_speak_muted))
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WII_SPEAK_MUTED,
            libretro_options_get_cached_bool(libretro_option_sysconf_wii_speak_muted, false));
   update_wiimotes();
}
