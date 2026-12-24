/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/ConfigManager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/GameConfigLoader.h"
#include "Core/Host.h"

core_config_t g_core_config;

static quiesce_t s_game_quiesce;
static retro_atomic_ptr_t s_game; /* core_game_t, NULL before the first is set */
static const core_game_t s_no_game;

static void core_game_free(quiesce_node_t *node)
{
   free(node);
}

const core_game_t *core_game_enter(void)
{
   const core_game_t *game;
   quiesce_enter(&s_game_quiesce);
   game = (const core_game_t*)retro_atomic_load_acquire_ptr(&s_game);
   return game ? game : &s_no_game;
}

void core_game_exit(void)
{
   quiesce_exit(&s_game_quiesce);
}

/* A copy of the game to change, for core_game_publish. The emulation thread alone writes, so
 * nothing is lost in between. */
static core_game_t *core_game_copy(void)
{
   core_game_t *const copy = (core_game_t*)malloc(sizeof(*copy));
   if (!copy)
      abort();
   memcpy(copy, core_game_enter(), sizeof(*copy));
   core_game_exit();
   memset(&copy->node, 0, sizeof(copy->node));
   return copy;
}

static void core_game_publish(core_game_t *game)
{
   core_game_t *const old = (core_game_t*)retro_atomic_exchange_ptr(&s_game, game);
   if (old)
      quiesce_retire(&s_game_quiesce, &old->node, core_game_free);
}

void core_game_set(const char *id, const char *gametdb_id, uint64_t title_id, uint16_t revision,
      uint32_t simulated_memory_size)
{
   core_game_t *const game = core_game_copy();
   const bool changed      = strcmp(game->id, id) || strcmp(game->gametdb_id, gametdb_id)
         || game->title_id != title_id || game->revision != revision
         || game->simulated_memory_size != simulated_memory_size;

   if (strlen(id) == 6)
      strlcpy(g_core_config.symbol_map_id, id, sizeof(g_core_config.symbol_map_id));
   else if (title_id)
      snprintf(g_core_config.symbol_map_id, sizeof(g_core_config.symbol_map_id), "%08X_%08X",
            (unsigned)(title_id >> 32), (unsigned)(title_id & 0xffffffff));
   else
      g_core_config.symbol_map_id[0] = '\0';

   strlcpy(game->id, id, sizeof(game->id));
   strlcpy(game->gametdb_id, gametdb_id, sizeof(game->gametdb_id));
   game->title_id              = title_id;
   game->revision              = revision;
   game->simulated_memory_size = simulated_memory_size;
   core_game_publish(game);

   if (!changed || !strcmp(id, CORE_NO_GAME_ID))
      return;

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__, "Active title: %s", id);
   host_title_changed();

   common_config_add_layer(game_config_loader_new(id, revision, true));
   common_config_add_layer(game_config_loader_new(id, revision, false));
}

void core_game_set_elf_dol_id(const char *id)
{
   core_game_t *const game = core_game_copy();
   strlcpy(game->elf_dol_id, id, sizeof(game->elf_dol_id));
   core_game_publish(game);
}

void core_game_reset(void)
{
   core_game_set(CORE_NO_GAME_ID, "", 0, 0, 0);
   core_game_set_elf_dol_id("");
}

void core_config_init(void)
{
   memset(&g_core_config, 0, sizeof(g_core_config));
   quiesce_init(&s_game_quiesce);
   core_game_reset();

   common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__, "Loading Settings from %s",
         common_file_user_path(F_DOLPHINCONFIG_IDX));
   common_config_load();
}

void core_config_shutdown(void)
{
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__, "Saving settings to %s",
         common_file_user_path(F_DOLPHINCONFIG_IDX));
   common_config_save();

   free(retro_atomic_exchange_ptr(&s_game, NULL));
   quiesce_deinit(&s_game_quiesce);
   free(g_core_config.boot_rom_path);
   g_core_config.boot_rom_path = NULL;
}

void core_config_game_id(char *out, size_t size)
{
   strlcpy(out, core_game_enter()->id, size);
   core_game_exit();
}

uint64_t core_config_title_id(void)
{
   const uint64_t title_id = core_game_enter()->title_id;
   core_game_exit();
   return title_id;
}

uint32_t core_config_simulated_memory_size(void)
{
   const uint32_t size = core_game_enter()->simulated_memory_size;
   core_game_exit();
   return size;
}

unsigned core_config_texture_game_ids(char *first, char *second, size_t size)
{
   const core_game_t *const game = core_game_enter();
   unsigned count                = 1;
   if (game->elf_dol_id[0])
   {
      snprintf(first, size, "%s-%s", game->elf_dol_id, game->id);
      strlcpy(second, game->id, size);
      count = 2;
   }
   else
      strlcpy(first, game->id, size);
   core_game_exit();
   return count;
}

static void core_config_load_ini(struct ini_data *ini, bool defaults, bool user)
{
   const core_game_t *const game = core_game_enter();
   if (defaults)
      game_ini_load(ini, game->id, game->revision, true);
   if (user)
      game_ini_load(ini, game->id, game->revision, false);
   core_game_exit();
}

void core_config_load_default_ini(struct ini_data *ini)
{
   core_config_load_ini(ini, true, false);
}

void core_config_load_user_ini(struct ini_data *ini)
{
   core_config_load_ini(ini, false, true);
}

void core_config_load_game_ini(struct ini_data *ini)
{
   core_config_load_ini(ini, true, true);
}

disc_language_t core_config_language(bool wii, disc_region_t region)
{
   const uint32_t number          = wii ? config_get_uint(&SYSCONF_LANGUAGE)
         : (uint32_t)disc_language_from_gamecube(config_get_int(&MAIN_GC_LANGUAGE));
   const disc_language_t language = number < DISC_LANGUAGE_UNKNOWN ? (disc_language_t)number
         : DISC_LANGUAGE_UNKNOWN;

   if (!wii)
   {
      region = disc_region_to_gamecube(region);
      /* Both are 0 in a GameCube's SRAM */
      if (region == DISC_REGION_NTSC_J && language == DISC_LANGUAGE_ENGLISH)
         return DISC_LANGUAGE_JAPANESE;
   }

   if (config_get_bool(&MAIN_OVERRIDE_REGION_SETTINGS))
      return language;

   switch (region)
   {
      case DISC_REGION_NTSC_J:
         return DISC_LANGUAGE_JAPANESE;
      case DISC_REGION_NTSC_U:
         if (wii && (language == DISC_LANGUAGE_FRENCH || language == DISC_LANGUAGE_SPANISH))
            return language;
         return DISC_LANGUAGE_ENGLISH;
      case DISC_REGION_PAL:
         if (language < DISC_LANGUAGE_ENGLISH || language > DISC_LANGUAGE_DUTCH)
            return DISC_LANGUAGE_ENGLISH;
         break;
      case DISC_REGION_NTSC_K:
         return DISC_LANGUAGE_KOREAN;
      default:
         break;
   }
   return language;
}
