/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/MacAddress.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"

common_mac_address_t ios_mac_address(void)
{
   char *const setting = config_get_string(&MAIN_WIRELESS_MAC);
   common_mac_address_text_t text;
   common_mac_address_t mac;

   if (common_string_to_mac_address(setting, strlen(setting), &mac))
   {
      text = common_mac_address_to_string(&mac);
   }
   else
   {
      mac  = common_mac_address_generate(COMMON_MAC_CONSUMER_IOS);
      text = common_mac_address_to_string(&mac);
      config_set_string(config_base_or_current(&MAIN_WIRELESS_MAC.at), &MAIN_WIRELESS_MAC,
            text.str);
      common_config_save();
      if (*setting)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "The MAC provided (%s) is invalid. We have generated another one for you.",
               setting);
   }
   free(setting);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__, "Using MAC address: %s",
         text.str);
   return mac;
}
