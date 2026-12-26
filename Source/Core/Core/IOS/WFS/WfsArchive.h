/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_WFS_WFS_ARCHIVE_H
#define CORE_IOS_WFS_WFS_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The archive a title's content comes in: gathered in memory, and then taken apart. All zeroes is
 * an empty one. */
typedef struct wfs_archive
{
   uint8_t *data; /* grown by doubling */
   size_t size;
   size_t capacity;
} wfs_archive_t;

/* A file of it: its path, and its octets, which are the archive's */
typedef void (*wfs_archive_file_t)(void *user, const char *path, const uint8_t *data,
      size_t size);

/* size zeroed octets at its end, to be filled; NULL when out of memory */
uint8_t *wfs_archive_append(wfs_archive_t *archive, size_t size);
/* Calls file for each. False when there is an error in it, after those before that. */
bool wfs_archive_extract(const wfs_archive_t *archive, wfs_archive_file_t file, void *user);
void wfs_archive_free(wfs_archive_t *archive);

RETRO_END_DECLS

#endif
