/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_DOLPHIN_DEVICE_H
#define CORE_IOS_DOLPHIN_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/dolphin, which no console has: it tells homebrew about the emulator; NULL when out of
 * memory */
ios_device_t *ios_dolphin_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
