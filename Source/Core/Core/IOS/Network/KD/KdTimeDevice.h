/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_TIME_DEVICE_H
#define CORE_IOS_NETWORK_KD_KD_TIME_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/net/kd/time, NULL when out of memory */
ios_device_t *ios_kd_time_device_new(ios_kernel_t *kernel);
/* The seconds since 1970 in UTC, as a title set it on the device */
uint64_t ios_kd_time_utc(const ios_device_t *device);

RETRO_END_DECLS

#endif
