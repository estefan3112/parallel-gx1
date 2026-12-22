/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_INPUTCONFIG_H
#define INPUTCOMMON_INPUTCONFIG_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/DynamicInputTextureManager.h"

RETRO_BEGIN_DECLS

struct ini_data;

/* A config holds a Wii Remote for each slot and the balance board at most */
#define INPUT_CONFIG_MAX_CONTROLLERS 5

/* The emulated controllers of one kind and the file their mappings live in */
typedef struct input_config
{
   /* Null when not registered */
   ciface_hook_t *hotplug_hook;
   /* Owned, the first num_controllers of them; each one an emulated controller, its ops
    * giving its controller state */
   cemu_container_t *controllers[INPUT_CONFIG_MAX_CONTROLLERS];
   int num_controllers;
   /* Literals, kept rather than copied */
   const char *ini_name;
   const char *gui_name;
   const char *profile_directory_name;
   const char *profile_key;
   dit_manager_t dynamic_input_textures;
} input_config_t;

/* A config of no controllers; static storage may use INPUT_CONFIG_INIT instead */
#define INPUT_CONFIG_INIT(ini_name, gui_name, profile_directory_name, profile_key) \
   { \
      NULL, {NULL, NULL, NULL, NULL, NULL}, 0, ini_name, gui_name, profile_directory_name, \
            profile_key, \
      { \
         NULL, 0 \
      } \
   }

void input_config_init(input_config_t *config, const char *ini_name, const char *gui_name,
                       const char *profile_directory_name, const char *profile_key);
/* Unregisters, frees the controllers and the textures' configuration */
void input_config_deinit(input_config_t *config);

/* From the game's profiles, else the config file, else the defaults: true when the file had
 * the mappings */
bool input_config_load(input_config_t *config);
void input_config_save(input_config_t *config);

/* Takes the controller over, while there is room; frees it otherwise */
void input_config_add(input_config_t *config, cemu_container_t *controller);
/* Null past the controllers */
cemu_container_t *input_config_controller(const input_config_t *config, int index);
void input_config_clear(input_config_t *config);
bool input_config_needs_controllers(const input_config_t *config);

/* Where the user's profiles of this kind are, ending in a slash; the caller frees it */
char *input_config_user_profile_directory_path(const input_config_t *config);

/* These should be used after creating all controllers and before clearing them, respectively */
void input_config_register_hotplug(input_config_t *config);
void input_config_unregister_hotplug(input_config_t *config);

void input_config_generate_textures_from(input_config_t *config, const struct ini_data *file);
void input_config_generate_textures(input_config_t *config);

/* An emulated controller's state, as its container's ops give it */
static INLINE cemu_controller_t *input_config_controller_state(cemu_container_t *controller)
{
   return controller->ops->controller(controller);
}

RETRO_END_DECLS

#endif
