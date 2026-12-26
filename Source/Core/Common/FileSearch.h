/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FILESEARCH_H
#define COMMON_FILESEARCH_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/PathList.h"

RETRO_BEGIN_DECLS

/* The paths under the directories whose names end in one of the extensions (any case), added
 * to result, which is then sorted without repeats; with no extensions, every entry. Paths use
 * '/' as the separator on every platform. */
void common_file_search(const char *const *directories, size_t directory_count,
      const char *const *exts, size_t ext_count, bool recursive, path_list_t *result);

/* One directory, one extension */
void common_file_search_one(const char *directory, const char *ext, bool recursive,
      path_list_t *result);

RETRO_END_DECLS

#endif
