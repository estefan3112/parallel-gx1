/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/InputConfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PathList.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "InputCommon/InputProfile.h"

/* The game ID with no game running */
#define NO_GAME_ID "00000000"

void input_config_init(input_config_t *config, const char *ini_name, const char *gui_name,
                       const char *profile_directory_name, const char *profile_key)
{
   memset(config, 0, sizeof(*config));
   config->ini_name = ini_name;
   config->gui_name = gui_name;
   config->profile_directory_name = profile_directory_name;
   config->profile_key = profile_key;
}

void input_config_deinit(input_config_t *config)
{
   input_config_unregister_hotplug(config);
   input_config_clear(config);
   dit_manager_free(&config->dynamic_input_textures);
}

/* The user's config directory with the parts after it, as one string the caller frees */
static char *config_path(const char *first, const char *second, const char *third)
{
   const char *const dir = common_file_user_path(D_CONFIG_IDX);
   const size_t size = strlen(dir) + strlen(first) + strlen(second) + strlen(third) + 1;
   char *const path = (char *)malloc(size);
   if (!path)
      abort();
   strlcpy(path, dir, size);
   strlcat(path, first, size);
   strlcat(path, second, size);
   strlcat(path, third, size);
   return path;
}

char *input_config_user_profile_directory_path(const input_config_t *config)
{
   return config_path("Profiles/", config->profile_directory_name, "/");
}

/* The game's profile for each of the first four controllers, from its settings: those it
 * names get a path the caller frees, the others none */
static void find_game_profiles(const input_config_t *config, char *profiles[4])
{
   static const char *const num[4] = {"1", "2", "3", "4"};
   char game_id[CORE_GAME_ID_SIZE];
   char *profile_directory;
   struct ini_data game_ini;
   const struct ini_section *control_section;
   int i;

   core_config_game_id(game_id, sizeof(game_id));
   if (!strcmp(game_id, NO_GAME_ID))
      return;

   profile_directory = input_config_user_profile_directory_path(config);
   ini_data_init(&game_ini);
   core_config_load_game_ini(&game_ini);
   control_section = ini_data_section_named(&game_ini, "Controls");

   for (i = 0; i < 4 && control_section; i++)
   {
      char profile_name[64];
      const char *profile_setting;
      path_list_t found;

      snprintf(profile_name, sizeof(profile_name), "%sProfile%s", config->profile_key, num[i]);
      profile_setting = ini_section_get(control_section, profile_name, strlen(profile_name));
      if (!profile_setting)
         continue;

      path_list_init(&found);
      input_profile_list_from_setting(profile_setting, profile_directory, &found);
      if (!found.count)
      {
         /* TODO: an alert shouldn't be used for this. */
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                          "No profiles found for game setting '%s'", profile_setting);
         path_list_free(&found);
         continue;
      }

      /* Use the first profile by default */
      profiles[i] = strdup(path_list_get(&found, 0));
      if (!profiles[i])
         abort();
      path_list_free(&found);
   }

   ini_data_free(&game_ini);
   free(profile_directory);
}

/* A profile's name: its file name without the directory or the extension */
static void log_game_profile(const char *profile, const char *controller_name)
{
   size_t dir_end = 0;
   size_t name_end = 0;
   common_path_split(profile, strlen(profile), &dir_end, &name_end);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
              "Loading game specific input profile '%.*s' for device '%s'",
              (int)(name_end - dir_end), profile + dir_end, controller_name);
}

