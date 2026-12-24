/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_OPTIONS_C_H
#define DOLPHIN_LIBRETRO_OPTIONS_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define MODIFIER_DISABLED_CONTROL "Disabled"
#define MODIFIER_NO_MODIFIER "None"

struct patch_manager_game;

/* The core's options and the frontend's values for them. An option is named by its key object
 * below, not only its text: a lookup by one of these finds its option by address. */

void libretro_options_init(void);
/* Tells the frontend about the options */
void libretro_options_set_variables(void);
/* The options with the loaded game's patches behind them, kept until the next game */
void libretro_options_set_patch_options(const struct patch_manager_game *game);
void libretro_options_free_patch_options(void);
/* Reads every option's value from the frontend */
void libretro_options_register_cache(void);
/* Reads them again when the frontend says they changed, marking them updated */
void libretro_options_check_for_updated_variables(void);
/* Whether the option changed since the last check; true only once per change */
bool libretro_options_is_updated(const char *key);

/* The option's value as last read, or def when it has no such value. The text is good until
 * the frontend next changes the option. */
bool libretro_options_get_cached_bool(const char *key, bool def);
int libretro_options_get_cached_int(const char *key, int def);
double libretro_options_get_cached_double(const char *key, double def);
const char *libretro_options_get_cached_string(const char *key, const char *def);

/* The frontend's value asked for now, or def; the text is good until the next one is asked for */
bool libretro_options_get_variable(const char *key, const char **out_value);
bool libretro_options_get_bool(const char *key, bool def);
int libretro_options_get_int(const char *key, int def);
double libretro_options_get_double(const char *key, double def);
const char *libretro_options_get_string(const char *key, const char *def);

