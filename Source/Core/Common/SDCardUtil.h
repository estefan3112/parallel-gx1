/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_SD_CARD_UTIL_H
#define COMMON_SD_CARD_UTIL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Makes a blank FAT32 image of disk_size_mb megabytes (8 to 32768) at filename; false, with no
 * file left behind, when the size is out of range or the image cannot be written. */
bool common_sd_card_create(uint64_t disk_size_mb, const char *filename);

RETRO_END_DECLS

#endif
