/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_WFS_WFSSRV_H
#define CORE_IOS_WFS_WFSSRV_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* WFS, the file system of titles that install to a USB drive, is a folder of the host's */

enum
{
   WFS_EINVAL = -10003,        /* Invalid argument. */
   WFS_EBADFD = -10026,        /* Invalid file descriptor. */
   WFS_EEXIST = -10027,        /* File already exists. */
   WFS_ENOENT = -10028,        /* No such file or directory. */
   WFS_FILE_IS_OPENED = -10032 /* Cannot perform operation on an opened file. */
};

/* Room for a path on it: requests have at most 510 characters for one */
#define WFS_PATH_SIZE 512

/* A path of the host's */
typedef struct wfs_native_path
{
   char path[PATH_MAX_LENGTH];
} wfs_native_path_t;

/* Where path is on the host, in native; empty, which no file has, when it does not fit */
const char *wfs_native_path(const char *path, wfs_native_path_t *native);

/* The string at address in the console's memory: of at most size octets, or null terminated where
 * size is 0. False, with out empty, when it does not fit. */
bool wfs_guest_string(const memory_manager_t *memory, uint32_t address, size_t size, char *out,
      size_t out_size);

/* /dev/usb/wfssrv; NULL when out of memory */
ios_device_t *ios_wfssrv_device_new(ios_kernel_t *kernel);
/* What ~ is in its paths */
void ios_wfssrv_set_home(ios_device_t *device, const char *path);

RETRO_END_DECLS

#endif