/* The keys */
extern const char libretro_option_core_cpu_core[];
extern const char libretro_option_core_cpu_clock_rate[];
extern const char libretro_option_core_main_cpu_thread[];
extern const char libretro_option_core_main_sync_gpu[];
extern const char libretro_option_core_main_load_game_into_memory[];
extern const char libretro_option_core_fastmem[];
extern const char libretro_option_core_fastmem_arena[];
extern const char libretro_option_core_main_accurate_cpu_cache[];
extern const char libretro_option_core_cheats_enabled[];
extern const char libretro_option_core_gecko_code_handler[];
extern const char libretro_option_core_skip_gc_bios[];
extern const char libretro_option_core_disc_based_games_boot_to_wii_menu[];
extern const char libretro_option_core_language[];
extern const char libretro_option_core_fast_disc_speed[];
extern const char libretro_option_core_main_mmu[];
extern const char libretro_option_audio_dsp_hle[];
extern const char libretro_option_audio_dsp_jit[];
extern const char libretro_option_main_interface_log_level[];
extern const char libretro_option_main_interface_log_boot[];
extern const char libretro_option_main_interface_log_core[];
extern const char libretro_option_main_interface_log_video[];
extern const char libretro_option_main_interface_log_common[];
extern const char libretro_option_main_interface_log_host_gpu[];
extern const char libretro_option_main_interface_log_memmap[];
extern const char libretro_option_main_interface_log_dspinterface[];
extern const char libretro_option_main_interface_log_dsphle[];
extern const char libretro_option_main_interface_log_dsplle[];
extern const char libretro_option_main_interface_log_dsp_mail[];
extern const char libretro_option_main_bluetooth_bluetooth_passthrough[];
extern const char libretro_option_sysconf_gc_shared_memory_cards[];
extern const char libretro_option_sysconf_gc_sp1_device[];
extern const char libretro_option_sysconf_gc_enable_gamecube_mic[];
extern const char libretro_option_sysconf_gc_hotkey_activate_microphone[];
extern const char libretro_option_sysconf_gc_gba_screens[];
extern const char libretro_option_sysconf_widescreen[];
extern const char libretro_option_sysconf_progressive_scan[];
extern const char libretro_option_sysconf_pal60[];
extern const char libretro_option_sysconf_sensor_bar_position[];
extern const char libretro_option_sysconf_enable_rumble[];
extern const char libretro_option_sysconf_wiimote_continuous_scanning[];
extern const char libretro_option_sysconf_alt_gc_ports_on_wii[];
extern const char libretro_option_sysconf_wii_speak_enable[];
extern const char libretro_option_sysconf_wii_speak_muted[];
extern const char libretro_option_sysconf_wii_logi_microphone_enable[];
extern const char libretro_option_gfx_settings_renderer[];
extern const char libretro_option_gfx_settings_widescreen_hack[];
extern const char libretro_option_gfx_settings_aspect_ratio[];
extern const char libretro_option_gfx_settings_crop_overscan[];
extern const char libretro_option_gfx_settings_efb_scale[];
extern const char libretro_option_gfx_settings_shader_compilation_mode[];
extern const char libretro_option_gfx_settings_wait_for_shaders[];
extern const char libretro_option_gfx_settings_shader_cache[];
extern const char libretro_option_gfx_settings_anti_aliasing[];
extern const char libretro_option_gfx_settings_texture_cache_accuracy[];
extern const char libretro_option_gfx_settings_gpu_texture_decoding[];
extern const char libretro_option_gfx_settings_enable_pixel_lighting[];
extern const char libretro_option_gfx_settings_fast_depth_calculation[];
extern const char libretro_option_gfx_settings_mods_enable[];
extern const char libretro_option_gfx_settings_vr_mode[];
extern const char libretro_option_gfx_enhancements_max_anisotropy[];
extern const char libretro_option_gfx_enhancements_force_texture_filtering_mode[];
extern const char libretro_option_gfx_enhancements_load_custom_textures[];
extern const char libretro_option_gfx_enhancements_cache_custom_textures[];
extern const char libretro_option_gfx_enhancements_force_true_color[];
extern const char libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter[];
extern const char libretro_option_gfx_enhancements_gfx_enhance_hdr_output[];
extern const char libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection[];
extern const char libretro_option_gfx_hacks_efb_access_enable[];
extern const char libretro_option_gfx_hacks_efb_access_defer_invalidation[];
extern const char libretro_option_gfx_hacks_efb_access_tile_size[];
extern const char libretro_option_gfx_hacks_bbox_enabled[];
extern const char libretro_option_gfx_hacks_force_progressive[];
extern const char libretro_option_gfx_hacks_efb_to_texture[];
extern const char libretro_option_gfx_hacks_xfb_to_texture_enable[];
extern const char libretro_option_gfx_hacks_efb_to_vram[];
extern const char libretro_option_gfx_hacks_defer_efb_copies[];
extern const char libretro_option_gfx_hacks_immediate_xfb[];
extern const char libretro_option_gfx_hacks_skip_dupe_frames[];
extern const char libretro_option_gfx_hacks_early_xfb_output[];
extern const char libretro_option_gfx_hacks_efb_scaled_copy[];
extern const char libretro_option_gfx_hacks_efb_emulate_format_changes[];
extern const char libretro_option_gfx_hacks_vertex_rounding[];
extern const char libretro_option_gfx_hacks_fast_texture_sampling[];
extern const char libretro_option_gfx_hacks_no_mipmapping[];
extern const char libretro_option_gfx_gamespecific_gfx_perf_queries_enable[];
extern const char libretro_option_wiimote_default_device[];
extern const char libretro_option_wiimote_hotkey_sideways_toggle[];
extern const char libretro_option_wiimote_hotkey_upright_toggle[];
extern const char libretro_option_wiimote_ir_mode[];
extern const char libretro_option_wiimote_ir_offset[];
extern const char libretro_option_wiimote_ir_yaw[];
extern const char libretro_option_wiimote_ir_pitch[];
extern const char libretro_option_wiimote_ir_deadzone[];
extern const char libretro_option_wiimote_ir_modifier[];
extern const char libretro_option_wiimote_swing_modifier[];
extern const char libretro_option_wiimote_swing_angle[];
extern const char libretro_option_wiimote_ir_passthrough[];
extern const char libretro_option_retroarch_core_cheats_import[];
extern const char libretro_option_retroarch_core_save_load_settings[];
extern const char libretro_option_retroarch_core_supports_binding_layout[];
extern const char libretro_option_retroarch_core_supports_copy_sub_image[];
extern const char libretro_option_retroarch_core_supports_gl_base_vertex[];
extern const char libretro_option_retroarch_core_enable_default_mouse_bindings[];
extern const char libretro_option_retroarch_core_enable_log_popups[];

RETRO_END_DECLS

#endif
