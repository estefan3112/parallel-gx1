/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_FS_FS_DEVICE_H
#define CORE_IOS_FS_FS_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/fs and the files on the NAND, over the kernel's file system (FsCore.h); NULL when out of
 * memory */
ios_device_t *ios_fs_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
