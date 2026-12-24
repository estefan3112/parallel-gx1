/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_BT_INFO_H
#define CORE_IOS_USB_BLUETOOTH_BT_INFO_H

#include <retro_common_api.h>

#include "Core/SysConf.h"

RETRO_BEGIN_DECLS

/* The Wii Remotes a SYSCONF knows, its BT.DINF, which the emulated Bluetooth writes its own over:
 * kept in a file until they are put back. A backup there is stays. */
void bt_info_back_up(const sysconf_t* conf);
void bt_info_restore(sysconf_t* conf);

RETRO_END_DECLS

#endif
