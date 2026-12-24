/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_MAC_ADDRESS_H
#define CORE_IOS_NETWORK_MAC_ADDRESS_H

#include <retro_common_api.h>

#include "Common/Network.h"

RETRO_BEGIN_DECLS

/* The console's from the settings, in which one is made up when there is none or it is invalid */
common_mac_address_t ios_mac_address(void);

RETRO_END_DECLS

#endif
