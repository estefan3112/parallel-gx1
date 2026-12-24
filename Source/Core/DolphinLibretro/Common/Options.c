/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Common/OptionsC.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <libretro.h>
#include <retro_atomic.h>

#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/PatchManager.h"

#define CATEGORY_CORE "core"
#define CATEGORY_AUDIO "audio"
#define CATEGORY_INTERFACE "interface"
#define CATEGORY_GC "sysconf_gc"
#define CATEGORY_SYSCONF "sysconf"
#define CATEGORY_GFX_SETTINGS "graphics_settings"
#define CATEGORY_GFX_ENHANCEMENTS "graphics_enhancements"
#define CATEGORY_GFX_HACKS "graphics_hacks"
#define CATEGORY_GFX_GAMESPECIFIC "graphics_gamespecific"
#define CATEGORY_WIIMOTE "wiimote"
#define CATEGORY_RETROARCH_CORE "retroarch_core"
#define CATEGORY_PATCHES "patches"

/* V2 Categories */
static const struct retro_core_option_v2_category option_cats[] = {
      {CATEGORY_CORE, "Core", "Configure CPU emulation, timing, and core system settings."},
      {CATEGORY_AUDIO, "Audio / DSP", "Configure audio output and DSP emulation."},
      {CATEGORY_INTERFACE, "Interface", "Configure on-screen display and logging."},
      {CATEGORY_GC, "System Configuration - Gamecube", "Configure Gamecube system settings."},
      {CATEGORY_SYSCONF, "System Configuration - Wii", "Configure Wii system settings."},
      {CATEGORY_GFX_SETTINGS, "Graphics > Settings",
       "Configure rendering backend and quality settings."},
      {CATEGORY_GFX_ENHANCEMENTS, "Graphics > Enhancements",
       "Configure texture filtering and visual enhancements."},
      {CATEGORY_GFX_HACKS, "Graphics > Hacks", "Configure accuracy vs performance tradeoffs."},
      {CATEGORY_GFX_GAMESPECIFIC, "Graphics > Game Specific", "Configure game specific settings."},
      {CATEGORY_WIIMOTE, "Wiimote IR / Gyro / Swing",
       "Configure Wiimote infrared pointer, gyro and swing settings."},
      {CATEGORY_RETROARCH_CORE, "RetroArch Core",
       "Configure settings which are specific to the RetroArch core and do not exist in dolphin "
       "standlone."},
      {NULL, NULL, NULL}};

#if defined(_M_X86_64)
#define CPU_CORE_DEFAULT "1" /* CPU_CORE_JIT64 */
#define CPU_CORE_JIT_ENTRY {"1", "JIT64 (Recommended)"},
#elif defined(_M_ARM_32)
#define CPU_CORE_DEFAULT "5" /* CPU_CORE_CACHED_INTERPRETER */
#define CPU_CORE_JIT_ENTRY
/* JITARM would be { "3", "JITARM (Recommended)" } */
#elif defined(_M_ARM_64)
#define CPU_CORE_DEFAULT "4" /* CPU_CORE_JITARM64 */
#define CPU_CORE_JIT_ENTRY {"4", "JITARM64 (Recommended)"},
#else
#define CPU_CORE_DEFAULT "5" /* CPU_CORE_CACHED_INTERPRETER */
#define CPU_CORE_JIT_ENTRY
#endif

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)

/* The keys: one object each, the pointers callers pass and the table holds alike */
const char libretro_option_core_cpu_core[] = "dolphin_cpu_core";
const char libretro_option_core_cpu_clock_rate[] = "dolphin_cpu_clock_rate";
const char libretro_option_core_main_cpu_thread[] = "dolphin_main_cpu_thread";
const char libretro_option_core_main_sync_gpu[] = "dolphin_sync_gpu";
const char libretro_option_core_main_load_game_into_memory[] = "dolphin_main_load_game_into_memory";
const char libretro_option_core_fastmem[] = "dolphin_fastmem";
const char libretro_option_core_fastmem_arena[] = "dolphin_fastmem_arena";
const char libretro_option_core_main_accurate_cpu_cache[] = "dolphin_main_accurate_cpu_cache";
const char libretro_option_core_cheats_enabled[] = "dolphin_cheats_enabled";
const char libretro_option_core_gecko_code_handler[] = "dolphin_gecko_code_handler";
const char libretro_option_core_skip_gc_bios[] = "dolphin_skip_gc_bios";
const char libretro_option_core_disc_based_games_boot_to_wii_menu[] =
      "dolphin_disc_based_games_boot_to_wii_menu";
const char libretro_option_core_language[] = "dolphin_language";
const char libretro_option_core_fast_disc_speed[] = "dolphin_fast_disc_speed";
const char libretro_option_core_main_mmu[] = "dolphin_main_mmu";
const char libretro_option_audio_dsp_hle[] = "dolphin_dsp_hle";
const char libretro_option_audio_dsp_jit[] = "dolphin_dsp_jit";
const char libretro_option_main_interface_log_level[] = "dolphin_log_level";
const char libretro_option_main_interface_log_boot[] = "dolphin_log_boot_enabled";
const char libretro_option_main_interface_log_core[] = "dolphin_log_core_enabled";
const char libretro_option_main_interface_log_video[] = "dolphin_log_video_enabled";
const char libretro_option_main_interface_log_common[] = "dolphin_log_common_enabled";
const char libretro_option_main_interface_log_host_gpu[] = "dolphin_log_host_gpu_enabled";
const char libretro_option_main_interface_log_memmap[] = "dolphin_log_memmap_enabled";
const char libretro_option_main_interface_log_dspinterface[] = "dolphin_log_dspinterface_enabled";
const char libretro_option_main_interface_log_dsphle[] = "dolphin_log_dsphle_enabled";
const char libretro_option_main_interface_log_dsplle[] = "dolphin_log_dsplle_enabled";
const char libretro_option_main_interface_log_dsp_mail[] = "dolphin_log_dsp_mail_enabled";
const char libretro_option_main_bluetooth_bluetooth_passthrough[] = "dolphin_bluetooth_passthrough";
const char libretro_option_sysconf_gc_shared_memory_cards[] = "dolphin_shared_memory_cards";
const char libretro_option_sysconf_gc_sp1_device[] = "dolphin_gc_sp1";
const char libretro_option_sysconf_gc_enable_gamecube_mic[] = "dolphin_enable_gamecube_mic";
const char libretro_option_sysconf_gc_hotkey_activate_microphone[] =
      "dolphin_hotkey_activate_microphone";
const char libretro_option_sysconf_gc_gba_screens[] = "dolphin_gba_screens";
const char libretro_option_sysconf_widescreen[] = "dolphin_widescreen";
const char libretro_option_sysconf_progressive_scan[] = "dolphin_progressive_scan";
const char libretro_option_sysconf_pal60[] = "dolphin_pal60";
const char libretro_option_sysconf_sensor_bar_position[] = "dolphin_sensor_bar_position";
const char libretro_option_sysconf_enable_rumble[] = "dolphin_enable_rumble";
const char libretro_option_sysconf_wiimote_continuous_scanning[] =
      "dolphin_wiimote_continuous_scanning";
const char libretro_option_sysconf_alt_gc_ports_on_wii[] = "dolphin_alt_gc_ports_on_wii";
const char libretro_option_sysconf_wii_speak_enable[] = "dolphin_wiispeak_enable";
const char libretro_option_sysconf_wii_speak_muted[] = "dolphin_wiispeak_muted";
const char libretro_option_sysconf_wii_logi_microphone_enable[] =
      "dolphin_wii_logi_microphone_enable";
const char libretro_option_gfx_settings_renderer[] = "dolphin_renderer";
const char libretro_option_gfx_settings_widescreen_hack[] = "dolphin_widescreen_hack";
const char libretro_option_gfx_settings_aspect_ratio[] = "dolphin_aspect_ratio";
const char libretro_option_gfx_settings_crop_overscan[] = "dolphin_crop_overscan";
const char libretro_option_gfx_settings_efb_scale[] = "dolphin_efb_scale";
const char libretro_option_gfx_settings_shader_compilation_mode[] =
      "dolphin_shader_compilation_mode";
const char libretro_option_gfx_settings_wait_for_shaders[] = "dolphin_wait_for_shaders";
const char libretro_option_gfx_settings_shader_cache[] = "dolphin_shader_cache";
const char libretro_option_gfx_settings_anti_aliasing[] = "dolphin_anti_aliasing";
const char libretro_option_gfx_settings_texture_cache_accuracy[] = "dolphin_texture_cache_accuracy";
const char libretro_option_gfx_settings_gpu_texture_decoding[] = "dolphin_gpu_texture_decoding";
const char libretro_option_gfx_settings_enable_pixel_lighting[] = "dolphin_pixel_lighting";
const char libretro_option_gfx_settings_fast_depth_calculation[] = "dolphin_fast_depth_calculation";
const char libretro_option_gfx_settings_mods_enable[] = "dolphin_mods_enabled";
const char libretro_option_gfx_settings_vr_mode[] = "dolphin_vr_mode";
const char libretro_option_gfx_enhancements_max_anisotropy[] = "dolphin_max_anisotropy";
const char libretro_option_gfx_enhancements_force_texture_filtering_mode[] =
      "dolphin_force_texture_filtering_mode";
