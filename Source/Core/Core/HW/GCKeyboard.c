/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCKeyboard.h"

static input_config_t s_config = INPUT_CONFIG_INIT("GCKeyNew", "Keyboard", "GCKey", "GCKey");

input_config_t *keyboard_get_config(void)
{
   return &s_config;
}

void keyboard_shutdown(void)
{
   input_config_deinit(&s_config);
}

void keyboard_initialize(void)
{
   if (input_config_needs_controllers(&s_config))
   {
      unsigned i;
      for (i = 0; i < 4; i++)
         input_config_add(&s_config, gc_keyboard_new(i));
   }

   input_config_register_hotplug(&s_config);

   /* Load the saved controller config */
   input_config_load(&s_config);
}

void keyboard_load_config(void)
{
   input_config_load(&s_config);
}

void keyboard_generate_dynamic_input_textures(void)
{
   input_config_generate_textures(&s_config);
}

cemu_group_t *keyboard_get_group(int port, enum gc_keyboard_group group)
{
   return gc_keyboard_get_group(input_config_controller(&s_config, port), group);
}

KeyboardStatus keyboard_get_status(int port)
{
   return gc_keyboard_get_input(input_config_controller(&s_config, port));
}
