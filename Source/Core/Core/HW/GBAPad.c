/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GBAPad.h"

static input_config_t s_config = INPUT_CONFIG_INIT("GBA", "Pad", "GBA", "GBA");

input_config_t *pad_get_gba_config(void)
{
   return &s_config;
}

void pad_initialize_gba(void)
{
   if (input_config_needs_controllers(&s_config))
   {
      unsigned i;
      for (i = 0; i < 4; i++)
         input_config_add(&s_config, gba_pad_new(i));
   }

   input_config_register_hotplug(&s_config);

   /* Load the saved controller config */
   input_config_load(&s_config);
}

void pad_shutdown_gba(void)
{
   input_config_deinit(&s_config);
}

void pad_load_gba_config(void)
{
   input_config_load(&s_config);
}

GCPadStatus pad_get_gba_status(int pad_num)
{
   return gba_pad_get_input(input_config_controller(&s_config, pad_num));
}

void pad_set_gba_reset(int pad_num, bool reset)
{
   gba_pad_set_reset(input_config_controller(&s_config, pad_num), reset);
}

cemu_group_t *pad_get_gba_group(int pad_num, enum gba_pad_group group)
{
   return gba_pad_get_group(input_config_controller(&s_config, pad_num), group);
}