bool input_config_load(input_config_t *config)
{
   char *profiles[4] = {NULL, NULL, NULL, NULL};
   struct ini_data inifile;
   char *path;
   bool loaded;
   int i;

   find_game_profiles(config, profiles);

   ini_data_init(&inifile);
   path = config_path(config->ini_name, ".ini", "");
   loaded = ini_data_load(&inifile, path, false) && inifile.num_sections != 0;
   free(path);

   if (loaded)
   {
      for (i = 0; i < config->num_controllers; i++)
      {
         cemu_container_t *const controller = config->controllers[i];
         cemu_controller_t *const state = input_config_controller_state(controller);
         const char *const name = controller->ops->name(controller);
         struct ini_section *section;

         /* Load settings from ini */
         if (i < 4 && profiles[i])
         {
            log_game_profile(profiles[i], name);
            ini_data_load(&inifile, profiles[i], false);
            section = ini_data_section_make_named(&inifile, "Profile");
         }
         else
            section = ini_data_section_make_named(&inifile, name);
         cemu_controller_load(state, controller, section);
         cemu_controller_update_references(state, controller);
      }
   }
   else if (config->num_controllers > 0)
   {
      /* Only load the default profile for the first controller and clear the others,
       * otherwise they would all share the same mappings on the same (default) device */
      cemu_container_load_defaults(config->controllers[0]);
      cemu_controller_update_references(input_config_controller_state(config->controllers[0]),
                                        config->controllers[0]);
      for (i = 1; i < config->num_controllers; i++)
      {
         cemu_container_t *const controller = config->controllers[i];
         cemu_controller_t *const state = input_config_controller_state(controller);
         /* Only cleared, not given the defaults over that */
         cemu_controller_load_defaults(state, controller);
         cemu_controller_update_references(state, controller);
      }
   }

   ini_data_free(&inifile);
   for (i = 0; i < 4; i++)
      free(profiles[i]);
   return loaded;
}

/* Every controller's mappings into the file, under the controller's name */
static void save_controllers(input_config_t *config, struct ini_data *inifile)
{
   int i;
   for (i = 0; i < config->num_controllers; i++)
   {
      cemu_container_t *const controller = config->controllers[i];
      cemu_controller_save(input_config_controller_state(controller), controller,
                           ini_data_section_make_named(inifile, controller->ops->name(controller)));
   }
}

void input_config_save(input_config_t *config)
{
   char *const path = config_path(config->ini_name, ".ini", "");
   struct ini_data inifile;

   ini_data_init(&inifile);
   ini_data_load(&inifile, path, false);
   save_controllers(config, &inifile);
   ini_data_save(&inifile, path);
   ini_data_free(&inifile);
   free(path);
}

void input_config_add(input_config_t *config, cemu_container_t *controller)
{
   if (config->num_controllers < INPUT_CONFIG_MAX_CONTROLLERS)
      config->controllers[config->num_controllers++] = controller;
   else
      controller->ops->destroy(controller);
}

cemu_container_t *input_config_controller(const input_config_t *config, int index)
{
   if (index < 0 || index >= config->num_controllers)
      return NULL;
   return config->controllers[index];
}

void input_config_clear(input_config_t *config)
{
   int i;
   for (i = 0; i < config->num_controllers; i++)
      config->controllers[i]->ops->destroy(config->controllers[i]);
   config->num_controllers = 0;
}

bool input_config_needs_controllers(const input_config_t *config)
{
   return config->num_controllers == 0;
}

/* Configured devices may have been added or removed: every control is bound again */
static void on_devices_changed(void *user)
{
   input_config_t *const config = (input_config_t *)user;
   int i;
   for (i = 0; i < config->num_controllers; i++)
      cemu_controller_update_references(input_config_controller_state(config->controllers[i]),
                                        config->controllers[i]);
}

void input_config_register_hotplug(input_config_t *config)
{
   input_config_unregister_hotplug(config);
   config->hotplug_hook = ciface_register_devices_changed(on_devices_changed, config);
}

void input_config_unregister_hotplug(input_config_t *config)
{
   ciface_unregister_devices_changed(config->hotplug_hook);
   config->hotplug_hook = NULL;
}

void input_config_generate_textures_from(input_config_t *config, const struct ini_data *file)
{
   const char *names[INPUT_CONFIG_MAX_CONTROLLERS];
   int i;
   dit_manager_load(&config->dynamic_input_textures);
   for (i = 0; i < config->num_controllers; i++)
      names[i] = config->controllers[i]->ops->name(config->controllers[i]);
   dit_manager_generate(&config->dynamic_input_textures, file, names,
                        (size_t)config->num_controllers);
}

void input_config_generate_textures(input_config_t *config)
{
   char *const path = config_path(config->ini_name, ".ini", "");
   struct ini_data inifile;

   ini_data_init(&inifile);
   ini_data_load(&inifile, path, false);
   save_controllers(config, &inifile);
   input_config_generate_textures_from(config, &inifile);
   ini_data_free(&inifile);
   free(path);
}
