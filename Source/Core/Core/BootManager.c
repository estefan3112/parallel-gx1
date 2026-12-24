/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/BootManager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Core/Boot/BootParameters.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/BaseConfigLoader.h"
#include "Core/ConfigManager.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/HW/EXI/EXI_Types.h"
#include "Core/HW/SI/SI_Types.h"
#include "Core/Host.h"
#include "Core/SystemC.h"
#include "Core/WiiRoot.h"
#include "VideoCommon/VideoConfigC.h"

static void boot_manager_set_disc(const disc_volume_t *disc)
{
   const disc_platform_t platform = disc_volume_platform(disc);

   g_core_config.region = disc_volume_region(disc);
   core_system_set_is_wii(platform == DISC_PLATFORM_WII_DISC);
   core_system_set_is_triforce(platform == DISC_PLATFORM_TRIFORCE);
   g_core_config.disc_booted_from_game_list = true;
   boot_set_running_disc(disc);
}

static bool boot_manager_set_executable(const boot_parameters_t *boot)
{
   const char *const backslash = strrchr(boot->path, '\\');
   const char *const name      = backslash ? backslash + 1 : boot->path;
   size_t dir_end              = 0;
   size_t name_end             = 0;
   char id[CORE_GAME_ID_SIZE];

   if (boot->executable.kind == EXECUTABLE_NONE)
      return false;

   g_core_config.region = DISC_REGION_UNKNOWN;
   core_system_set_is_wii(executable_is_wii(&boot->executable));

   /* The game ID is the file's name, without the directories and the extension */
   common_path_split(name, strlen(name), &dir_end, &name_end);
   snprintf(id, sizeof(id), "ID-%.*s", (int)(name_end - dir_end), name + dir_end);
   core_game_set(id, "", 0, 0, 0);
   core_game_set_elf_dol_id(id);
   host_title_changed();
   return true;
}

static bool boot_manager_set_dff(const char *path)
{
   fdf_status_t status;
   fifo_data_file_t *const file = fdf_load_header(path, &status);

   if (!file)
   {
      fdf_alert_load_error(&status, 0, 0);
      return false;
   }

   /* The memory is as large as when it was recorded. This only works because it is read here,
    * before the hardware is set up, and again in full to play. */
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_RAM_OVERRIDE_ENABLE, true);
   config_set_uint(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEM1_SIZE, file->mem1_size);
   config_set_uint(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEM2_SIZE, file->mem2_size);

   g_core_config.region = DISC_REGION_NTSC_U;
   core_system_set_is_wii(fdf_is_wii(file));

   if (!strcmp(file->game_id, CORE_NO_GAME_ID))
      host_title_changed();
   else
      core_game_set(file->game_id, "", 0, 0, 0);

   fdf_free(file);
   return true;
}

/* Which console and region it is for, and what runs */
static bool boot_manager_set_game(const boot_parameters_t *boot)
{
   core_system_set_is_mios(false);
   g_core_config.disc_booted_from_game_list = false;

   switch (boot->kind)
   {
      case BOOT_DISC:
      case BOOT_IPL:
         boot_manager_set_disc(boot->volume);
         break;
      case BOOT_EXECUTABLE:
         if (!boot_manager_set_executable(boot))
            return false;
         break;
      case BOOT_WAD:
         if (!boot_set_running_wad(boot->volume, &g_core_config.region))
            return false;
         core_system_set_is_wii(true);
         break;
      case BOOT_NAND_TITLE:
         if (!boot_set_running_nand_title(boot->title_id, &g_core_config.region))
            return false;
         core_system_set_is_wii(true);
         break;
      case BOOT_DFF:
         if (!boot_manager_set_dff(boot->path))
            return false;
         break;
   }

   if (g_core_config.region == DISC_REGION_UNKNOWN)
      g_core_config.region = (disc_region_t)config_get_int(&MAIN_FALLBACK_REGION);
   if (core_system_is_triforce())
      g_core_config.region = DISC_REGION_DEV;

   free(g_core_config.boot_rom_path);
   g_core_config.boot_rom_path = main_boot_rom_path(
         main_region_directory(disc_region_to_gamecube(g_core_config.region), false));
   return true;
}

