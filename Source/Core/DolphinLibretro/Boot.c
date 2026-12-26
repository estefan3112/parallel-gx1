/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <libretro.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <vfs/vfs_hybrid.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/PathList.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"
#include "Common/Version.h"
#include "Core/Boot/BootParameters.h"
#include "Core/BootManager.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/HSP/HSP_Device.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/SystemC.h"
#include "Core/WiiNand.h"
#include "DiscIO/Enums.h"
#include "DiscIO/Volume.h"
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
#include "DolphinLibretro/VideoContexts/ContextStatus.h"
#include "UICommon/UICommon.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

/* The core's folder in the system directory: Sys, the shader cache, the Game Boy Player's disc,
 * and User when the frontend has no save directory */
#define SYSTEM_SUBDIR "parallel-gx1"

/* The Game Boy Player, for the game being loaded */
static struct
{
   bool is_active;
   /* The ROM was loaded on its own, the startup disc found in the system directory */
   bool is_direct;
   /* Its ROM, "" for none */
   char rom[PATH_MAX_LENGTH];
} s_gbp;

/* The frontend's directories for the game, "" where it has none, and what the core makes of
 * them; the frontend's thread's, while a game loads */
static struct
{
   char system[PATH_MAX_LENGTH];
   char save[PATH_MAX_LENGTH];
   /* the GBA's, which save is taken from for the Game Boy Player */
   char gba_save[PATH_MAX_LENGTH];
   char user[PATH_MAX_LENGTH];
   char sys[PATH_MAX_LENGTH];
   char scratch[PATH_MAX_LENGTH];
} s_dirs;

/* ---- Paths */

static bool is_separator(char c)
{
   return c == '/' || c == '\\';
}

/* The length of the path without its last component, either separator taken and trailing ones
 * ignored: 0 when it has no parent. */
static size_t path_parent(const char *path, size_t length)
{
   while (length && is_separator(path[length - 1]))
      length--;
   while (length && !is_separator(path[length - 1]))
      length--;
   return length ? length - 1 : 0;
}

/* The path's last component, trailing separators ignored: lent from the path, last_length
 * characters long. */
static const char *path_last(const char *path, size_t length, size_t *last_length)
{
   size_t start;
   while (length && is_separator(path[length - 1]))
      length--;
   start = length;
   while (start && !is_separator(path[start - 1]))
      start--;
   *last_length = length - start;
   return path + start;
}

/* A content's path in its parts: its folder ends after its last '/' (or '\\' or ':' on Windows,
 * for a path like "C:x.iso"), its name runs from there to its last '.' after it, and its extension
 * is the rest. */
typedef struct content_path
{
   size_t folder_end;
   size_t name_end;
   size_t length;
} content_path_t;

static content_path_t split_content_path(const char *path)
{
   content_path_t parts;
   size_t i;
   parts.length     = strlen(path);
   parts.folder_end = parts.length;
   parts.name_end   = parts.length;
   while (parts.folder_end && path[parts.folder_end - 1] != '/'
#ifdef _WIN32
         && path[parts.folder_end - 1] != '\\' && path[parts.folder_end - 1] != ':'
#endif
   )
      parts.folder_end--;
   for (i = parts.length; i > parts.folder_end; i--)
   {
      if (path[i - 1] == '.')
      {
         parts.name_end = i - 1;
         break;
      }
   }
   return parts;
}

static void frontend_directory(unsigned command, char *out)
{
   const char *path = NULL;
   if (!libretro_environ_cb(command, (void*)&path) || !path)
      path = "";
   strlcpy(out, path, PATH_MAX_LENGTH);
}

/* base, then what follows it, into out */
static void join(char *out, const char *base, const char *rest)
{
   strlcpy(out, base, PATH_MAX_LENGTH);
   strlcat(out, rest, PATH_MAX_LENGTH);
}

/* ---- The Game Boy Player */

/* A Game Boy, Game Boy Color or Game Boy Advance ROM, by its extension */
static bool is_game_boy_rom(const char *path)
{
   const char *const extension = path_get_extension(path);
   return string_is_equal_noncase(extension, "gba") || string_is_equal_noncase(extension, "gbc")
         || string_is_equal_noncase(extension, "gb");
}

/* The startup disc: GBPlayer.<a disc image's extension> in the core's folder of the system
 * directory */
