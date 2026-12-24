/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_VFF_H
#define CORE_IOS_NETWORK_KD_KD_VFF_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/Network/KD/KdErrors.h"

RETRO_BEGIN_DECLS

/* A VFF, a file of the NAND's at path that is a FAT disk of files. All fail while the SD card is
 * packed or unpacked. */

/* Makes or replaces the file */
kd_error_t kd_vff_write(nand_fs_t *nand, const char *path, const char *name, const void *data,
      size_t size);
/* Exactly size bytes of the file */
kd_error_t kd_vff_read(nand_fs_t *nand, const char *path, const char *name, void *data,
      size_t size);
kd_error_t kd_vff_delete(nand_fs_t *nand, const char *path, const char *name);

RETRO_END_DECLS

#endif
