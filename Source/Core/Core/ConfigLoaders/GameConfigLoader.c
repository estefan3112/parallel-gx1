/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/ConfigLoaders/GameConfigLoader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#include "Core/ConfigLoaders/IsSettingSaveable.h"

/* What a game's INI files call some of the settings. New ones need no entry: they are written as
 * [System.Section] and Key = Value. */
static const struct
{
   const char *section;
   const char *key;
   config_key_t at;
} s_key_names[] = {
   {"Controls", "PadType0", {CONFIG_SYSTEM_MAIN, "Core", "SIDevice0"}},
   {"Controls", "PadType1", {CONFIG_SYSTEM_MAIN, "Core", "SIDevice1"}},
   {"Controls", "PadType2", {CONFIG_SYSTEM_MAIN, "Core", "SIDevice2"}},
   {"Controls", "PadType3", {CONFIG_SYSTEM_MAIN, "Core", "SIDevice3"}},
   {"Controls", "WiimoteSource0", {CONFIG_SYSTEM_WIIPAD, "Wiimote1", "Source"}},
   {"Controls", "WiimoteSource1", {CONFIG_SYSTEM_WIIPAD, "Wiimote2", "Source"}},
   {"Controls", "WiimoteSource2", {CONFIG_SYSTEM_WIIPAD, "Wiimote3", "Source"}},
   {"Controls", "WiimoteSource3", {CONFIG_SYSTEM_WIIPAD, "Wiimote4", "Source"}},
   {"Controls", "WiimoteSourceBB", {CONFIG_SYSTEM_WIIPAD, "BalanceBoard", "Source"}},
   {"Core", "GameCubeLanguage", {CONFIG_SYSTEM_MAIN, "Core", "SelectedLanguage"}},
   {"Core", "HLE_BS2", {CONFIG_SYSTEM_MAIN, "Core", "SkipIPL"}},
   {"Core", "PAL60", {CONFIG_SYSTEM_SYSCONF, "IPL", "E60"}},
   {"Core", "ProgressiveScan", {CONFIG_SYSTEM_SYSCONF, "IPL", "PGS"}},
   {"Wii", "Language", {CONFIG_SYSTEM_SYSCONF, "IPL", "LNG"}},
   {"Wii", "Widescreen", {CONFIG_SYSTEM_SYSCONF, "IPL", "AR"}}
};

/* And whole sections of them */
static const struct
{
   const char *name;
   int system;
   const char *section;
} s_section_names[] = {
   {"Controls", CONFIG_SYSTEM_GAME_SETTINGS_ONLY, "Controls"},
   {"Core", CONFIG_SYSTEM_MAIN, "Core"},
   {"DSP", CONFIG_SYSTEM_MAIN, "DSP"},
   {"Display", CONFIG_SYSTEM_MAIN, "Display"},
   {"Video", CONFIG_SYSTEM_GFX, "GameSpecific"},
   {"Video_Enhancements", CONFIG_SYSTEM_GFX, "Enhancements"},
   {"Video_Hacks", CONFIG_SYSTEM_GFX, "Hacks"},
   {"Video_Hardware", CONFIG_SYSTEM_GFX, "Hardware"},
   {"Video_Settings", CONFIG_SYSTEM_GFX, "Settings"},
   {"Video_Stereoscopy", CONFIG_SYSTEM_GFX, "Stereoscopy"}
};

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

/* Room for a system's or a section's name in "System.Section" */
#define NAME_SIZE 64

typedef struct game_config_loader
{
   config_layer_loader_t loader; /* first: the store hands a pointer to it back */
   uint16_t revision;
   char id[1]; /* and the rest of it */
} game_config_loader_t;

/* The setting an INI key stands for, which may point into key and section_name, a buffer of
 * NAME_SIZE; false when there is none */
static bool game_ini_find_setting(const char *section, const char *key, char *section_name,
      config_key_t *at)
{
   const char *dot;
   size_t i;

   for (i = 0; i < COUNT_OF(s_key_names); i++)
   {
      if (!strcmp(s_key_names[i].section, section) && !strcmp(s_key_names[i].key, key))
      {
         *at = s_key_names[i].at;
         return true;
      }
   }

   at->key = key;
   for (i = 0; i < COUNT_OF(s_section_names); i++)
   {
      if (!strcmp(s_section_names[i].name, section))
      {
         at->system  = s_section_names[i].system;
         at->section = s_section_names[i].section;
         return true;
      }
   }

   /* "System.Section" */
   dot = strchr(section, '.');
   if (dot && dot[1] && dot - section < NAME_SIZE)
   {
      const char *const name = dot + 1;
      const size_t length    = strcspn(name, ".");
      memcpy(section_name, section, dot - section);
      section_name[dot - section] = '\0';
      if (length < NAME_SIZE && common_config_system_from_name(section_name, &at->system))
      {
         memcpy(section_name, name, length);
         section_name[length] = '\0';
         at->section          = section_name;
         return length || *key;
      }
   }

   common_log(COMMON_LOG_LWARNING, COMMON_LOG_CORE, __FILE__, __LINE__,
         "Unknown game INI option in section %s: %s", section, key);
   return false;
}

