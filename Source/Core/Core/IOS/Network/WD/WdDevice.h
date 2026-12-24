/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_WD_WD_DEVICE_H
#define CORE_IOS_NETWORK_WD_WD_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/net/wd/command, the wireless driver, with nothing in range; NULL when out of memory */
ios_device_t *ios_wd_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
