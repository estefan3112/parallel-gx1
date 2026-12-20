// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/MACUtils.h"

#include <string>

#include "Common/Logging/Log.h"
#include "Common/Network.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"

namespace IOS::Net
{
static void SaveMACAddress(const common_mac_address_t& mac)
{
  Config::SetBaseOrCurrent(Config::MAIN_WIRELESS_MAC, common_mac_address_to_string(&mac).str);
  Config::Save();
}

common_mac_address_t GetMACAddress()
{
  // Parse MAC address from config, and generate a new one if it doesn't
  // exist or can't be parsed.
  std::string wireless_mac = Config::Get(Config::MAIN_WIRELESS_MAC);

  common_mac_address_t mac;
  if (!common_string_to_mac_address(wireless_mac.data(), wireless_mac.size(), &mac))
  {
    mac = common_mac_address_generate(COMMON_MAC_CONSUMER_IOS);
    SaveMACAddress(mac);
    if (!wireless_mac.empty())
    {
      ERROR_LOG(IOS_NET,
                "The MAC provided (%s) is invalid. We have "
                "generated another one for you.",
                common_mac_address_to_string(&mac).str);
    }
  }

  INFO_LOG(IOS_NET, "Using MAC address: %s", common_mac_address_to_string(&mac).str);
  return mac;
}
}  // namespace IOS::Net
