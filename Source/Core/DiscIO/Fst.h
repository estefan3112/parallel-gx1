/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_FST_H
#define DISCIO_FST_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct disc_volume;

/* The files of a GameCube disc or a Wii partition: its file system table (FST), whose entries are
 * told by their index. The first is the root; a directory's are after it. */
typedef struct disc_fst disc_fst_t;

/* NULL when there is none, or one that is not right */
disc_fst_t *disc_fst_read(const struct disc_volume *volume, u64 partition);
void disc_fst_free(disc_fst_t *fst);

u32 disc_fst_num_entries(const disc_fst_t *fst);
bool disc_fst_is_directory(const disc_fst_t *fst, u32 index);
/* These of a file: where it is on the disc or in the partition, and its size */
u64 disc_fst_file_offset(const disc_fst_t *fst, u32 index);
u32 disc_fst_file_size(const disc_fst_t *fst, u32 index);
/* Its path in UTF-8, cut to size */
void disc_fst_path(const disc_fst_t *fst, u32 index, char *out, size_t size);

/* The file in the root directory of that name, in ASCII, of any case; 0 when there is none */
u32 disc_fst_find(const disc_fst_t *fst, const char *name);
/* The file that has the byte at offset; 0 when there is none. One thread at a time. */
u32 disc_fst_find_offset(disc_fst_t *fst, u64 offset);

RETRO_END_DECLS

#endif