/* The section the setting goes in, made when make; NULL when there is none. *key is what it is
 * called there. */
static struct ini_section *game_ini_section_of(struct ini_data *ini, const config_key_t *at,
      bool make, const char **key)
{
   struct ini_section *section;
   const char *system;
   char *name;
   size_t size;
   size_t i;

   *key = at->key;
   for (i = 0; i < COUNT_OF(s_key_names); i++)
   {
      if (config_key_equal(&s_key_names[i].at, at))
      {
         *key = s_key_names[i].key;
         return make ? ini_data_section_make_named(ini, s_key_names[i].section)
            : ini_data_section_named(ini, s_key_names[i].section);
      }
   }

   for (i = 0; i < COUNT_OF(s_section_names); i++)
   {
      if (s_section_names[i].system == at->system
            && !strcmp(s_section_names[i].section, at->section))
         return make ? ini_data_section_make_named(ini, s_section_names[i].name)
            : ini_data_section_named(ini, s_section_names[i].name);
   }

   system = common_config_system_name(at->system);
   size   = strlen(system) + strlen(at->section) + 2;
   name   = (char *)malloc(size);
   if (!name)
      return NULL;
   snprintf(name, size, "%s.%s", system, at->section);
   section = make ? ini_data_section_make_named(ini, name) : ini_data_section_named(ini, name);
   free(name);
   return section;
}

void game_ini_load(struct ini_data *ini, const char *id, uint16_t revision, bool global)
{
   const int id_length = (int)strlen(id);
   char *path;
   char *name;
   size_t name_size;

   if (!id_length || !(path = (char *)malloc(PATH_MAX_LENGTH)))
      return;

   if (global)
      snprintf(path, PATH_MAX_LENGTH, "%s%s", common_file_sys_directory(),
            GAMESETTINGS_DIR DIR_SEP);
   else
      snprintf(path, PATH_MAX_LENGTH, "%s", common_file_user_path(D_GAMESETTINGS_IDX));
   name      = path + strlen(path);
   name_size = PATH_MAX_LENGTH - (size_t)(name - path);

   /* The first letter and the first 3 letters only mean something in an actual game ID, which has
    * 6 characters */
   if (id_length == 6)
   {
      /* the system code, unique for each Virtual Console system */
      snprintf(name, name_size, "%.1s.ini", id);
      ini_data_load(ini, path, true);
      /* all regions */
      snprintf(name, name_size, "%.3s.ini", id);
      ini_data_load(ini, path, true);
   }
   snprintf(name, name_size, "%s.ini", id);
   ini_data_load(ini, path, true);
   snprintf(name, name_size, "%sr%u.ini", id, (unsigned)revision);
   ini_data_load(ini, path, true);
   free(path);
}

/* Settings of a controller profile that the game's INI names, as those of controller number */
static void game_config_load_profile(config_layer_t *layer, int system, const char *profile_dir,
      char number, const char *profile)
{
   struct ini_data ini;
   const struct ini_section *section;
   char section_name[16]; /* the profile directory, then the number */
   size_t i;
   char *const path = (char *)malloc(PATH_MAX_LENGTH);

   if (!path)
      return;
   snprintf(path, PATH_MAX_LENGTH, "%sProfiles/%s/%s.ini", common_file_user_path(D_CONFIG_IDX),
         profile_dir, profile);
   if (!common_file_exists(path))
   {
      /* TODO: an alert shouldn't be used for this. */
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Selected controller profile does not exist");
      free(path);
      return;
   }

   ini_data_init(&ini);
   ini_data_load(&ini, path, false);
   free(path);

   section = ini_data_section_named(&ini, "Profile");
   snprintf(section_name, sizeof(section_name), "%s%c", profile_dir, number);
   for (i = 0; section && i < section->num_keys; i++)
      common_config_layer_set(layer, system, section_name, section->keys[i].name,
            section->keys[i].value);
   ini_data_free(&ini);
}