static bool find_gbp_disc(char *out, size_t size)
{
   static const char *const extensions[] = {
      "rvz", "iso", "gcm", "ciso", "gcz", "wia", "tgc"
   };
   size_t i, length;

   frontend_directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, s_dirs.system);
   if (!s_dirs.system[0])
      return false;
   fill_pathname_join_special(s_dirs.scratch, s_dirs.system, SYSTEM_SUBDIR,
         sizeof(s_dirs.scratch));
   length = fill_pathname_join_special(out, s_dirs.scratch, "GBPlayer.", size);
   for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]) && length < size; i++)
   {
      strlcpy(out + length, extensions[i], size - length);
      if (path_is_valid(out))
         return true;
   }
   return false;
}

/* The GameCube save directory the frontend would have given with the GBA's content and core
 * sorting undone, disc the game's path or NULL for none, into s_dirs.save: with those sorting
 * options on, the user would otherwise have a User directory with GameCube saves where the GBA
 * ROM's are. The GBA's own directory when that would not fit. */
static void rebuild_gbp_save_dir(const char *disc)
{
   const char *const base     = s_dirs.gba_save;
   const char *const rom      = s_gbp.rom;
   const char *rom_folder     = "";
   const char *disc_folder    = "";
   size_t base_length         = strlen(base);
   size_t rom_folder_length   = 0;
   size_t disc_folder_length  = 0;
   bool is_sorted_by_core     = false;
   bool is_sorted_by_content  = false;
   struct retro_system_info info;
   const char *last;
   size_t last_length;
   int length;

   if (rom[0])
      rom_folder = path_last(rom, path_parent(rom, strlen(rom)), &rom_folder_length);
   retro_get_system_info(&info);

   if (base_length)
   {
      last              = path_last(base, base_length, &last_length);
      is_sorted_by_core = common_string_case_equals(last, last_length, info.library_name,
            strlen(info.library_name));
   }
   if (is_sorted_by_core)
      base_length = path_parent(base, base_length);

   if (rom_folder_length && base_length)
   {
      last                 = path_last(base, base_length, &last_length);
      is_sorted_by_content =
            common_string_case_equals(last, last_length, rom_folder, rom_folder_length);
   }
   if (is_sorted_by_content)
   {
      if (disc)
         disc_folder = path_last(disc, path_parent(disc, strlen(disc)), &disc_folder_length);
      base_length = path_parent(base, base_length);
   }

   length = snprintf(s_dirs.save, sizeof(s_dirs.save), "%.*s%s%.*s%s%s", (int)base_length, base,
         is_sorted_by_content ? DIR_SEP : "", (int)disc_folder_length, disc_folder,
         is_sorted_by_core ? DIR_SEP : "", is_sorted_by_core ? info.library_name : "");
   if (length < 0 || (size_t)length >= sizeof(s_dirs.save))
      strlcpy(s_dirs.save, base, sizeof(s_dirs.save));
   common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "GBPlayer: GC save dir reconstructed to: '%s'", s_dirs.save);
}

static void set_up_gbp(void)
{
   config_set_string(CONFIG_LAYER_BASE, &MAIN_GBA_ROM_PATHS[GBPLAYER_GBA_INDEX], s_gbp.rom);
   if (s_gbp.is_active)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "GBPlayer: ROM '%s', saved in '%s'", s_gbp.rom, s_dirs.gba_save);
      config_set_string(CONFIG_LAYER_BASE, &MAIN_GBA_SAVES_PATH, s_dirs.gba_save);
      /* where the saves go is the frontend's to say */
      config_set_bool(CONFIG_LAYER_BASE, &MAIN_GBA_SAVES_IN_ROM_PATH, false);
      /* it sits on the expansion port under the console */
      config_set_int(CONFIG_LAYER_BASE, &MAIN_HSP_DEVICE, HSP_DEVICE_GBPLAYER);
   }
   /* nor does it stay there for the next game */
   else if (config_get_int(&MAIN_HSP_DEVICE) == HSP_DEVICE_GBPLAYER)
      config_set_int(CONFIG_LAYER_BASE, &MAIN_HSP_DEVICE, HSP_DEVICE_NONE);
}

/* ---- The directories */

