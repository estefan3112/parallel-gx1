/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_IP_IP_TOP_DEVICE_H
#define CORE_IOS_NETWORK_IP_IP_TOP_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/net/ip/top, the sockets of the Internet; NULL when out of memory */
ios_device_t *ios_ip_top_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