/* Game INIs can have controller profiles embedded in to them */
static void game_config_load_profiles(config_layer_t *layer)
{
   static const struct
   {
      const char *type;
      const char *profile_dir;
      int system;
   } profiles[] = {
      {"Pad", "GCPad", CONFIG_SYSTEM_GCPAD},
      {"GBA", "GBA", CONFIG_SYSTEM_GCPAD},
      {"Wiimote", "Wiimote", CONFIG_SYSTEM_WIIPAD}
   };
   size_t i;
   char number;

   for (i = 0; i < COUNT_OF(profiles); i++)
   {
      for (number = '1'; number <= '4'; number++)
      {
         char key[20];
         const char *profile;
         snprintf(key, sizeof(key), "%sProfile%c", profiles[i].type, number);
         profile = common_config_layer_get(layer, profiles[i].system, "Controls", key);
         if (profile)
            game_config_load_profile(layer, profiles[i].system, profiles[i].profile_dir, number,
                  profile);
      }
   }
}

static void game_config_load(config_layer_loader_t *base, config_layer_t *layer)
{
   const game_config_loader_t *const loader = (const game_config_loader_t *)base;
   struct ini_data ini;
   size_t i;
   size_t k;

   ini_data_init(&ini);
   game_ini_load(&ini, loader->id, loader->revision, base->layer == CONFIG_LAYER_GLOBAL_GAME);
   for (i = 0; i < ini.num_sections; i++)
   {
      const struct ini_section *const section = ini.sections[i];
      for (k = 0; k < section->num_keys; k++)
      {
         char section_name[NAME_SIZE];
         config_key_t at;
         if (game_ini_find_setting(section->name, section->keys[k].name, section_name, &at)
               && at.system != CONFIG_SYSTEM_SESSION)
            common_config_layer_set(layer, at.system, at.section, at.key,
                  section->keys[k].value);
      }
   }
   ini_data_free(&ini);

   if (strcmp(loader->id, "00000000"))
      game_config_load_profiles(layer);
}

static void game_config_save(config_layer_loader_t *base, config_layer_t *layer)
{
   const game_config_loader_t *const loader = (const game_config_loader_t *)base;
   const config_layer_entry_t *entries;
   struct ini_data ini;
   uint32_t count;
   uint32_t i;
   char *path;

   if (base->layer != CONFIG_LAYER_LOCAL_GAME)
      return;

   ini_data_init(&ini);
   game_ini_load(&ini, loader->id, loader->revision, false);

   entries = common_config_layer_entries(layer, &count);
   for (i = 0; i < count; i++)
   {
      struct ini_section *section;
      const char *key;
      config_key_t at;
      at.system  = entries[i].system;
      at.section = entries[i].section;
      at.key     = entries[i].key;
      if (at.system == CONFIG_SYSTEM_SESSION || !config_is_saveable(&at))
         continue;

      section = game_ini_section_of(&ini, &at, entries[i].value != NULL, &key);
      if (section && entries[i].value)
         ini_section_set_text(section, key, entries[i].value);
      else if (section)
         ini_section_delete(section, key, strlen(key));
   }

   if ((path = (char *)malloc(PATH_MAX_LENGTH)))
   {
      /* The INI of the revision if there is one, otherwise the game's. No broader one: that would
       * likely cause issues with cheat codes and game patches. */
      const char *const directory = common_file_user_path(D_GAMESETTINGS_IDX);
      snprintf(path, PATH_MAX_LENGTH, "%s%sr%u.ini", directory, loader->id,
            (unsigned)loader->revision);
      if (!common_file_exists(path))
         snprintf(path, PATH_MAX_LENGTH, "%s%s.ini", directory, loader->id);
      ini_data_save(&ini, path);
      free(path);
   }
   ini_data_free(&ini);
}

static void game_config_free(config_layer_loader_t *loader)
{
   free(loader);
}

config_layer_loader_t *game_config_loader_new(const char *id, uint16_t revision, bool global)
{
   const size_t length                = strlen(id);
   game_config_loader_t *const loader = (game_config_loader_t *)malloc(sizeof(*loader) + length);
   if (!loader)
      abort();
   loader->loader.load  = game_config_load;
   loader->loader.save  = game_config_save;
   loader->loader.free  = game_config_free;
   loader->loader.layer = global ? CONFIG_LAYER_GLOBAL_GAME : CONFIG_LAYER_LOCAL_GAME;
   loader->revision     = revision;
   memcpy(loader->id, id, length + 1);
   return &loader->loader;
}
