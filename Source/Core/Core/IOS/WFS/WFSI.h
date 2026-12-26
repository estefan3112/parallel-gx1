/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_WFS_WFSI_H
#define CORE_IOS_WFS_WFSI_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/wfsi, which installs titles to WFS; NULL when out of memory */
ios_device_t *ios_wfsi_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