static void find_directories(const char *game)
{
   frontend_directory(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, s_dirs.save);
   s_dirs.gba_save[0] = '\0';
   if (s_gbp.is_active)
   {
      strlcpy(s_dirs.gba_save, s_dirs.save, sizeof(s_dirs.gba_save));
      rebuild_gbp_save_dir(s_gbp.is_direct ? NULL : game);
   }
   frontend_directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, s_dirs.system);

   s_dirs.user[0] = '\0';
   if (s_dirs.save[0])
      join(s_dirs.user, s_dirs.save, DIR_SEP "User");
   else if (s_dirs.system[0])
      join(s_dirs.user, s_dirs.system, DIR_SEP SYSTEM_SUBDIR DIR_SEP "User");

   if (s_dirs.system[0])
      join(s_dirs.sys, s_dirs.system, DIR_SEP SYSTEM_SUBDIR DIR_SEP "Sys");
   else
   {
      frontend_directory(RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY, s_dirs.scratch);
      if (s_dirs.scratch[0])
         join(s_dirs.sys, s_dirs.scratch, DIR_SEP SYSTEM_SUBDIR DIR_SEP "Sys");
      else if (s_dirs.save[0])
         join(s_dirs.sys, s_dirs.save, DIR_SEP "Sys");
      else
         strlcpy(s_dirs.sys, SYSTEM_SUBDIR DIR_SEP "Sys", sizeof(s_dirs.sys));
   }
}

static void set_up_directories(void)
{
#ifdef ANDROID
   static bool is_sys_set = false;
   if (!is_sys_set)
      common_file_set_sys_directory(s_dirs.sys);
   is_sys_set = true;
#else
   common_file_set_sys_directory(s_dirs.sys);
#endif

   ui_common_set_user_directory(s_dirs.user);
   /* Shader caches live in the system directory whatever the save directory is: they belong to
    * the core and the host's GPU, not to a game's saves. */
   if (s_dirs.system[0])
   {
      join(s_dirs.scratch, s_dirs.system,
            DIR_SEP SYSTEM_SUBDIR DIR_SEP "User" DIR_SEP "Cache" DIR_SEP "Shaders" DIR_SEP);
      common_file_create_full_path(s_dirs.scratch);
      common_file_set_user_path(D_SHADERCACHE_IDX, s_dirs.scratch);
   }
   ui_common_create_directories();
   ui_common_init();
   /* The GBAs on the controller ports boot from the BIOS in the system directory when it is
    * there, where the frontend's GBA cores look too */
   if (s_dirs.system[0])
   {
      join(s_dirs.scratch, s_dirs.system, DIR_SEP GBA_BIOS);
      if (common_file_exists(s_dirs.scratch))
         common_file_set_user_path(F_GBABIOS_IDX, s_dirs.scratch);
   }
}

/* The game settings stand for the system files as a whole */
static void check_system_files(void)
{
#if defined(ANDROID) || defined(IPHONEOS)
   /* there is less room to display it */
   static const char missing[] = "IMPORTANT - Open Online Updater ->\n"
                                 "Core System Files Downloader -> Dolphin.zip.";
#else
   static const char missing[] = "Core system files missing! Open Online Updater ->\n"
                                 "Core System Files Downloader -> Install Dolphin.zip. "
                                 "Restart core to take effect.";
#endif
   join(s_dirs.scratch, s_dirs.sys, DIR_SEP "GameSettings");
   if (common_file_is_directory(s_dirs.scratch))
      return;
   libretro_log_frontend_level(COMMON_LOG_LERROR, missing, 10000);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "%s", missing);
}

/* The game's own memory card, <save directory>/<the content's name>.raw; NULL where the cards are
 * shared */
static const char *find_game_card(const char *game)
{
   if (!s_dirs.save[0]
         || libretro_options_get_bool(libretro_option_sysconf_gc_shared_memory_cards, true))
      return NULL;
   fill_pathname_join_special(s_dirs.scratch, s_dirs.save, path_basename(game),
         sizeof(s_dirs.scratch));
   path_remove_extension(s_dirs.scratch);
   strlcat(s_dirs.scratch, ".raw", sizeof(s_dirs.scratch));
   return s_dirs.scratch;
}

/* ---- What boots */

/* Logged instead of shown in a window; yes, continue, to all of them */
static bool on_alert(const char *caption, const char *text, bool yes_no, int style)
{
   (void)yes_no;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
         "Suppressed popup: %s - %s", caption, text);
   if (libretro_options_get_bool(libretro_option_retroarch_core_enable_log_popups, false))
      libretro_log_frontend_alert(style, caption, text, 2000);
   return true;
}

