/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/ConfigLoaders/IsSettingSaveable.h"

#include "Core/Config/WiimoteSettings.h"

bool config_is_saveable(const config_key_t *at)
{
   int i;

   if (at->system != CONFIG_SYSTEM_GCPAD && at->system != CONFIG_SYSTEM_WIIPAD
         && at->system != CONFIG_SYSTEM_GCKEYBOARD)
      return true;

   /* Of those, where each Wii Remote comes from */
   for (i = 0; i < WIIMOTE_SOURCE_COUNT; i++)
   {
      if (config_key_equal(&WIIMOTE_SOURCES[i].at, at))
         return true;
   }
   return false;
}
