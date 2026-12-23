/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/ConfigLoaders/IsSettingSaveable.h"

#include <stddef.h>

bool config_is_saveable(const config_key_t *at)
{
   /* where each Wii Remote comes from */
   static const config_key_t saveable[] = {
      {CONFIG_SYSTEM_WIIPAD, "Wiimote1", "Source"},
      {CONFIG_SYSTEM_WIIPAD, "Wiimote2", "Source"},
      {CONFIG_SYSTEM_WIIPAD, "Wiimote3", "Source"},
      {CONFIG_SYSTEM_WIIPAD, "Wiimote4", "Source"},
      {CONFIG_SYSTEM_WIIPAD, "BalanceBoard", "Source"}
   };
   size_t i;

   if (at->system != CONFIG_SYSTEM_GCPAD && at->system != CONFIG_SYSTEM_WIIPAD
         && at->system != CONFIG_SYSTEM_GCKEYBOARD)
      return true;

   for (i = 0; i < sizeof(saveable) / sizeof(saveable[0]); i++)
   {
      if (config_key_equal(&saveable[i], at))
         return true;
   }
   return false;
}