static const char *cpu_core_label(int core)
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
         return "";
   }
}

static void log_backend(void *context, const char *name)
{
   (void)context;
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_VIDEO, __FILE__, __LINE__, "Using GFX backend: %s",
         name);
}

/* Offers the disc's built-in patches as core options and takes the ones turned on for this boot; a
 * widescreen one gives the picture out 16:9, and the clocks follow them. */
static void select_game_patches(const boot_parameters_t *boot)
{
   char game_id[CORE_GAME_ID_SIZE];
   const patch_manager_game_t *game;
   uint32_t enabled = 0;
   unsigned i;

   patch_manager_select(NULL, 0);
   if (boot->kind != BOOT_DISC)
      return;
   disc_volume_game_id(boot->volume, DISC_PARTITION_NONE, game_id, sizeof(game_id));
   game = patch_manager_find(game_id);
   if (!game)
      return;
   libretro_options_set_patch_options(game);
   for (i = 0; i < game->num_patches && i < 32; i++)
   {
      const patch_manager_patch_t *const patch = &game->patches[i];
      const bool is_on = patch->value
            ? !strcmp(libretro_options_get_string(patch->key, "disabled"), patch->value)
            : libretro_options_get_bool(patch->key, false);
      if (!is_on)
         continue;
      enabled |= 1u << i;
      if (patch->flags & PATCH_MANAGER_WIDESCREEN)
         config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_SUGGESTED_ASPECT_RATIO,
               ASPECT_MODE_FORCE_WIDE);
   }
   patch_manager_select(game, enabled);
   libretro_settings_apply_clocks();
}

/* A region-free title runs in the fallback region, which follows the system locale and is PAL when
 * there is none, as for Kodi on LibreELEC. A Japanese title can hang on a PAL console, so a
 * region-free title runs in the region its game ID names. */
static void set_region_free_fallback(const boot_parameters_t *boot)
{
   char game_id[CORE_GAME_ID_SIZE];
   disc_region_t region;

   if (!boot->volume || disc_volume_region(boot->volume) != DISC_REGION_UNKNOWN)
      return;
   disc_volume_game_id(boot->volume, DISC_PARTITION_NONE, game_id, sizeof(game_id));
   if (strlen(game_id) < 4)
      return;
   region = disc_region_of_country_code((uint8_t)game_id[3], disc_volume_platform(boot->volume),
         (disc_region_t)config_get_int(&MAIN_FALLBACK_REGION), NULL);
   if (region == DISC_REGION_UNKNOWN)
      return;
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "Region-free title %s: running it as %s", game_id, disc_region_name(region));
   config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_FALLBACK_REGION, (int)region);
}

/* The discs of the game, the one to start on first; false for a playlist without any */
static bool list_discs(const char *game, const content_path_t *parts, path_list_t *discs)
{
   const char *const extension   = game + parts->name_end;
   const size_t extension_length = parts->length - parts->name_end;
   path_list_t from_first;
   unsigned first, i;

   path_list_add(discs, game);
   if (common_string_case_equals(extension, extension_length, ".m3u", 4)
         || common_string_case_equals(extension, extension_length, ".m3u8", 5))
   {
      strlcpy(s_dirs.scratch, game, MIN(parts->folder_end + 1, sizeof(s_dirs.scratch)));
      boot_read_m3u(game, s_dirs.scratch, discs);
      if (!discs->count)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
               "Could not boot %s. M3U contains no paths", game);
         return false;
      }
   }

   for (i = 0; i < discs->count; i++)
      libretro_disks_append(path_list_get(discs, i));
   first = libretro_disks_take_initial();
   if (!first)
      return true;

   /* Boot starts on the first path and changes disc through the rest in turn: the list starts at
    * the disc asked for, in the playlist's order from there */
   path_list_init(&from_first);
   for (i = 0; i < discs->count; i++)
      path_list_add(&from_first, path_list_get(discs, (first + i) % discs->count));
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "Starting on disc %u of %u: %s", first + 1, discs->count, path_list_get(&from_first, 0));
   path_list_move(discs, &from_first);
   return true;
}

