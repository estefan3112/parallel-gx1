#pragma once

#include <cassert>
#include <string>
#include <vector>

#include <libretro.h>

#include "DolphinLibretro/Common/OptionsC.h"

#include "Common/Logging/Log.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/PowerPC.h"
#include "DiscIO/Enums.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "VideoCommon/VideoConfig.h"

namespace Libretro
{

inline bool GetVariable(const char* key, const char*& out_value)
{
  return libretro_options_get_variable(key, &out_value);
}
template <typename T>
T GetOption(const char* key, T def);
template <> inline bool GetOption<bool>(const char* key, bool def)
{
  return libretro_options_get_bool(key, def);
}
template <> inline int GetOption<int>(const char* key, int def)
{
  return libretro_options_get_int(key, def);
}
template <> inline double GetOption<double>(const char* key, double def)
{
  return libretro_options_get_double(key, def);
}
template <> inline const char* GetOption<const char*>(const char* key, const char* def)
{
  return libretro_options_get_string(key, def);
}

namespace Options
{
inline void Init()
{
  libretro_options_init();
}
inline void SetVariables()
{
  libretro_options_set_variables();
}
// Offers the game's built-in patches as options of their own category, besides the others.
inline void SetPatchOptions(const struct patch_manager_game* game)
{
  libretro_options_set_patch_options(game);
}
inline void FreePatchOptions()
{
  libretro_options_free_patch_options();
}
inline void RegisterCache()
{
  libretro_options_register_cache();
}
inline void CheckForUpdatedVariables()
{
  libretro_options_check_for_updated_variables();
}

template <typename T>
T GetCached(const char* key, T def = T{});
template <> inline bool GetCached<bool>(const char* key, bool def)
{
  return libretro_options_get_cached_bool(key, def);
}
template <> inline int GetCached<int>(const char* key, int def)
{
  return libretro_options_get_cached_int(key, def);
}
template <> inline double GetCached<double>(const char* key, double def)
{
  return libretro_options_get_cached_double(key, def);
}
/* The value itself, without a copy: good until the frontend next changes the option. */
template <> inline const char* GetCached<const char*>(const char* key, const char* def)
{
  return libretro_options_get_cached_string(key, def);
}
inline bool IsUpdated(const char* key)
{
  return libretro_options_is_updated(key);
}

inline const char* CPUCoreToString(enum cpu_core_kind core)
{
  switch (core)
  {
  case CPU_CORE_INTERPRETER:
    return "Interpreter";
  case CPU_CORE_CACHED_INTERPRETER:
    return "Cached Interpreter";
  case CPU_CORE_JIT64:
    return "JIT64";
  case CPU_CORE_JITARM64:
    return "JIT ARM64";
  default:
    break;
  }

  return "";
}

// ======================================================
// Core
// ======================================================
namespace core {
inline constexpr const char* CPU_CORE = libretro_option_core_cpu_core;
inline constexpr const char* CPU_CLOCK_RATE = libretro_option_core_cpu_clock_rate;
inline constexpr const char* MAIN_CPU_THREAD = libretro_option_core_main_cpu_thread;
inline constexpr const char* MAIN_SYNC_GPU = libretro_option_core_main_sync_gpu;
inline constexpr const char* MAIN_LOAD_GAME_INTO_MEMORY =
    libretro_option_core_main_load_game_into_memory;
inline constexpr const char* FASTMEM = libretro_option_core_fastmem;
inline constexpr const char* FASTMEM_ARENA = libretro_option_core_fastmem_arena;
inline constexpr const char* MAIN_ACCURATE_CPU_CACHE = libretro_option_core_main_accurate_cpu_cache;
inline constexpr const char* CHEATS_ENABLED = libretro_option_core_cheats_enabled;
inline constexpr const char* GECKO_CODE_HANDLER = libretro_option_core_gecko_code_handler;
inline constexpr const char* SKIP_GC_BIOS = libretro_option_core_skip_gc_bios;
inline constexpr const char* DISC_BASED_GAMES_BOOT_TO_WII_MENU =
    libretro_option_core_disc_based_games_boot_to_wii_menu;
inline constexpr const char* LANGUAGE = libretro_option_core_language;
inline constexpr const char* FAST_DISC_SPEED = libretro_option_core_fast_disc_speed;
inline constexpr const char* MAIN_MMU = libretro_option_core_main_mmu;
}  // namespace core

// ======================================================
// Audio / DSP
// ======================================================
  namespace audio {
  inline constexpr const char* DSP_HLE = libretro_option_audio_dsp_hle;
  inline constexpr const char* DSP_JIT = libretro_option_audio_dsp_jit;
}  // namespace audio

// ======================================================
// Interface
// ======================================================
namespace main_interface {
inline constexpr const char* LOG_LEVEL = libretro_option_main_interface_log_level;
inline constexpr const char* LOG_BOOT = libretro_option_main_interface_log_boot;
inline constexpr const char* LOG_CORE = libretro_option_main_interface_log_core;
inline constexpr const char* LOG_VIDEO = libretro_option_main_interface_log_video;
inline constexpr const char* LOG_COMMON = libretro_option_main_interface_log_common;
inline constexpr const char* LOG_HOST_GPU = libretro_option_main_interface_log_host_gpu;
inline constexpr const char* LOG_MEMMAP = libretro_option_main_interface_log_memmap;
inline constexpr const char* LOG_DSPINTERFACE = libretro_option_main_interface_log_dspinterface;
inline constexpr const char* LOG_DSPHLE = libretro_option_main_interface_log_dsphle;
inline constexpr const char* LOG_DSPLLE = libretro_option_main_interface_log_dsplle;
inline constexpr const char* LOG_DSP_MAIL = libretro_option_main_interface_log_dsp_mail;
}  // namespace main_interface

// ======================================================
// Bluetooth
// ======================================================
namespace main_bluetooth {
inline constexpr const char* BLUETOOTH_PASSTHROUGH =
    libretro_option_main_bluetooth_bluetooth_passthrough;
}  // namespace bluetooth

// ======================================================
// System Configuration (SYSCONF) - GC
// ======================================================
namespace sysconf_gc {
inline constexpr const char* SHARED_MEMORY_CARDS = libretro_option_sysconf_gc_shared_memory_cards;
inline constexpr const char* SP1_DEVICE = libretro_option_sysconf_gc_sp1_device;
inline constexpr const char* ENABLE_GAMECUBE_MIC = libretro_option_sysconf_gc_enable_gamecube_mic;
inline constexpr const char* HOTKEY_ACTIVATE_MICROPHONE =
    libretro_option_sysconf_gc_hotkey_activate_microphone;
inline constexpr const char* GBA_SCREENS = libretro_option_sysconf_gc_gba_screens;
}

// ======================================================
// System Configuration (SYSCONF) - Wii
// ======================================================
namespace sysconf {
inline constexpr const char* WIDESCREEN = libretro_option_sysconf_widescreen;
inline constexpr const char* PROGRESSIVE_SCAN = libretro_option_sysconf_progressive_scan;
inline constexpr const char* PAL60 = libretro_option_sysconf_pal60;
inline constexpr const char* SENSOR_BAR_POSITION = libretro_option_sysconf_sensor_bar_position;
inline constexpr const char* ENABLE_RUMBLE = libretro_option_sysconf_enable_rumble;
inline constexpr const char* WIIMOTE_CONTINUOUS_SCANNING =
    libretro_option_sysconf_wiimote_continuous_scanning;
inline constexpr const char* ALT_GC_PORTS_ON_WII = libretro_option_sysconf_alt_gc_ports_on_wii;
inline constexpr const char* WII_SPEAK_ENABLE = libretro_option_sysconf_wii_speak_enable;
inline constexpr const char* WII_SPEAK_MUTED = libretro_option_sysconf_wii_speak_muted;
inline constexpr const char* WII_LOGI_MICROPHONE_ENABLE =
    libretro_option_sysconf_wii_logi_microphone_enable;
}  // namespace sysconf

// ======================================================
// Graphics > Settings
// ======================================================
namespace gfx_settings {
inline constexpr const char* RENDERER = libretro_option_gfx_settings_renderer;
inline constexpr const char* WIDESCREEN_HACK = libretro_option_gfx_settings_widescreen_hack;
inline constexpr const char* ASPECT_RATIO = libretro_option_gfx_settings_aspect_ratio;
inline constexpr const char* CROP_OVERSCAN = libretro_option_gfx_settings_crop_overscan;
inline constexpr const char* EFB_SCALE = libretro_option_gfx_settings_efb_scale;
inline constexpr const char* SHADER_COMPILATION_MODE =
    libretro_option_gfx_settings_shader_compilation_mode;
inline constexpr const char* WAIT_FOR_SHADERS = libretro_option_gfx_settings_wait_for_shaders;
inline constexpr const char* SHADER_CACHE = libretro_option_gfx_settings_shader_cache;
inline constexpr const char* ANTI_ALIASING = libretro_option_gfx_settings_anti_aliasing;
inline constexpr const char* TEXTURE_CACHE_ACCURACY =
    libretro_option_gfx_settings_texture_cache_accuracy;
inline constexpr const char* GPU_TEXTURE_DECODING =
    libretro_option_gfx_settings_gpu_texture_decoding;
inline constexpr const char* ENABLE_PIXEL_LIGHTING =
    libretro_option_gfx_settings_enable_pixel_lighting;
inline constexpr const char* FAST_DEPTH_CALCULATION =
    libretro_option_gfx_settings_fast_depth_calculation;
inline constexpr const char* MODS_ENABLE = libretro_option_gfx_settings_mods_enable;
inline constexpr const char* VR_MODE = libretro_option_gfx_settings_vr_mode;
}  // namespace gfx_settings

// ======================================================
// Graphics > Enhancements
// ======================================================
namespace gfx_enhancements {
inline constexpr const char* MAX_ANISOTROPY = libretro_option_gfx_enhancements_max_anisotropy;
inline constexpr const char* FORCE_TEXTURE_FILTERING_MODE =
    libretro_option_gfx_enhancements_force_texture_filtering_mode;
inline constexpr const char* LOAD_CUSTOM_TEXTURES =
    libretro_option_gfx_enhancements_load_custom_textures;
inline constexpr const char* CACHE_CUSTOM_TEXTURES =
    libretro_option_gfx_enhancements_cache_custom_textures;
inline constexpr const char* FORCE_TRUE_COLOR = libretro_option_gfx_enhancements_force_true_color;
inline constexpr const char* GFX_ENHANCE_DISABLE_COPY_FILTER =
    libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter;
inline constexpr const char* GFX_ENHANCE_HDR_OUTPUT =
    libretro_option_gfx_enhancements_gfx_enhance_hdr_output;
inline constexpr const char* GFX_ARBITRARY_MIPMAP_DETECTION =
    libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection;
}  // namespace gfx_enhancements

// ======================================================
// Graphics > Hacks
// ======================================================
namespace gfx_hacks {
inline constexpr const char* EFB_ACCESS_ENABLE = libretro_option_gfx_hacks_efb_access_enable;
inline constexpr const char* EFB_ACCESS_DEFER_INVALIDATION =
    libretro_option_gfx_hacks_efb_access_defer_invalidation;
inline constexpr const char* EFB_ACCESS_TILE_SIZE = libretro_option_gfx_hacks_efb_access_tile_size;
inline constexpr const char* BBOX_ENABLED = libretro_option_gfx_hacks_bbox_enabled;
inline constexpr const char* FORCE_PROGRESSIVE = libretro_option_gfx_hacks_force_progressive;
inline constexpr const char* EFB_TO_TEXTURE = libretro_option_gfx_hacks_efb_to_texture;
inline constexpr const char* XFB_TO_TEXTURE_ENABLE =
    libretro_option_gfx_hacks_xfb_to_texture_enable;
inline constexpr const char* EFB_TO_VRAM = libretro_option_gfx_hacks_efb_to_vram;
inline constexpr const char* DEFER_EFB_COPIES = libretro_option_gfx_hacks_defer_efb_copies;
inline constexpr const char* IMMEDIATE_XFB = libretro_option_gfx_hacks_immediate_xfb;
inline constexpr const char* SKIP_DUPE_FRAMES = libretro_option_gfx_hacks_skip_dupe_frames;
inline constexpr const char* EARLY_XFB_OUTPUT = libretro_option_gfx_hacks_early_xfb_output;
inline constexpr const char* EFB_SCALED_COPY = libretro_option_gfx_hacks_efb_scaled_copy;
inline constexpr const char* EFB_EMULATE_FORMAT_CHANGES =
    libretro_option_gfx_hacks_efb_emulate_format_changes;
inline constexpr const char* VERTEX_ROUNDING = libretro_option_gfx_hacks_vertex_rounding;
inline constexpr const char* FAST_TEXTURE_SAMPLING =
    libretro_option_gfx_hacks_fast_texture_sampling;
#ifdef __APPLE__
inline constexpr const char* NO_MIPMAPPING = libretro_option_gfx_hacks_no_mipmapping;
#endif
}  // namespace gfx_hacks

// ======================================================
// Graphics > Game Specific
// ======================================================
namespace gfx_gamespecific {
inline constexpr const char* GFX_PERF_QUERIES_ENABLE =
    libretro_option_gfx_gamespecific_gfx_perf_queries_enable;
}  // namespace gfx_gamespecific

// ======================================================
// Wiimote IR / Gyro / Swing
// ======================================================
namespace wiimote {
  // Controllers
inline constexpr const char* DEFAULT_DEVICE = libretro_option_wiimote_default_device;

// General and options
inline constexpr const char* HOTKEY_SIDEWAYS_TOGGLE =
    libretro_option_wiimote_hotkey_sideways_toggle;
inline constexpr const char* HOTKEY_UPRIGHT_TOGGLE = libretro_option_wiimote_hotkey_upright_toggle;

// Motion simulation
inline constexpr const char* IR_MODE = libretro_option_wiimote_ir_mode;
inline constexpr const char* IR_OFFSET = libretro_option_wiimote_ir_offset;
inline constexpr const char* IR_YAW = libretro_option_wiimote_ir_yaw;
inline constexpr const char* IR_PITCH = libretro_option_wiimote_ir_pitch;
inline constexpr const char* IR_DEADZONE = libretro_option_wiimote_ir_deadzone;
inline constexpr const char* IR_MODIFIER = libretro_option_wiimote_ir_modifier;
inline constexpr const char* SWING_MODIFIER = libretro_option_wiimote_swing_modifier;
inline constexpr const char* SWING_ANGLE = libretro_option_wiimote_swing_angle;
inline constexpr const char* IR_PASSTHROUGH = libretro_option_wiimote_ir_passthrough;
}  // namespace wiimote

// ======================================================
// RetroArch unique settings
// ======================================================
namespace retroarch_core {
inline constexpr const char* CHEATS_IMPORT = libretro_option_retroarch_core_cheats_import;
// preserve settings
inline constexpr const char* SAVE_LOAD_SETTINGS = libretro_option_retroarch_core_save_load_settings;

#if defined(HAS_OPENGL) && defined(__WEBOS__)
inline constexpr const char* SUPPORTS_BINDING_LAYOUT =
    libretro_option_retroarch_core_supports_binding_layout;
inline constexpr const char* SUPPORTS_COPY_SUB_IMAGE =
    libretro_option_retroarch_core_supports_copy_sub_image;
inline constexpr const char* SUPPORTS_GL_BASE_VERTEX =
    libretro_option_retroarch_core_supports_gl_base_vertex;
#endif

inline constexpr const char* ENABLE_DEFAULT_MOUSE_BINDINGS =
    libretro_option_retroarch_core_enable_default_mouse_bindings;
inline constexpr const char* ENABLE_LOG_POPUPS = libretro_option_retroarch_core_enable_log_popups;
}  // namespace retroarch_core

}  // namespace Options
}  // namespace Libretro