const char libretro_option_gfx_enhancements_load_custom_textures[] = "dolphin_load_custom_textures";
const char libretro_option_gfx_enhancements_cache_custom_textures[] =
      "dolphin_cache_custom_textures";
const char libretro_option_gfx_enhancements_force_true_color[] = "dolphin_force_true_color";
const char libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter[] =
      "dolphin_disable_copy_filter";
const char libretro_option_gfx_enhancements_gfx_enhance_hdr_output[] = "dolphin_enhance_hdr_output";
const char libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection[] =
      "dolphin_mipmap_detection";
const char libretro_option_gfx_hacks_efb_access_enable[] = "dolphin_efb_access_enable";
const char libretro_option_gfx_hacks_efb_access_defer_invalidation[] =
      "dolphin_efb_access_defer_invalidation";
const char libretro_option_gfx_hacks_efb_access_tile_size[] = "dolphin_efb_access_tile_size";
const char libretro_option_gfx_hacks_bbox_enabled[] = "dolphin_bbox_enabled";
const char libretro_option_gfx_hacks_force_progressive[] = "dolphin_force_progressive";
const char libretro_option_gfx_hacks_efb_to_texture[] = "dolphin_efb_to_texture";
const char libretro_option_gfx_hacks_xfb_to_texture_enable[] = "dolphin_xfb_to_texture_enable";
const char libretro_option_gfx_hacks_efb_to_vram[] = "dolphin_efb_to_vram";
const char libretro_option_gfx_hacks_defer_efb_copies[] = "dolphin_defer_efb_copies";
const char libretro_option_gfx_hacks_immediate_xfb[] = "dolphin_immediate_xfb";
const char libretro_option_gfx_hacks_skip_dupe_frames[] = "dolphin_skip_dupe_frames";
const char libretro_option_gfx_hacks_early_xfb_output[] = "dolphin_early_xfb_output";
const char libretro_option_gfx_hacks_efb_scaled_copy[] = "dolphin_efb_scaled_copy";
const char libretro_option_gfx_hacks_efb_emulate_format_changes[] =
      "dolphin_efb_emulate_format_changes";
const char libretro_option_gfx_hacks_vertex_rounding[] = "dolphin_vertex_rounding";
const char libretro_option_gfx_hacks_fast_texture_sampling[] = "dolphin_fast_texture_sampling";
const char libretro_option_gfx_hacks_no_mipmapping[] = "dolphin_no_mipmapping";
const char libretro_option_gfx_gamespecific_gfx_perf_queries_enable[] =
      "dolphin_per_queries_enable";
const char libretro_option_wiimote_default_device[] = "dolphin_wiimote_default_device";
const char libretro_option_wiimote_hotkey_sideways_toggle[] = "dolphin_hotkey_sideways_toggle";
const char libretro_option_wiimote_hotkey_upright_toggle[] = "dolphin_hotkey_upright_toggle";
const char libretro_option_wiimote_ir_mode[] = "dolphin_ir_mode";
const char libretro_option_wiimote_ir_offset[] = "dolphin_ir_offset";
const char libretro_option_wiimote_ir_yaw[] = "dolphin_ir_yaw";
const char libretro_option_wiimote_ir_pitch[] = "dolphin_ir_pitch";
const char libretro_option_wiimote_ir_deadzone[] = "dolphin_ir_deadzone";
const char libretro_option_wiimote_ir_modifier[] = "dolphin_ir_modifier";
const char libretro_option_wiimote_swing_modifier[] = "dolphin_swing_modifier";
const char libretro_option_wiimote_swing_angle[] = "dolphin_swing_angle";
const char libretro_option_wiimote_ir_passthrough[] = "dolphin_ir_passthrough";
const char libretro_option_retroarch_core_cheats_import[] = "dolphin_cheats_import";
const char libretro_option_retroarch_core_save_load_settings[] = "dolphin_save_load_settings";
const char libretro_option_retroarch_core_supports_binding_layout[] =
      "dolphin_supports_binding_layout";
const char libretro_option_retroarch_core_supports_copy_sub_image[] =
      "dolphin_supports_copy_sub_image";
const char libretro_option_retroarch_core_supports_gl_base_vertex[] =
      "dolphin_supports_gl_base_vertex";
const char libretro_option_retroarch_core_enable_default_mouse_bindings[] =
      "dolphin_default_mouse_bindings_enabled";
const char libretro_option_retroarch_core_enable_log_popups[] = "dolphin_log_popups_enabled";

static struct retro_core_option_v2_definition option_defs[] = {