/* A disc in the drive of a Wii that starts on its menu, where the option asks for that */
static bool is_wii_menu_wanted(const boot_parameters_t *boot)
{
   char tmd_path[COMMON_NAND_PATH_SIZE];
   disc_platform_t platform = DISC_PLATFORM_ELF_OR_DOL;

   if (!libretro_options_get_bool(libretro_option_core_disc_based_games_boot_to_wii_menu, false))
      return false;
   if (boot && boot->kind == BOOT_DISC)
      platform = disc_volume_platform(boot->volume);
   if (platform != DISC_PLATFORM_WII_DISC && platform != DISC_PLATFORM_GAMECUBE_DISC)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "'Disc Based Games Boot to Wii System Menu' enabled but content is not a disc based "
            "game, ignoring Wii Menu");
      return false;
   }
   /* the user path ends with a separator, which the NAND path starts with */
   common_nand_tmd_file_name(WII_SYSTEM_MENU_TITLE, tmd_path, sizeof(tmd_path));
   join(s_dirs.scratch, common_file_user_path(D_WIIROOT_IDX), tmd_path + 1);
   if (common_file_exists(s_dirs.scratch))
      return true;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "'Disc Based Games Boot to Wii System Menu' enabled but Wii Menu not found at save "
         "location: %s, booting directly instead", s_dirs.scratch);
   return false;
}

/* What to boot; NULL when the content is nothing that can be */
static boot_parameters_t *make_boot(const path_list_t *discs)
{
   boot_parameters_t *boot;
   path_list_t paths;

   /* the boot moves the paths out and changes their separators */
   path_list_init(&paths);
   path_list_copy(&paths, discs);
   boot = boot_parameters_new(&paths);
   path_list_free(&paths);

   if (is_wii_menu_wanted(boot))
   {
      config_set_string(CONFIG_LAYER_BASE, &MAIN_DEFAULT_ISO, path_list_get(discs, 0));
      boot_parameters_free(boot);
      boot = boot_parameters_new_nand_title(WII_SYSTEM_MENU_TITLE);
   }
   if (boot)
   {
      set_region_free_fallback(boot);
      select_game_patches(boot);
   }
   return boot;
}

/* ---- The frontend's calls */

static void forget_game(void)
{
   patch_manager_select(NULL, 0);
   libretro_disks_reset();
   memset(&s_gbp, 0, sizeof(s_gbp));
}

/* A load that fails returns to a frontend that calls retro_deinit next, never retro_unload_game:
 * what the load brought up comes down here, the Wii Remote scanner's threads above all, which
 * would otherwise outlive the core's controllers. */
static bool undo_failed_load(bool is_input_up)
{
   if (is_input_up)
      libretro_input_shutdown();
   ui_common_shutdown_controllers();
   ui_common_shutdown();
   forget_game();
   return false;
}

static bool load_disc(const char *game)
{
   const content_path_t parts = split_content_path(game);
   path_list_t discs;
   bool is_booted;

   libretro_disks_reset();
   libretro_reset_run();
   find_directories(game);
   libretro_options_init();
   vfs_hybrid_init(libretro_environ_cb, NULL);
   set_up_directories();
   libretro_log_init();
   set_up_gbp();

   common_set_enable_alert(false);
   common_set_abort_on_panic_alert(false);
   common_register_msg_alert_handler(on_alert);

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__, "SCM Git revision: %s",
         common_scm_rev_git_str());
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "User Directory set to '%s'", s_dirs.user);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "System Directory set to '%s'", s_dirs.sys);
   check_system_files();

   libretro_settings_load(find_game_card(game));
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__, "CPU Core: %s",
         cpu_core_label(config_get_int(&MAIN_CPU_CORE)));
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__, "Fastmem enabled = %s",
         config_get_bool(&MAIN_FASTMEM) ? "Yes" : "No");

   libretro_video_init();
   /* The hardware renderer was asked for and no hardware context was granted (e.g. no GLES 3):
    * fail the load so the frontend reports it, rather than run on the null backend behind a black
    * screen. */
   if (libretro_hw_render.context_type == RETRO_HW_CONTEXT_NONE
         && !strcmp(libretro_options_get_cached_string(libretro_option_gfx_settings_renderer, ""),
               "Hardware"))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "No hardware render context was granted; refusing to load");
      return undo_failed_load(false);
   }
   libretro_settings_load_for_context();
   video_backend_populate_info();
   config_read_string(&MAIN_GFX_BACKEND, log_backend, NULL);

   path_list_init(&discs);
   if (!list_discs(game, &parts, &discs))
   {
      path_list_free(&discs);
      return undo_failed_load(false);
   }

   libretro_input_init();
   libretro_settings_load_microphones();
   is_booted = boot_manager_start(make_boot(&discs));
   path_list_free(&discs);
   if (!is_booted)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "Could not boot %s",
            game);
      return undo_failed_load(true);
   }
   libretro_input_init_ports();

   if (libretro_options_get_bool(libretro_option_retroarch_core_cheats_import, true))
   {
      libretro_cheats_load();
      libretro_cheats_write_file(game + parts.folder_end, parts.name_end - parts.folder_end);
   }

   /* The software and null renderers draw without a hardware context: no context_reset comes from
    * the frontend, so they come up here, where one would follow. */
   if (libretro_hw_render.context_type == RETRO_HW_CONTEXT_NONE)
      libretro_video_context_reset();
   return true;
}

