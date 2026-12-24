/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCPad.h"

static input_config_t s_config = INPUT_CONFIG_INIT("GCPadNew", "Pad", "GCPad", "Pad");

input_config_t *pad_get_config(void)
{
   return &s_config;
}

void pad_shutdown(void)
{
   input_config_deinit(&s_config);
}

void pad_initialize(void)
{
   if (input_config_needs_controllers(&s_config))
   {
      unsigned i;
      for (i = 0; i < 4; i++)
         input_config_add(&s_config, gc_pad_new(i));
   }

   input_config_register_hotplug(&s_config);

   /* Load the saved controller config */
   input_config_load(&s_config);
}

void pad_load_config(void)
{
   input_config_load(&s_config);
}

void pad_generate_dynamic_input_textures(void)
{
   input_config_generate_textures(&s_config);
}

bool pad_is_initialized(void)
{
   return !input_config_needs_controllers(&s_config);
}

GCPadStatus pad_get_status(int pad_num)
{
   return gc_pad_get_input(input_config_controller(&s_config, pad_num));
}

cemu_group_t *pad_get_group(int pad_num, enum gc_pad_group group)
{
   return gc_pad_get_group(input_config_controller(&s_config, pad_num), group);
}

void pad_rumble(int pad_num, ControlState strength)
{
   gc_pad_set_output(input_config_controller(&s_config, pad_num), strength);
}

void pad_reset_rumble(int pad_num)
{
   gc_pad_set_output(input_config_controller(&s_config, pad_num), 0.0);
}

bool pad_get_mic_button(int pad_num)
{
   (void)pad_num;
   return gc_pad_get_mic_button();
}