      /* ========== Main.Core ========== */
      {libretro_option_core_cpu_core,
       "Core > CPU Core",
       "CPU Core",
       "Select CPU emulation method - JIT provides best performance.",
       NULL,
       CATEGORY_CORE,
       {{"0", "Interpreter (slowest)"},
        CPU_CORE_JIT_ENTRY{"5", "Cached Interpreter (slower)"},
        {NULL, NULL}},
       CPU_CORE_DEFAULT},
      {libretro_option_core_cpu_clock_rate,
       "Core > CPU Clock Rate",
       "CPU Clock Rate",
       "Adjust emulated CPU speed. Auto is 100%, or the rate a Patch Manager patch turned on "
       "needs.",
       NULL,
       CATEGORY_CORE,
       {{"auto", "Auto (Default)"},
        {"0.05", "5%"},
        {"0.10", "10%"},
        {"0.20", "20%"},
        {"0.30", "30%"},
        {"0.40", "40%"},
        {"0.50", "50%"},
        {"0.60", "60%"},
        {"0.70", "70%"},
        {"0.80", "80%"},
        {"0.90", "90%"},
        {"1.00", "100%"},
        {"1.50", "150%"},
        {"1.80", "180%"},
        {"1.90", "190%"},
        {"2.00", "200%"},
        {"2.50", "250%"},
        {"3.00", "300%"},
        {NULL, NULL}},
       "auto"},
      {libretro_option_core_main_cpu_thread,
       "Core > Dual Core Mode",
       "Dual Core Mode",
       "Enable dual-core CPU emulation. Requires core RESTART.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", "Disabled"}, {"enabled", "Enabled"}, {NULL, NULL}},
       "enabled"},
      {libretro_option_core_main_sync_gpu,
       "Core > Synchronize GPU Thread",
       "Synchronize GPU Thread",
       "Keeps the dual-core GPU thread in step with the CPU thread, which stops FIFO desyncs at "
       "some "
       "speed cost. Requires core RESTART.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", "Disabled"}, {"enabled", "Enabled"}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_main_load_game_into_memory,
       "Core > Load Whole Game Into Memory",
       "Load Whole Game Into Memory",
       "Load Whole Game Into Memory. Requires core RESTART.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", "Disabled"}, {"enabled", "Enabled"}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_fastmem,
       "Core > Fastmem",
       "Fastmem",
       "Enable fastmem optimization - which uses memory mapping for faster access.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_core_fastmem_arena,
       "Core > Fastmem Arena",
       "Fastmem Arena",
       "Enable fastmem arena - reserves 12 GiB of virtual memory for super fast access.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_core_main_accurate_cpu_cache,
       "Core > Accurate CPU cache",
       "Accurate CPU cache",
       "Enabled - fast, Disabled - guarantees correctness involving cache behaviour.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_cheats_enabled,
       "Core > Internal Cheats",
       "Internal Cheats",
       "Enable built-in cheat codes. Restart core to take effect.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_gecko_code_handler,
       "Core > Gecko Code Handler",
       "Gecko Code Handler",
       "Run the built-in Gecko code handler in the game so Gecko codes apply. When disabled, only "
       "Action Replay codes apply. Restart core to take effect.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_core_skip_gc_bios,
       "Core > Skip GameCube BIOS",
       "Skip GameCube BIOS",
       "Skip the GameCube BIOS animation/menu and start the game directly.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_core_disc_based_games_boot_to_wii_menu,
       "Core > Disc Based Games Boot to Wii Menu",
       "Disc Based Games Boot to Wii System Menu",
       "When a Wii System Menu is installed in the save location and the game is a disc based "
       "game, "
       "it will start the Wii Menu with the disc inserted in the drive instead of directly booting "
       "the game. "
       "Beware: The game region must match the Wii Menu region otherwise the game will not be "
       "recognized.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_language,
       "Core > System Language",
       "System Language",
       "Set system language.",
       NULL,
       CATEGORY_CORE,
       {{"1", "English"},             /* DISC_LANGUAGE_ENGLISH */
        {"0", "Japanese"},            /* DISC_LANGUAGE_JAPANESE */
        {"2", "German"},              /* DISC_LANGUAGE_GERMAN */
        {"3", "French"},              /* DISC_LANGUAGE_FRENCH */
        {"4", "Spanish"},             /* DISC_LANGUAGE_SPANISH */
        {"5", "Italian"},             /* DISC_LANGUAGE_ITALIAN */
        {"6", "Dutch"},               /* DISC_LANGUAGE_DUTCH */
        {"7", "Simplified Chinese"},  /* DISC_LANGUAGE_SIMPLIFIED_CHINESE */
        {"8", "Traditional Chinese"}, /* DISC_LANGUAGE_TRADITIONAL_CHINESE */
        {"9", "Korean"},              /* DISC_LANGUAGE_KOREAN */
        {NULL, NULL}},
       "1"},
      {libretro_option_core_fast_disc_speed,
       "Core > Speed Up Disc Transfer",
       "Speed Up Disc Transfer",
       "Reduce loading times.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_core_main_mmu,
       "Core > Enable MMU",
       "Enable MMU",
       "Enable emulation of the Memory Management Unit.",
       NULL,
       CATEGORY_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      /* ========== Main.Interface ========== */
      {libretro_option_main_interface_log_level,
       "Interface > Log Level",
       "Log Level",
       "Set log verbosity.",
       NULL,
       CATEGORY_INTERFACE,
       {{"1",
         "Notice"}, /* VERY important information that is NOT errors. Like startup and OSReports. */
        {"2", "Error"},   /* Critical errors */
        {"3", "Warning"}, /* Something is suspicious. */
        {"4", "Info"},    /* General information */
#if defined(_DEBUG) || defined(DEBUGFAST)
        {"5", "Debug"}, /* Detailed debugging - might make things slow */
#endif
        {NULL, NULL}},
       "4"},
      {libretro_option_main_interface_log_boot,
       "Interface > Logging > Boot",
       "Boot Logging",
       "Enable Boot log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_main_interface_log_core,
       "Interface > Logging > Core",
       "Core Logging",
       "Enable Core log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_main_interface_log_video,
       "Interface > Logging > Video",
       "Video Logging",
       "Enable Video log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_main_interface_log_common,
       "Interface > Logging > Common",
       "Common Logging",
       "Enable Common log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},

      {libretro_option_main_interface_log_host_gpu,
       "Interface > Logging > Host GPU",
       "Host GPU Logging",
       "Enable Host GPU log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_main_interface_log_memmap,
       "Interface > Logging > MemMap",
       "MemMap Logging",
       "Enable MemMap log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_main_interface_log_dspinterface,
       "Interface > Logging > DSP Interface",
       "DSP Interface Logging",
       "Enable DSP Interface log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_main_interface_log_dsphle,
       "Interface > Logging > DSP HLE",
       "DSP HLE Logging",
       "Enable DSP HLE log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_main_interface_log_dsplle,
       "Interface > Logging > DSP LLE",
       "DSP LLE Logging",
       "Enable DSP LLE log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_main_interface_log_dsp_mail,
       "Interface > Logging > DSP MAIL",
       "DSP MAIL Logging",
       "Enable DSP MAIL log messages.",
       NULL,
       CATEGORY_INTERFACE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      /* ========== Main.DSP ========== */
      {libretro_option_audio_dsp_hle,
       "Audio / DSP > DSP HLE",
       "DSP HLE",
       "Choose DSP method - HLE is faster, LLE is more accurate.",
       NULL,
       CATEGORY_AUDIO,
       {{"enabled", "HLE (Fast)"}, {"disabled", "LLE (Accurate)"}, {NULL, NULL}},
       "enabled"},
      {libretro_option_audio_dsp_jit,
       "Audio / DSP > DSP JIT",
       "DSP JIT",
       "Enable JIT for DSP LLE.",
       NULL,
       CATEGORY_AUDIO,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},

      /* ========== SYSCONF (GC) ========== */
      {libretro_option_sysconf_gc_shared_memory_cards,
       "System Configuration (GC) > Shared Memory Cards",
       "Shared Memory Cards",
       "Enabled - all games share the memory card in the User folder of the save directory. "
       "Disabled - each game has a memory card file of its own in the save directory, blank at "
       "first: saves on the shared card stay there. Restart core after changing this option.",
       NULL,
       CATEGORY_GC,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {
            libretro_option_sysconf_gc_sp1_device,
            "System Configuration (GC) > SP1 Device",
            "SP1 Device",
            "Select the device connected to the GameCube SP1 slot.",
            NULL,
            CATEGORY_GC,
            {{"255", "None"},              /* EXI_DEVICE_NONE */
             {"0", "Dummy"},               /* EXI_DEVICE_DUMMY */
             {"5", "Ethernet"},            /* EXI_DEVICE_ETHERNET */
             {"10", "Ethernet XLink"},     /* EXI_DEVICE_ETHERNET_XLINK */
             {"11", "Ethernet TapServer"}, /* EXI_DEVICE_ETHERNET_TAP_SERVER */
             {"12", "Ethernet Built-In"},  /* EXI_DEVICE_ETHERNET_BUILT_IN */
             {"14", "Ethernet IPC"},       /* EXI_DEVICE_ETHERNET_IPC */
             {"13", "Modem TapServer"},    /* EXI_DEVICE_MODEM_TAP_SERVER */
             {"6", "Baseboard"},           /* EXI_DEVICE_BASEBOARD */
             {NULL, NULL}},
            "255" /* default: None */
      },
      {libretro_option_sysconf_gc_enable_gamecube_mic,
       "System Configuration (GC) > GameCube Microphone",
       "GameCube Microphone",
       "Emulate the official GameCube microphone accessory, in memory card slot B. The frontend's "
       "microphone support has to be on. Games can wait for its button, which is the Microphone "
       "Button option. Restart core after changing this option.",
       NULL,
       CATEGORY_GC,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_sysconf_gc_gba_screens,
       "System Configuration (GC) > GBA Screens",
       "GBA Screens",
       "Show the screens of the Game Boy Advances on the controller ports (the 'Game Boy Advance' "
       "controller type) along the bottom right of the picture.",
       NULL,
       CATEGORY_GC,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_sysconf_gc_hotkey_activate_microphone,
       "System Configuration (GC) > Microphone Button",
       "Microphone Button",
       "Button to hold or press to activate the microphone input. Selecting OFF disables "
       "microphone "
       "activation.",
       NULL,
       CATEGORY_GC,
       {{MODIFIER_DISABLED_CONTROL, "Disabled"},
        {"L3", NULL},
        {"R3", NULL},
        {"L1", NULL},
        {"R1", NULL},
        {"L2", NULL},
        {"R2", NULL},
        {"A", NULL},
        {"B", NULL},
        {"X", NULL},
        {"Y", NULL},
        {"Start", NULL},
        {"Select", NULL},
        {NULL, NULL}},
       MODIFIER_DISABLED_CONTROL},

      /* ========== SYSCONF.IPL ========== */
      {libretro_option_sysconf_widescreen,
       "System Configuration > Widescreen (Wii)",
       "Widescreen (Wii)",
       "Enable widescreen for Wii.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_sysconf_progressive_scan,
       "System Configuration > Progressive Scan",
       "Progressive Scan",
       "Enable progressive scan.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_sysconf_pal60,
       "System Configuration > PAL60 Mode",
       "PAL60 Mode",
       "Enable 60Hz for PAL games.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},

      /* ========== SYSCONF.BT ========== */
      {libretro_option_sysconf_sensor_bar_position,
       "System Configuration > Sensor Bar Position",
       "Sensor Bar Position",
       "Set Wiimote sensor bar position.",
       NULL,
       CATEGORY_SYSCONF,
       {{"0", "Bottom"}, {"1", "Top"}, {NULL, NULL}},
       "0"},
      {libretro_option_sysconf_enable_rumble,
       "System Configuration > Controller Rumble",
       "Controller Rumble",
       "Enable rumble feedback.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_sysconf_wiimote_continuous_scanning,
       "System Configuration > Wiimote Continuous Scanning",
       "Wiimote Continuous Scanning",
       "Continuously scan for Wiimotes.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_sysconf_alt_gc_ports_on_wii,
       "System Configuration > Alt GC Ports (Wii)",
       "Alt GC Ports (Wii)",
       "Use ports 5-8 for GameCube controllers in Wii mode.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      /* Main.BluetoothPassthrough */
      {libretro_option_main_bluetooth_bluetooth_passthrough,
       "System Configuration > Bluetooth passthrough mode",
       "Bluetooth passthrough mode",
       "Pass all traffic directly to the host's Bluetooth adapter. Press F12 to begin the sync "
       "process.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      {libretro_option_sysconf_wii_speak_enable,
       "System Configuration > Wii Speak",
       "Wii Speak",
       "Emulate the Wii Speak microphone, which games then record from unless Wii Speak Muted is on. "
       "The frontend's microphone support has to be on. Restart when changing this option.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_sysconf_wii_speak_muted,
       "Audio > Devices > Wii Speak Muted",
       "Wii Speak Muted",
       "Mute or unmute the Wii Speak microphone.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_sysconf_wii_logi_microphone_enable,
       "System Configuration > Logitech USB Microphone",
       "Logitech USB Microphone",
       "Emulate the Logitech USB microphone. The frontend's microphone support has to be on. "
       "Restart when changing this option.",
       NULL,
       CATEGORY_SYSCONF,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      /* ========== Graphics.Settings ========== */
      {libretro_option_gfx_settings_renderer,
       "Graphics > Settings > Graphics Backend",
       "Graphics Backend",
       "Select rendering backend.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"Hardware", "Hardware"},
#if defined(_DEBUG) || defined(DEBUGFAST)
        {"Software", "Software Renderer"},
        {"Null", "Null Renderer"},
#endif
        {NULL, NULL}},
       "Hardware"},
      {libretro_option_gfx_settings_widescreen_hack,
       "Graphics > Settings > Widescreen Hack",
       "Widescreen Hack",
       "Force 16:9 rendering.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_aspect_ratio,
       "Graphics > Settings > Aspect Ratio",
       "Aspect Ratio",
       "Control how the game's image is scaled.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"0", "Auto"},           /* ~4:3 or ~16:9 (auto detected) */
        {"1", "Force Wide"},     /* ~16:9 */
        {"2", "Force Standard"}, /* ~4:3 */
        {"3", "Stretch"},
        {"4", "Custom"},         /* Forced relative custom AR */
        {"5", "Custom Stretch"}, /* Forced absolute custom AR */
        {"6", "Raw"},            /* Forced squared pixels */
        {NULL, NULL}},
       "3"},
      {libretro_option_gfx_settings_crop_overscan,
       "Graphics > Settings > Crop Overscan",
       "Crop Overscan",
       "Report standard TV output resolution to the frontend (NTSC: 480, PAL: 576). Recommended "
       "for "
       "CRT displays with SwitchRes.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_efb_scale,
       "Graphics > Settings > Internal Resolution",
       "Internal Resolution",
       "Multiply native resolution.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"1", "1x Native (640x528)"},
        {"2", "2x Native (1280x1056) for 720p"},
        {"3", "3x Native (1920x1584) for 1080p"},
        {"4", "4x Native (2560x2112) for 1440p"},
        {"5", "5x Native (3200x2640)"},
        {"6", "6x Native (3840x3168) for 4K"},
        {"7", "7x Native (4480x3696)"},
        {"8", "8x Native (5120x4224) for 5K"},
        {"9", "9x Native (5760x4752)"},
        {"10", "10x Native (6400x5280)"},
        {"11", "11x Native (7040x5808)"},
        {"12", "12x Native (7680x6336) for 8K"},
        {NULL, NULL}},
       "1"},
      {libretro_option_gfx_settings_shader_compilation_mode,
       "Graphics > Settings > Shader Compilation",
       "Shader Compilation",
       "Control shader compilation. Async (UberShaders) draws with ubershaders, built before the "
       "game starts, while each draw's own pipeline builds in the background: exact rendering "
       "without compilation stutter, at some GPU cost while new pipelines build. Synchronous "
       "builds each new pipeline when it is first drawn, stuttering.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"2", "Async (UberShaders)"},    /* SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS */
        {"0", "Synchronous"},            /* SHADER_COMPILATION_SYNCHRONOUS */
        {"3", "Async (Skip Rendering)"}, /* SHADER_COMPILATION_ASYNCHRONOUS_SKIP_RENDERING */
        {"1", "Sync (UberShaders)"},     /* SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS */
        {NULL, NULL}},
       "2"},
      {libretro_option_gfx_settings_wait_for_shaders,
       "Graphics > Settings > Wait for Shaders",
       "Wait for Shaders",
       "Precompile shaders before starting.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_shader_cache,
       "Graphics > Settings > Shader Cache",
       "Shader Cache",
       "Keep compiled shaders and pipelines on disk, in the system directory, and load them the "
       "next time. Not needed to play without stutter: for machines slow to compile shaders, "
       "where it shortens starting a game.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_anti_aliasing,
       "Graphics > Settings > Anti-Aliasing",
       "Anti-Aliasing",
       "Reduce jagged edges.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"0", "None"},
        {"1", "2x MSAA"},
        {"2", "4x MSAA"},
        {"3", "8x MSAA"},
        {"4", "2x SSAA"},
        {"5", "4x SSAA"},
        {"6", "8x SSAA"},
        {NULL, NULL}},
       "0"},
      {libretro_option_gfx_settings_texture_cache_accuracy,
       "Graphics > Settings > Texture Cache Accuracy",
       "Texture Cache Accuracy",
       "Texture cache safety level.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"128", "Fast"}, {"512", "Middle"}, {"0", "Safe"}, {NULL, NULL}},
       "128"},
      {libretro_option_gfx_settings_gpu_texture_decoding,
       "Graphics > Settings > GPU Texture Decoding",
       "GPU Texture Decoding",
       "Decode textures on the GPU instead of the CPU: the same pictures, with less CPU time and "
       "less data uploaded. Auto decodes on the GPU with Vulkan, which does it ahead of the "
       "frame's "
       "drawing, and on the CPU with the other renderers, where each decode interrupts it.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"auto", "Auto"}, {"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "auto"},
      {libretro_option_gfx_settings_enable_pixel_lighting,
       "Graphics > Settings > Pixel Lighting",
       "Pixel Lighting",
       "Enable per-pixel lighting calculations instead of per-vertex.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_fast_depth_calculation,
       "Graphics > Settings > Fast Depth Calculation",
       "Fast Depth Calculation",
       "Use faster depth calculation.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_settings_mods_enable,
       "Graphics > Settings > Enable Mods",
       "Enable Mods",
       "Loads graphic mods from User/Load/GraphicsMods.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_settings_vr_mode,
       "Graphics > Settings > VR Mode",
       "VR Mode",
       "'Stereoscopic' shows the game on a virtual screen in 3D. 'Immersive' also turns the game "
       "camera with your head. Expect odd things in immersive mode. Requires a frontend with VR "
       "support.",
       NULL,
       CATEGORY_GFX_SETTINGS,
       {{"disabled", NULL},
        {"stereo", "Stereoscopic"},
        {"immersive", "Immersive (Free Look)"},
        {NULL, NULL}},
       "disabled"},

      /* ========== Graphics.Enhancements ========== */
      {libretro_option_gfx_enhancements_force_texture_filtering_mode,
       "Graphics > Enhancements > Texture Filtering",
       "Texture Filtering",
       "Override texture filtering.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"0", "Default"},         /* TEXTURE_FILTERING_DEFAULT */
        {"1", "Nearest (Sharp)"}, /* TEXTURE_FILTERING_NEAREST */
        {"2", "Linear (Smooth)"}, /* TEXTURE_FILTERING_LINEAR */
        {NULL, NULL}},
       "0"},
      {libretro_option_gfx_enhancements_max_anisotropy,
       "Graphics > Enhancements > Anisotropic Filtering",
       "Anisotropic Filtering",
       "Improve texture quality at angles.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"0", "1x (Off)"}, /* ANISOTROPIC_FILTERING_1X */
        {"1", "2x"},       /* ANISOTROPIC_FILTERING_2X */
        {"2", "4x"},       /* ANISOTROPIC_FILTERING_4X */
        {"3", "8x"},       /* ANISOTROPIC_FILTERING_8X */
        {"4", "16x"},      /* ANISOTROPIC_FILTERING_16X */
        {NULL, NULL}},
       "0"},
      {libretro_option_gfx_enhancements_load_custom_textures,
       "Graphics > Enhancements > Load Custom Textures",
       "Load Custom Textures",
       "Load high-res texture packs.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_enhancements_cache_custom_textures,
       "Graphics > Enhancements > Prefetch Custom Textures",
       "Prefetch Custom Textures",
       "Preload custom textures.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_enhancements_force_true_color,
       "Graphics > Enhancements > Force True Color",
       "Force True Color",
       "Disable dithering and force 24-bit color output instead of 18-bit.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter,
       "Graphics > Enhancements > Disable Copy Filter",
       "Disable Copy Filter",
       "Disable the GameCube/Wii copy filter. Removes blur from some games but may reduce "
       "accuracy.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_enhancements_gfx_enhance_hdr_output,
       "Graphics > Enhancements > HDR Output",
       "HDR Output",
       "Enable High Dynamic Range output when supported by the graphics backend and display.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", "Disabled"}, {"enabled", "Enabled"}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection,
       "Graphics > Enhancements > Arbitrary Mipmap Detection",
       "Arbitrary Mipmap Detection",
       "Enable detection of arbitrary mipmaps. Improves accuracy in some games but may reduce "
       "performance.",
       NULL,
       CATEGORY_GFX_ENHANCEMENTS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      /* ========== Graphics.Hacks ========== */
      {libretro_option_gfx_hacks_efb_access_enable,
       "Graphics > Hacks > EFB Access from CPU",
       "EFB Access from CPU",
       "Allow CPU EFB access. Required for some games but slow.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_efb_access_defer_invalidation,
       "Graphics > Hacks > EFB Access Defer Invalidation",
       "EFB Access Defer Invalidation",
       "Defer EFB cache invalidation.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_efb_access_tile_size,
       "Graphics > Hacks > EFB Access Tile Size",
       "EFB Access Tile Size",
       "EFB access granularity.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"1", "1 (per-pixel, slowest/most accurate)"},
        {"4", "4"},
        {"8", "8"},
        {"16", "16"},
        {"32", "32"},
        {"64", "64 (default)"},
        {NULL, NULL}},
       "64"},
      {libretro_option_gfx_hacks_bbox_enabled,
       "Graphics > Hacks > Bounding Box",
       "Bounding Box",
       "Emulate bounding box hardware. Required for Paper Mario TTYD.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_force_progressive,
       "Graphics > Hacks > Force Progressive",
       "Force Progressive",
       "Force progressive scan.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_efb_to_texture,
       "Graphics > Hacks > Skip EFB Copy to RAM",
       "Skip EFB Copy to RAM",
       "Store EFB in texture memory.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_xfb_to_texture_enable,
       "Graphics > Hacks > Skip XFB Copy to RAM",
       "Skip XFB Copy to RAM",
       "Store XFB in texture memory.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_efb_to_vram,
       "Graphics > Hacks > Disable EFB to VRAM",
       "Disable EFB to VRAM",
       "Disable EFB VRAM copies.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_defer_efb_copies,
       "Graphics > Hacks > Defer EFB Copies",
       "Defer EFB Copies",
       "Defer EFB copies until needed.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_immediate_xfb,
       "Graphics > Hacks > Immediate XFB",
       "Immediate XFB",
       "Display XFB immediately.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_skip_dupe_frames,
       "Graphics > Hacks > Skip Duplicate Frames",
       "Skip Duplicate Frames",
       "Don't present duplicate frames.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_early_xfb_output,
       "Graphics > Hacks > Early XFB Output",
       "Early XFB Output",
       "Output XFB early.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_efb_scaled_copy,
       "Graphics > Hacks > EFB Scaled Copy",
       "EFB Scaled Copy",
       "Scale EFB copy by IR.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_gfx_hacks_efb_emulate_format_changes,
       "Graphics > Hacks > EFB Emulate Format Changes",
       "EFB Emulate Format Changes",
       "Emulate EFB format changes (needed for some effects).",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_vertex_rounding,
       "Graphics > Hacks > Vertex Rounding",
       "Vertex Rounding",
       "Round vertex positions to avoid gaps.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_gfx_hacks_fast_texture_sampling,
       "Graphics > Hacks > Fast Texture Sampling",
       "Fast Texture Sampling",
       "Use faster but less accurate texture sampling.",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
#ifdef __APPLE__
      {libretro_option_gfx_hacks_no_mipmapping,
       "Graphics > Hacks > Disable Mipmapping",
       "Disable Mipmapping",
       "Disable mipmapping (workaround for macOS drivers).",
       NULL,
       CATEGORY_GFX_HACKS,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
#endif

      /* ========== Graphics.GameSpecific ========== */
      {libretro_option_gfx_gamespecific_gfx_perf_queries_enable,
       "Graphics > Game Specific > Performance Queries",
       "Performance Queries",
       "Enable performance queries.",
       NULL,
       CATEGORY_GFX_GAMESPECIFIC,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      {libretro_option_wiimote_default_device,
       "WiiMote > Device",
       "Device",
       "Device to use on every Wii port, in place of the one set for that port. Real WiiMote plays "
       "with Wiimotes connected to this device, for example through a DolphinBar, and scans for "
       "them "
       "continuously.",
       NULL,
       CATEGORY_WIIMOTE,
       {{"frontend", "Set per port"},
        {"upright", "WiiMote (upright)"},
        {"sideways", "WiiMote (sideways)"},
        {"nunchuk", "WiiMote + Nunchuk"},
        {"classic", "WiiMote + Classic Controller"},
        {"classic_pro", "WiiMote + Classic Controller Pro"},
        {"motionplus", "WiiMote + MotionPlus"},
        {"motionplus_sideways", "WiiMote + MotionPlus (sideways)"},
        {"motionplus_nunchuk", "WiiMote + MotionPlus + Nunchuk"},
        {"motionplus_classic", "WiiMote + MotionPlus + Classic Controller"},
        {"motionplus_classic_pro", "WiiMote + MotionPlus + Classic Controller Pro"},
        {"real", "Real WiiMote"},
        {"gamecube", "GameCube Controller"},
        {NULL, NULL}},
       "frontend"},
      {libretro_option_wiimote_hotkey_sideways_toggle,
       "WiiMote Sideways > Toggle Button",
       "Sideways Toggle Button",
       "Button used to toggle sideways mode. Can be disabled.",
       NULL,
       CATEGORY_WIIMOTE,
       {{MODIFIER_DISABLED_CONTROL, "Disabled"},
        {"L3", "L3 (Default)"},
        {"R3", NULL},
        {"L1", NULL},
        {"R1", NULL},
        {"L2", NULL},
        {"R2", NULL},
        {"A", NULL},
        {"B", NULL},
        {"X", NULL},
        {"Y", NULL},
        {"Start", NULL},
        {"Select", NULL},
        {NULL, NULL}},
       "L3"},
      {libretro_option_wiimote_hotkey_upright_toggle,
       "WiiMote Upright > Toggle Button",
       "Upright Toggle Button",
       "Button used to toggle upright mode. Can be disabled.",
       NULL,
       CATEGORY_WIIMOTE,
       {{MODIFIER_DISABLED_CONTROL, "Disabled"},
        {"L3", NULL},
        {"R3", NULL},
        {"L1", NULL},
        {"R1", NULL},
        {"L2", NULL},
        {"R2", NULL},
        {"A", NULL},
        {"B", NULL},
        {"X", NULL},
        {"Y", NULL},
        {"Start", NULL},
        {"Select", NULL},
        {NULL, NULL}},
       "Disabled"},

      /* ========== Wiimote IR ========== */
      {libretro_option_wiimote_ir_mode,
       "Wiimote IR > Wiimote IR Mode",
       "Wiimote IR Mode",
       "Control method for Wiimote pointer.",
       NULL,
       CATEGORY_WIIMOTE,
       {{"0", "Right Stick controls pointer (relative)"},
        {"1", "Right Stick controls pointer (absolute)"},
        {"2", "Mouse controls pointer"},
        {NULL, NULL}},
       "1"},
      {libretro_option_wiimote_ir_offset,
       "Wiimote IR > Wiimote IR Vertical Offset",
       "Wiimote IR Vertical Offset",
       "Adjust vertical center of Wiimote pointer.",
       NULL,
       CATEGORY_WIIMOTE,
       {/* Positive offsets */
        {"10", NULL},
        {"11", NULL},
        {"12", NULL},
        {"13", NULL},
        {"14", NULL},
        {"15", NULL},
        {"16", NULL},
        {"17", NULL},
        {"18", NULL},
        {"19", NULL},
        {"20", NULL},
        {"21", NULL},
        {"22", NULL},
        {"23", NULL},
        {"24", NULL},
        {"25", NULL},
        {"26", NULL},
        {"27", NULL},
        {"28", NULL},
        {"29", NULL},
        {"30", NULL},
        {"31", NULL},
        {"32", NULL},
        {"33", NULL},
        {"34", NULL},
        {"35", NULL},
        {"36", NULL},
        {"37", NULL},
        {"38", NULL},
        {"39", NULL},
        {"40", NULL},
        {"41", NULL},
        {"42", NULL},
        {"43", NULL},
        {"44", NULL},
        {"45", NULL},
        {"46", NULL},
        {"47", NULL},
        {"48", NULL},
        {"49", NULL},
        {"50", NULL},
        /* Negative offsets */
        {"-50", NULL},
        {"-49", NULL},
        {"-48", NULL},
        {"-47", NULL},
        {"-46", NULL},
        {"-45", NULL},
        {"-44", NULL},
        {"-43", NULL},
        {"-42", NULL},
        {"-41", NULL},
        {"-40", NULL},
        {"-39", NULL},
        {"-38", NULL},
        {"-37", NULL},
        {"-36", NULL},
        {"-35", NULL},
        {"-34", NULL},
        {"-33", NULL},
        {"-32", NULL},
        {"-31", NULL},
        {"-30", NULL},
        {"-29", NULL},
        {"-28", NULL},
        {"-27", NULL},
        {"-26", NULL},
        {"-25", NULL},
        {"-24", NULL},
        {"-23", NULL},
        {"-22", NULL},
        {"-21", NULL},
        {"-20", NULL},
        {"-19", NULL},
        {"-18", NULL},
        {"-17", NULL},
        {"-16", NULL},
        {"-15", NULL},
        {"-14", NULL},
        {"-13", NULL},
        {"-12", NULL},
        {"-11", NULL},
        {"-10", NULL},
        {"-9", NULL},
        {"-8", NULL},
        {"-7", NULL},
        {"-6", NULL},
        {"-5", NULL},
        {"-4", NULL},
        {"-3", NULL},
        {"-2", NULL},
        {"-1", NULL},
        /* Zero */
        {"0", "0 (Center)"},
        /* Small positives */
        {"1", NULL},
        {"2", NULL},
        {"3", NULL},
        {"4", NULL},
        {"5", NULL},
        {"6", NULL},
        {"7", NULL},
        {"8", NULL},
        {"9", NULL},
        {NULL, NULL}},
       "0"},
      {libretro_option_wiimote_ir_yaw,
       "Wiimote IR > Wiimote IR Total Yaw",
       "Wiimote IR Total Yaw",
       "Horizontal field of view for Wiimote pointer.",
       NULL,
       CATEGORY_WIIMOTE,
       {{"15", NULL},
        {"16", NULL},
        {"17", NULL},
        {"18", NULL},
        {"19", NULL},
        {"20", NULL},
        {"21", NULL},
        {"22", NULL},
        {"23", NULL},
        {"24", NULL},
        {"25", "25 (Default)"},
        {"26", NULL},
        {"27", NULL},
        {"28", NULL},
        {"29", NULL},
        {"30", NULL},
        {"31", NULL},
        {"32", NULL},
        {"33", NULL},
        {"34", NULL},
        {"35", NULL},
        {"36", NULL},
        {"37", NULL},
        {"38", NULL},
        {"39", NULL},
        {"40", NULL},
        {"41", NULL},
        {"42", NULL},
        {"43", NULL},
        {"44", NULL},
        {"45", NULL},
        {"46", NULL},
        {"47", NULL},
        {"48", NULL},
        {"49", NULL},
        {"50", NULL},
        {"51", NULL},
        {"52", NULL},
        {"53", NULL},
        {"54", NULL},
        {"55", NULL},
        {"56", NULL},
        {"57", NULL},
        {"58", NULL},
        {"59", NULL},
        {"60", NULL},
        {"61", NULL},
        {"62", NULL},
        {"63", NULL},
        {"64", NULL},
        {"65", NULL},
        {"66", NULL},
        {"67", NULL},
        {"68", NULL},
        {"69", NULL},
        {"70", NULL},
        {"71", NULL},
        {"72", NULL},
        {"73", NULL},
        {"74", NULL},
        {"75", NULL},
        {"76", NULL},
        {"77", NULL},
        {"78", NULL},
        {"79", NULL},
        {"80", NULL},
        {"81", NULL},
        {"82", NULL},
        {"83", NULL},
        {"84", NULL},
        {"85", NULL},
        {"86", NULL},
        {"87", NULL},
        {"88", NULL},
        {"89", NULL},
        {"90", NULL},
        {"91", NULL},
        {"92", NULL},
        {"93", NULL},
        {"94", NULL},
        {"95", NULL},
        {"96", NULL},
        {"97", NULL},
        {"98", NULL},
        {"99", NULL},
        {"100", NULL},
        {"0", NULL},
        {"1", NULL},
        {"2", NULL},
        {"3", NULL},
        {"4", NULL},
        {"5", NULL},
        {"6", NULL},
        {"7", NULL},
        {"8", NULL},
        {"9", NULL},
        {"10", NULL},
        {"11", NULL},
        {"12", NULL},
        {"13", NULL},
        {"14", NULL},
        {NULL, NULL}},
       "25"},
      {libretro_option_wiimote_ir_pitch,
       "Wiimote IR > Wiimote IR Total Pitch",
       "Wiimote IR Total Pitch",
       "Vertical field of view for Wiimote pointer.",
       NULL,
       CATEGORY_WIIMOTE,
       {{"15", NULL},
        {"16", NULL},
        {"17", NULL},
        {"18", NULL},
        {"19", NULL},
        {"20", NULL},
        {"21", NULL},
        {"22", NULL},
        {"23", NULL},
        {"24", NULL},
        {"25", "25 (Default)"},
        {"26", NULL},
        {"27", NULL},
        {"28", NULL},
        {"29", NULL},
        {"30", NULL},
        {"31", NULL},
        {"32", NULL},
        {"33", NULL},
        {"34", NULL},
        {"35", NULL},
        {"36", NULL},
        {"37", NULL},
        {"38", NULL},
        {"39", NULL},
        {"40", NULL},
        {"41", NULL},
        {"42", NULL},
        {"43", NULL},
        {"44", NULL},
        {"45", NULL},
        {"46", NULL},
        {"47", NULL},
        {"48", NULL},
        {"49", NULL},
        {"50", NULL},
        {"51", NULL},
        {"52", NULL},
        {"53", NULL},
        {"54", NULL},
        {"55", NULL},
        {"56", NULL},
        {"57", NULL},
        {"58", NULL},
        {"59", NULL},
        {"60", NULL},
        {"61", NULL},
        {"62", NULL},
        {"63", NULL},
        {"64", NULL},
        {"65", NULL},
        {"66", NULL},
        {"67", NULL},
        {"68", NULL},
        {"69", NULL},
        {"70", NULL},
        {"71", NULL},
        {"72", NULL},
        {"73", NULL},
        {"74", NULL},
        {"75", NULL},
        {"76", NULL},
        {"77", NULL},
        {"78", NULL},
        {"79", NULL},
        {"80", NULL},
        {"81", NULL},
        {"82", NULL},
        {"83", NULL},
        {"84", NULL},
        {"85", NULL},
        {"86", NULL},
        {"87", NULL},
        {"88", NULL},
        {"89", NULL},
        {"90", NULL},
        {"91", NULL},
        {"92", NULL},
        {"93", NULL},
        {"94", NULL},
        {"95", NULL},
        {"96", NULL},
        {"97", NULL},
        {"98", NULL},
        {"99", NULL},
        {"100", NULL},
        {"0", NULL},
        {"1", NULL},
        {"2", NULL},
        {"3", NULL},
        {"4", NULL},
        {"5", NULL},
        {"6", NULL},
        {"7", NULL},
        {"8", NULL},
        {"9", NULL},
        {"10", NULL},
        {"11", NULL},
        {"12", NULL},
        {"13", NULL},
        {"14", NULL},
        {NULL, NULL}},
       "25"},
      {libretro_option_wiimote_ir_deadzone,
       "Wiimote IR > Wiimote IR Deadzone",
       "IR Deadzone",
       "Amount of small IR‑cursor movement to ignore (0–50%).",
       NULL,
       CATEGORY_WIIMOTE,
       {{"0", "0% (No Deadzone)"},
        {"1", NULL},
        {"2", NULL},
        {"3", NULL},
        {"4", NULL},
        {"5", NULL},
        {"6", NULL},
        {"7", NULL},
        {"8", NULL},
        {"9", NULL},
        {"10", NULL},
        {"11", NULL},
        {"12", NULL},
        {"13", NULL},
        {"14", NULL},
        {"15", NULL},
        {"16", NULL},
        {"17", NULL},
        {"18", NULL},
        {"19", NULL},
        {"20", NULL},
        {"21", NULL},
        {"22", NULL},
        {"23", NULL},
        {"24", NULL},
        {"25", NULL},
        {"26", NULL},
        {"27", NULL},
        {"28", NULL},
        {"29", NULL},
        {"30", NULL},
        {"31", NULL},
        {"32", NULL},
        {"33", NULL},
        {"34", NULL},
        {"35", NULL},
        {"36", NULL},
        {"37", NULL},
        {"38", NULL},
        {"39", NULL},
        {"40", NULL},
        {"41", NULL},
        {"42", NULL},
        {"43", NULL},
        {"44", NULL},
        {"45", NULL},
        {"46", NULL},
        {"47", NULL},
        {"48", NULL},
        {"49", NULL},
        {"50", NULL},
        {NULL, NULL}},
       "0"},
      {libretro_option_wiimote_ir_modifier,
       "WiiMote IR > Modifier Button",
       "IR Modifier Button",
       "Button used as a modifier for IR control. With no modifier selected, IR is always active "
       "with right thumbstick.",
       NULL,
       CATEGORY_WIIMOTE,
       {{MODIFIER_NO_MODIFIER, "None (Default)"},
        {"L3", NULL},
        {"R3", NULL},
        {"L1", NULL},
        {"R1", NULL},
        {"L2", NULL},
        {"R2", NULL},
        {"A", NULL},
        {"B", NULL},
        {"X", NULL},
        {"Y", NULL},
        {"Start", NULL},
        {"Select", NULL},
        {NULL, NULL}},
       MODIFIER_NO_MODIFIER},
      {libretro_option_wiimote_swing_modifier,
       "WiiMote Swing > Modifier Button",
       "Swing Modifier Button",
       "Button to hold while using right thumbstick to activate swing. OFF turns off swing. "
       "Selecting none will allow free use of right thumb stick to swing (It will automatically "
       "filter out L3).",
       NULL,
       CATEGORY_WIIMOTE,
       {{MODIFIER_DISABLED_CONTROL, "Disabled"},
        {MODIFIER_NO_MODIFIER, "None"},
        {"L3", NULL},
        {"R3", NULL},
        {"L1", NULL},
        {"R1", NULL},
        {"L2", NULL},
        {"R2", NULL},
        {"A", NULL},
        {"B", NULL},
        {"X", NULL},
        {"Y", NULL},
        {"Start", NULL},
        {"Select", NULL},
        {NULL, NULL}},
       MODIFIER_DISABLED_CONTROL},
      {libretro_option_wiimote_swing_angle,
       "Wiimote Swing > Angle",
       "Swing Angle",
       "Rotation applied at the extremities of a swing (1-180°).",
       NULL,
       CATEGORY_WIIMOTE,
       {{"1", NULL},
        {"5", NULL},
        {"10", NULL},
        {"15", NULL},
        {"20", NULL},
        {"25", NULL},
        {"30", NULL},
        {"35", NULL},
        {"40", NULL},
        {"45", NULL},
        {"50", NULL},
        {"55", NULL},
        {"60", NULL},
        {"65", NULL},
        {"70", NULL},
        {"75", NULL},
        {"80", NULL},
        {"85", NULL},
        {"90", "90° (Default)"},
        {"100", NULL},
        {"110", NULL},
        {"120", NULL},
        {"130", NULL},
        {"140", NULL},
        {"150", NULL},
        {"160", NULL},
        {"170", NULL},
        {"180", NULL},
        {NULL, NULL}},
       "90"},

      /* ========== RA only ========== */
      {libretro_option_retroarch_core_cheats_import,
       "RetroArch Core > Automatically Import Cheats into RetroArch",
       "Automatically Import Cheats into RetroArch",
       "Import dolphin ini files into RetroArch. Restart core to take effect.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_retroarch_core_save_load_settings,
       "RetroArch core > Load & Prevent Save Settings",
       "Load & Prevent Save Settings",
       "Choose whether to load core settings from GCPad.ini/WiimoteNew.ini and also prevent saving "
       "to them. Core options may no longer be reflected correctly in RetroArch interface. Editing "
       "ini files incorrectly will likely crash the emulator.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_wiimote_ir_passthrough,
       "Wiimote IR > Wiimote IR Passthrough",
       "Wiimote IR Passthrough",
       "Take the Wiimote camera's view of the sensor bar straight from the frontend, instead of "
       "deriving it from a cursor position. The frontend supplies up to four IR objects on pointer "
       "indices 1-4; Wiimote IR Mode, Total Yaw, Total Pitch and Vertical Offset are all bypassed. "
       "For frontends that know the real geometry (a VR room, a tracked light gun) this is exact, "
       "and it carries roll and distance, which a cursor cannot. Leave off for a mouse or a "
       "gamepad.",
       NULL,
       CATEGORY_WIIMOTE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

#if defined(HAS_OPENGL) && defined(__WEBOS__)
      {libretro_option_retroarch_core_supports_binding_layout,
       "RetroArch core > Supports Binding Layout",
       "GLES > Supports Binding Layout",
       "Enable explicit shader binding layout support. Setting applies only for GLES 3.2 contexts.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_retroarch_core_supports_copy_sub_image,
       "RetroArch core > Supports CopySubImage",
       "GLES > Supports CopySubImage",
       "Enable fast GPU sub-image copy operations. Setting applies only for GLES 3.2 contexts.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
      {libretro_option_retroarch_core_supports_gl_base_vertex,
       "RetroArch core > Supports glDrawElementsBaseVertex",
       "GLES > Supports glDrawElementsBaseVertex",
       "Enable support for glDrawElementsBaseVertex. Setting applies only for GLES 3.2 contexts.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},
#endif /* HAS_OPENGL/__WEBOS__ */
      {libretro_option_retroarch_core_enable_default_mouse_bindings,
       "RetroArch core > Enable Default Mouse Bindings",
       "Enable Default Mouse Bindings",
       "Enable default Mouse Bindings, disable for more control on bindings.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "enabled"},
      {libretro_option_retroarch_core_enable_log_popups,
       "Interface > Logging > Popups",
       "Popup Logging",
       "Enable Popup log messages.",
       NULL,
       CATEGORY_RETROARCH_CORE,
       {{"disabled", NULL}, {"enabled", NULL}, {NULL, NULL}},
       "disabled"},

      {NULL, NULL, NULL, NULL, NULL, NULL, {{0}}, NULL}};

void libretro_options_init(void)
{
   libretro_options_set_variables();
   libretro_options_register_cache();
   libretro_options_check_for_updated_variables();
}

void libretro_options_set_variables(void)
{
   unsigned version = 0;

   struct retro_core_options_v2 options_us = {(struct retro_core_option_v2_category *)option_cats,
                                              option_defs};

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version))
      version = 0;

   if (version >= 2)
   {
      libretro_environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &options_us);
   }
   else
   {
      size_t i, j;
      size_t option_index = 0;
      size_t num_options = 0;
      struct retro_core_option_definition *option_v1_defs_us = NULL;
      struct retro_variable *variables = NULL;
      char **values_buf = NULL;

      /* Determine total number of options */
      while (true)
      {
         if (option_defs[num_options].key)
            num_options++;
         else
            break;
      }

      if (version >= 1)
      {
         /* Allocate US array */
         option_v1_defs_us = (struct retro_core_option_definition *)calloc(
               num_options + 1, sizeof(struct retro_core_option_definition));

         /* Copy parameters from option_defs array */
         for (i = 0; i < num_options; i++)
         {
            struct retro_core_option_v2_definition *option_def_us = &option_defs[i];
            struct retro_core_option_value *option_values = option_def_us->values;
            struct retro_core_option_definition *option_v1_def_us = &option_v1_defs_us[i];
            struct retro_core_option_value *option_v1_values = option_v1_def_us->values;

            option_v1_def_us->key = option_def_us->key;
            option_v1_def_us->desc = option_def_us->desc;
            option_v1_def_us->info = option_def_us->info;
            option_v1_def_us->default_value = option_def_us->default_value;

            /* Values must be copied individually... */
            while (option_values->value)
            {
               option_v1_values->value = option_values->value;
               option_v1_values->label = option_values->label;

               option_values++;
               option_v1_values++;
            }
         }

         libretro_environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS, option_v1_defs_us);
      }
      else
      {
         /* Allocate arrays */
         variables =
               (struct retro_variable *)calloc(num_options + 1, sizeof(struct retro_variable));
         values_buf = (char **)calloc(num_options, sizeof(char *));

         if (!variables || !values_buf)
            goto error;

         /* Copy parameters from option_defs array */
         for (i = 0; i < num_options; i++)
         {
            const char *key = option_defs[i].key;
            const char *desc = option_defs[i].desc;
            const char *default_value = option_defs[i].default_value;
            struct retro_core_option_value *values = option_defs[i].values;
            size_t buf_len = 3;
            size_t default_index = 0;

            values_buf[i] = NULL;

            if (desc)
            {
               size_t num_values = 0;

               /* Determine number of values */
               while (true)
               {
                  if (values[num_values].value)
                  {
                     /* Check if this is the default value */
                     if (default_value)
                        if (strcmp(values[num_values].value, default_value) == 0)
                           default_index = num_values;

                     buf_len += strlen(values[num_values].value);
                     num_values++;
                  }
                  else
                     break;
               }

               /* Build values string */
               if (num_values > 0)
               {
                  buf_len += num_values - 1;
                  buf_len += strlen(desc);

                  values_buf[i] = (char *)calloc(buf_len, sizeof(char));
                  if (!values_buf[i])
                     goto error;

                  strcpy(values_buf[i], desc);
                  strcat(values_buf[i], "; ");

                  /* Default value goes first */
                  strcat(values_buf[i], values[default_index].value);

                  /* Add remaining values */
                  for (j = 0; j < num_values; j++)
                  {
                     if (j != default_index)
                     {
                        strcat(values_buf[i], "|");
                        strcat(values_buf[i], values[j].value);
                     }
                  }
               }
            }

            variables[option_index].key = key;
            variables[option_index].value = values_buf[i];
            option_index++;
         }

         /* Set variables */
         libretro_environ_cb(RETRO_ENVIRONMENT_SET_VARIABLES, variables);
      }

   error:
      /* Clean up */

      if (option_v1_defs_us)
      {
         free(option_v1_defs_us);
         option_v1_defs_us = NULL;
      }

      if (values_buf)
      {
         for (i = 0; i < num_options; i++)
         {
            if (values_buf[i])
            {
               free(values_buf[i]);
               values_buf[i] = NULL;
            }
         }

         free(values_buf);
         values_buf = NULL;
      }

      if (variables)
      {
         free(variables);
         variables = NULL;
      }
   }
}

/* One entry per option definition, in its order, and those entries'
 * indices sorted by key: a lookup is a binary search over the keys,
 * never a string made for it. */
enum
{
   OPTION_COUNT = sizeof(option_defs) / sizeof(option_defs[0]) - 1
};

/* The longest an option's value is kept: every value the core lists is far shorter */
#define CACHED_OPTION_RAW_SIZE 64

typedef struct cached_option
{
   char raw[CACHED_OPTION_RAW_SIZE];
   long int_value;
   double double_value;
   bool bool_value;
   bool has_int;
   bool has_double;
   bool has_bool;
} cached_option_t;

static cached_option_t s_cache[OPTION_COUNT];
static bool s_dirty[OPTION_COUNT];
static unsigned s_sorted[OPTION_COUNT];

static int CompareKeys(const void *a, const void *b)
{
   return strcmp(option_defs[*(const unsigned *)a].key, option_defs[*(const unsigned *)b].key);
}

/* The index of the option named key, or -1. */
/* The keys are one object each (inline constexpr in Options.h), the
 * pointers callers pass and option_defs hold alike: a key's index is found
 * by its address, in a slot the binary search fills. A slot is checked
 * against option_defs before it is trusted, so a racing writer can only
 * cost a search. */
enum
{
   KEY_SLOTS = 256
};
static retro_atomic_int_t s_key_slots[KEY_SLOTS]; /* index + 1, 0 for none */

static unsigned KeySlot(const char *key)
{
   const uintptr_t a = (uintptr_t)key;
   return (unsigned)((a ^ (a >> 7) ^ (a >> 15)) & (KEY_SLOTS - 1));
}

static int Search(const char *key);

static int Find(const char *key)
{
   const unsigned slot = KeySlot(key);
   const int known = retro_atomic_load_acquire_int(&s_key_slots[slot]) - 1;
   int i;
   if (known >= 0 && known < (int)OPTION_COUNT && option_defs[known].key == key)
      return known;
   i = Search(key);
   if (i >= 0)
      retro_atomic_store_release_int(&s_key_slots[slot], i + 1);
   return i;
}

static int Search(const char *key)
{
   unsigned lo = 0;
   unsigned hi = OPTION_COUNT;

   while (lo < hi)
   {
      const unsigned mid = (lo + hi) / 2;
      const int cmp = strcmp(key, option_defs[s_sorted[mid]].key);
      if (!cmp)
         return (int)s_sorted[mid];
      if (cmp < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return -1;
}

static void ParseValue(cached_option_t *entry, const char *value)
{
   char *end = NULL;

   strlcpy(entry->raw, value, sizeof(entry->raw));

   entry->int_value = strtol(value, &end, 10);
   entry->has_int = (end && *end == '\0');

   entry->double_value = strtod(value, &end);
   entry->has_double = (end && *end == '\0');

   entry->bool_value = false;
   entry->has_bool = false;
   if (!strcmp(value, "enabled"))
   {
      entry->bool_value = true;
      entry->has_bool = true;
   }
   else if (!strcmp(value, "disabled"))
   {
      entry->has_bool = true;
   }
}

/* The options with the loaded game's patches behind them, and the categories with
 * theirs: made when the game loads, kept until the next one or deinit. */
static struct retro_core_option_v2_definition *s_patch_defs;
static struct retro_core_option_v2_category
      s_patch_cats[sizeof(option_cats) / sizeof(option_cats[0]) + 1];

void libretro_options_set_patch_options(const struct patch_manager_game *game)
{
   const size_t num_cats = sizeof(option_cats) / sizeof(option_cats[0]) - 1;
   struct retro_core_options_v2 options;
   unsigned version = 0;
   unsigned num_defs = 0;
   unsigned num_values = 0;
   unsigned i;

   if (!game || !game->num_patches || !libretro_environ_cb ||
       !libretro_environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) || version < 2)
   {
      return;
   }

   libretro_options_free_patch_options();
   s_patch_defs = (struct retro_core_option_v2_definition *)(malloc(
         (OPTION_COUNT + game->num_patches + 1) * sizeof(*s_patch_defs)));
   if (!s_patch_defs)
      return;
   memcpy(s_patch_defs, option_defs, OPTION_COUNT * sizeof(*s_patch_defs));
   for (i = 0; i < game->num_patches; i++)
   {
      const patch_manager_patch_t *const patch = &game->patches[i];
      struct retro_core_option_v2_definition *def = &s_patch_defs[OPTION_COUNT + num_defs];

      /* another value of the option before it */
      if (i && !strcmp(patch->key, game->patches[i - 1].key))
      {
         def--;
         if (num_values + 1 < RETRO_NUM_CORE_OPTION_VALUES_MAX)
         {
            def->values[num_values].value = patch->value;
            def->values[num_values].label = patch->value_label;
            num_values++;
         }
         continue;
      }
      memset(def, 0, sizeof(*def));
      def->key = patch->key;
      def->desc = patch->label;
      def->info = patch->info;
      def->category_key = CATEGORY_PATCHES;
      def->values[0].value = "disabled";
      def->values[1].value = patch->value ? patch->value : "enabled";
      def->values[1].label = patch->value_label;
      def->default_value = "disabled";
      num_values = 2;
      num_defs++;
   }
   memset(&s_patch_defs[OPTION_COUNT + num_defs], 0, sizeof(*s_patch_defs));

   memcpy(s_patch_cats, option_cats, num_cats * sizeof(*s_patch_cats));
   s_patch_cats[num_cats].key = CATEGORY_PATCHES;
   s_patch_cats[num_cats].desc = "Patch Manager";
   s_patch_cats[num_cats].info = "Built-in enhancement patches for the loaded game.";
   memset(&s_patch_cats[num_cats + 1], 0, sizeof(*s_patch_cats));

   options.categories = s_patch_cats;
   options.definitions = s_patch_defs;
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &options);
   libretro_options_register_cache();
}

void libretro_options_free_patch_options(void)
{
   free(s_patch_defs);
   s_patch_defs = NULL;
}

void libretro_options_register_cache(void)
{
   unsigned i;

   for (i = 0; i < OPTION_COUNT; i++)
   {
      const char *value = option_defs[i].default_value;
      struct retro_variable var;
      var.key = option_defs[i].key;
      var.value = NULL;

      if (libretro_environ_cb && libretro_environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
          var.value)
         value = var.value;

      ParseValue(&s_cache[i], value);
      s_dirty[i] = false;
      s_sorted[i] = i;
   }
   qsort(s_sorted, OPTION_COUNT, sizeof(s_sorted[0]), CompareKeys);
}

void libretro_options_check_for_updated_variables(void)
{
   bool updated = false;
   unsigned i;

   if (libretro_environ_cb)
      libretro_environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated);

   if (!updated)
      return;

   for (i = 0; i < OPTION_COUNT; i++)
   {
      struct retro_variable var;
      var.key = option_defs[i].key;
      var.value = NULL;

      if (libretro_environ_cb && libretro_environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
          var.value)
      {
         ParseValue(&s_cache[i], var.value);
         s_dirty[i] = true;
      }
   }
}

bool libretro_options_is_updated(const char *key)
{
   const int i = Find(key);

   if (i < 0 || !s_dirty[i])
      return false;
   s_dirty[i] = false; /* consumed */
   return true;
}

bool libretro_options_get_cached_bool(const char *key, bool def)
{
   const int i = Find(key);
   return (i < 0 || !s_cache[i].has_bool) ? def : s_cache[i].bool_value;
}

int libretro_options_get_cached_int(const char *key, int def)
{
   const int i = Find(key);
   return (i < 0 || !s_cache[i].has_int) ? def : (int)s_cache[i].int_value;
}

double libretro_options_get_cached_double(const char *key, double def)
{
   const int i = Find(key);
   return (i < 0 || !s_cache[i].has_double) ? def : s_cache[i].double_value;
}

/* The value itself, without a copy: good until the frontend next changes the option. */
const char *libretro_options_get_cached_string(const char *key, const char *def)
{
   const int i = Find(key);
   return (i < 0) ? def : s_cache[i].raw;
}

bool libretro_options_get_variable(const char *key, const char **out_value)
{
   struct retro_variable var;
   var.key = key;
   var.value = NULL;
   if (libretro_environ_cb && libretro_environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
       var.value)
   {
      *out_value = var.value;
      return true;
   }
   return false;
}

bool libretro_options_get_bool(const char *key, bool def)
{
   const char *val = NULL;
   if (libretro_options_get_variable(key, &val))
   {
      if (!strcmp(val, "enabled") || !strcmp(val, "true") || !strcmp(val, "1"))
         return true;
      if (!strcmp(val, "disabled") || !strcmp(val, "false") || !strcmp(val, "0"))
         return false;
   }
   return def;
}

int libretro_options_get_int(const char *key, int def)
{
   const char *val = NULL;
   if (libretro_options_get_variable(key, &val))
   {
      char *end = NULL;
      const long parsed = strtol(val, &end, 10);
      if (end != val)
         return (int)parsed;
   }
   return def;
}

double libretro_options_get_double(const char *key, double def)
{
   const char *val = NULL;
   if (libretro_options_get_variable(key, &val))
   {
      char *end = NULL;
      const double parsed = strtod(val, &end);
      if (end != val)
         return parsed;
   }
   return def;
}

/* The frontend's value itself, without a copy: good until the next one is asked for. */
const char *libretro_options_get_string(const char *key, const char *def)
{
   const char *val = NULL;
   if (libretro_options_get_variable(key, &val))
      return val;
   return def;
}
