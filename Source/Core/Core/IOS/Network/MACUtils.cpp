// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/MACUtils.h"

#include <cstdlib>
#include <cstring>

#include "Common/Logging/Log.h"
#include "Common/Network.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"

namespace IOS::Net
{
static void SaveMACAddress(const common_mac_address_t& mac)
{
  config_set_string(config_base_or_current(&Config::MAIN_WIRELESS_MAC.at),
                    &Config::MAIN_WIRELESS_MAC, common_mac_address_to_string(&mac).str);
  common_config_save();
}

common_mac_address_t GetMACAddress()
{
  // Parse MAC address from config, and generate a new one if it doesn't
  // exist or can't be parsed.
  char* const wireless_mac = config_get_string(&Config::MAIN_WIRELESS_MAC);

  common_mac_address_t mac;
  if (!common_string_to_mac_address(wireless_mac, std::strlen(wireless_mac), &mac))
  {
    mac = common_mac_address_generate(COMMON_MAC_CONSUMER_IOS);
    SaveMACAddress(mac);
    if (*wireless_mac)
    {
      ERROR_LOG(IOS_NET,
                "The MAC provided (%s) is invalid. We have "
                "generated another one for you.",
                common_mac_address_to_string(&mac).str);
    }
  }

  std::free(wireless_mac);

  INFO_LOG(IOS_NET, "Using MAC address: %s", common_mac_address_to_string(&mac).str);
  return mac;
}
}  // namespace IOS::Net
