/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_SDIO_SDIO_DEVICE_H
#define CORE_IOS_SDIO_SDIO_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/sdio/slot0, the SD card in the front, which is an image; NULL when out of memory */
ios_device_t *ios_sdio_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
