/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_MANAGER_H
#define CORE_CONFIG_MANAGER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Quiesce.h"
#include "DiscIO/Enums.h"

RETRO_BEGIN_DECLS

struct ini_data;

/* A game's ID is 6 characters, 16 for some Wii titles, or an executable's file name */
#define CORE_GAME_ID_SIZE 264
/* Two of them and what is between */
#define CORE_TEXTURE_ID_SIZE (CORE_GAME_ID_SIZE * 2)
/* The ID when there is no game */
#define CORE_NO_GAME_ID "00000000"

/* How the emulator is to run, set by the thread that boots a game */
typedef struct core_config
{
   bool boot_to_pause;
   bool jit_no_block_cache;
   bool jit_no_block_linking;
   /* For the hack in IOS/ES/Views.cpp */
   bool disc_booted_from_game_list;
   disc_region_t region;
   char *boot_rom_path; /* owned; NULL before the first boot */
   /* What the running title's symbol map is called; empty for an executable */
   char symbol_map_id[CORE_GAME_ID_SIZE];
} core_config_t;

extern core_config_t g_core_config;

/* Loads the settings, and saves them. The settings' store is there around both. */
void core_config_init(void);
void core_config_shutdown(void);

/* The running game: written by the emulation thread at boot and when the title changes, and read
 * from any thread. It is replaced whole, so a reader sees one version. */
typedef struct core_game
{
   quiesce_node_t node; /* first: what frees it casts it back */
   uint64_t title_id;
   uint32_t simulated_memory_size; /* what the game's header asks for */
   uint16_t revision;
   char id[CORE_GAME_ID_SIZE];
   char elf_dol_id[CORE_GAME_ID_SIZE]; /* the executable's that started it, or empty */
   char gametdb_id[24];
} core_game_t;

/* The game, lent until the matching exit. Never NULL. */
const core_game_t *core_game_enter(void);
void core_game_exit(void);

void core_game_set(const char *id, const char *gametdb_id, uint64_t title_id, uint16_t revision,
      uint32_t simulated_memory_size);
void core_game_set_elf_dol_id(const char *id);
void core_game_reset(void);

/* These of the running game, for one thing at a time */

/* Its ID into out, cut to size */
void core_config_game_id(char *out, size_t size);
uint64_t core_config_title_id(void);
uint32_t core_config_simulated_memory_size(void);
/* The IDs textures are looked up under, most preferred first, each cut to size: 1 or 2 */
unsigned core_config_texture_game_ids(char *first, char *second, size_t size);
/* Its INI files read into ini, on top of what it holds: the defaults the core comes with, the
 * user's, or the one and then the other */
void core_config_load_default_ini(struct ini_data *ini);
void core_config_load_user_ini(struct ini_data *ini);
void core_config_load_game_ini(struct ini_data *ini);

/* The language set for that console, as a game of the region can have it */
disc_language_t core_config_language(bool wii, disc_region_t region);

RETRO_END_DECLS

#endif