bool retro_load_game(const struct retro_game_info *game)
{
   static char gbp_disc[PATH_MAX_LENGTH];

   memset(&s_gbp, 0, sizeof(s_gbp));
   if (!game || !game->path || !*game->path)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "No content to load");
      return false;
   }
   if (!is_game_boy_rom(game->path))
      return load_disc(game->path);

   /* A Game Boy ROM loaded on its own plays in the Game Boy Player, booted from its startup disc;
    * without the disc, on the handheld alone */
   if (find_gbp_disc(gbp_disc, sizeof(gbp_disc)))
   {
      s_gbp.is_active = true;
      s_gbp.is_direct = true;
      strlcpy(s_gbp.rom, game->path, sizeof(s_gbp.rom));
      return load_disc(gbp_disc);
   }
   frontend_directory(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, s_dirs.save);
   if (gbp_hle_load(game->path, s_dirs.system, s_dirs.save))
      return true;
   libretro_log_frontend(RETRO_LOG_ERROR, "Game Boy Player: the ROM cannot run", 5000);
   return false;
}

/* The subsystem's content: the GBA ROM, which may be missing, and the disc */
bool retro_load_game_special(unsigned game_type, const struct retro_game_info *info,
      size_t num_info)
{
   const char *disc = NULL;
   if (game_type != LIBRETRO_GBPLAYER_SUBSYSTEM)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "retro_load_game_special: unknown game_type %u", game_type);
      return false;
   }
   if (info && num_info >= 2)
      disc = info[1].path;
   if (!disc || !*disc)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "GBPlayer: no GC disc path provided");
      return false;
   }

   memset(&s_gbp, 0, sizeof(s_gbp));
   s_gbp.is_active = true;
   if (info[0].path)
      strlcpy(s_gbp.rom, info[0].path, sizeof(s_gbp.rom));
   common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "GBPlayer: GC disc '%s', ROM '%s'", disc, s_gbp.rom);
   return load_disc(disc);
}

void retro_unload_game(void)
{
   core_system_t *const system = core_system_instance();

   patch_manager_select(NULL, 0);
   if (gbp_hle_active())
   {
      gbp_hle_unload();
      return;
   }

   /* the video backend's teardown uses the context */
   libretro_video_lock();
   if (core_is_running(system))
   {
      libretro_finish_field();
      libretro_gpu_thread_stop();
      core_stop(system);
   }
   /* also after a boot that failed, whose thread is there until it is waited for */
   core_shutdown(system);
   if (!libretro_context_is_destroyed() && g_video_backend)
      g_video_backend->shutdown();
   libretro_video_unlock();
   /* the vertex loaders outlive a context, not the game */
   vlm_clear();
   fifo_shutdown(core_system_fifo(system));

   libretro_context_mark_initialized(false);
   /* the next game launches its own, with or without a retro_deinit before it */
   libretro_emuthread_launched = false;
   libretro_input_shutdown();
   libretro_vr_shutdown();
   ui_common_shutdown_controllers();
   ui_common_shutdown();

   if (!core_system_is_dual_core(system))
   {
      core_release_fault_handler();
      /* it is still called the CPU-GPU thread otherwise */
      common_set_current_thread_name("retroarch");
   }
   core_declare_cpu_thread(false);

   /* the game's cheat codes go with it, and a power-off the frontend never heard of */
   libretro_cheats_free();
   libretro_take_shutdown_request();
   forget_game();
}