/* A language or a country the region has not makes some games crash or behave oddly */
static void boot_manager_override_locale(void)
{
   const disc_region_t region = g_core_config.region;
   unsigned language;
   unsigned country;

   config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_GC_LANGUAGE,
         disc_language_to_gamecube(core_config_language(false, region)));
   if (!core_system_is_wii())
      return;

   language = (unsigned)core_config_language(true, region);
   if (language != config_get_uint(&SYSCONF_LANGUAGE))
      config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_LANGUAGE, language);

   if (region == disc_region_of_sysconf_country((uint8_t)config_get_uint(&SYSCONF_COUNTRY)))
      return;
   switch (region)
   {
      case DISC_REGION_NTSC_J:
         country = 0x01; /* Japan */
         break;
      case DISC_REGION_NTSC_U:
         country = 0x31; /* United States */
         break;
      case DISC_REGION_PAL:
         country = 0x6c; /* Switzerland */
         break;
      case DISC_REGION_NTSC_K:
         country = 0x88; /* South Korea */
         break;
      default:
         return;
   }
   config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_COUNTRY, country);
}

/* A Triforce's hardware, unless a layer of the user's or the game's has other */
static void boot_manager_attach_triforce(void)
{
   if (config_key_layer(&MAIN_EXI_DEVICE[EXI_SLOT_SP1].at) == CONFIG_LAYER_BASE)
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_EXI_DEVICE[EXI_SLOT_SP1],
            EXI_DEVICE_BASEBOARD);
   if (config_key_layer(&MAIN_SI_DEVICE[0].at) == CONFIG_LAYER_BASE)
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_SI_DEVICE[0], SIDEVICE_AM_BASEBOARD);
   /* Its games are all 4:3, and one of them has the widescreen heuristic wrong */
   if (config_key_layer(&GFX_SUGGESTED_ASPECT_RATIO.at) == CONFIG_LAYER_BASE)
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_SUGGESTED_ASPECT_RATIO,
            ASPECT_MODE_FORCE_STANDARD);
}

/* The IPL is skipped where there is none for the region: the boot would wait on it for good */
static void boot_manager_check_ipl(void)
{
   const char *why = NULL;

   switch (g_core_config.region)
   {
      case DISC_REGION_NTSC_J:
      case DISC_REGION_NTSC_U:
      case DISC_REGION_PAL:
      case DISC_REGION_DEV:
         if (!common_file_exists(g_core_config.boot_rom_path))
            why = "file not found";
         break;
      default:
         why = "region unknown";
         break;
   }
   if (!why)
      return;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__, "Skipping IPL: %s.", why);
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_SKIP_IPL, true);
}

bool boot_manager_start(boot_parameters_t *boot)
{
   if (!boot)
      return false;
   if (!boot_manager_set_game(boot))
   {
      boot_parameters_free(boot);
      return false;
   }

   if (!config_get_bool(&MAIN_OVERRIDE_REGION_SETTINGS))
      boot_manager_override_locale();

   /* Some NTSC Wii games crash with PAL60 on */
   if (core_system_is_wii() && disc_region_is_ntsc(g_core_config.region)
         && config_get_bool(&SYSCONF_PAL60))
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_PAL60, false);

   if (core_system_is_triforce())
      boot_manager_attach_triforce();

   core_system_initialize();
   sysconf_give_to_guest();

   if (core_system_is_wii())
   {
      wii_root_init();
      /* New settings are written to the SYSCONF */
      wii_root_backup_settings();
      sysconf_save_settings(CONFIG_LAYER_META);
   }
   else
   {
      if (!config_get_bool(&MAIN_SKIP_IPL))
         boot_manager_check_ipl();
      if (boot->kind == BOOT_DISC && !config_get_bool(&MAIN_SKIP_IPL))
         boot->kind = BOOT_IPL;
   }

   return core_init(boot);
}

void boot_manager_restore_config(void)
{
   wii_root_shutdown();
   wii_root_restore_settings(false);
   sysconf_take_from_guest();

   common_config_clear_current_run_layer();
   common_config_remove_layer(CONFIG_LAYER_MOVIE);
   common_config_remove_layer(CONFIG_LAYER_GLOBAL_GAME);
   common_config_remove_layer(CONFIG_LAYER_LOCAL_GAME);
   core_game_reset();
}
