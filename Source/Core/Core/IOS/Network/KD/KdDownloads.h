/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_DOWNLOADS_H
#define CORE_IOS_NETWORK_KD_KD_DOWNLOADS_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"

RETRO_BEGIN_DECLS

/* nwc24dl.bin, what WiiConnect24 downloads for channels:
 * https://wiibrew.org/wiki//dev/net/kd/request
 * An entry is a file of a channel's, or up to 32 of them, its subtasks. */

#define KD_MAX_DOWNLOADS 120
#define KD_MAX_SUBTASKS 32
/* For an entry as a whole */
#define KD_NO_SUBTASK -1

/* The file, in big endian */
typedef struct kd_download_record
{
   uint32_t title_code;
   uint32_t next_time; /* in minutes since 1970, as are the others */
   uint32_t last_modified;
   uint8_t flags;
   uint8_t padding[3];
} kd_download_record_t;

typedef struct kd_download_entry
{
   uint16_t index;
   uint8_t type;
   uint8_t record_flags;
   uint32_t flags;
   uint32_t title_code; /* the lower half of the title's ID */
   uint32_t title_type; /* the upper half */
   uint32_t unknown1;
   uint16_t group_id;
   uint16_t padding1;
   uint16_t remaining_downloads;
   uint16_t error_count;
   uint16_t margin;
   uint16_t retry_frequency;
   int32_t error_code;
   uint8_t subtask_id;
   uint8_t subtask_type;
   uint16_t subtask_flags;
   uint32_t subtask_bitmask;
   uint32_t server_interval;
   uint32_t last_time;
   uint32_t subtask_times[KD_MAX_SUBTASKS];
   char url[236]; /* this and the next may lack a terminator */
   char filename[64];
   uint8_t unknown2[29];
   uint8_t uses_root_ca;
   uint16_t unknown3;
} kd_download_entry_t;

typedef struct kd_downloads_file
{
   uint32_t magic;
   uint32_t version;
   uint32_t unknown1;
   uint32_t unknown2;
   uint16_t max_subentries;
   uint16_t reserved_mailnum;
   uint16_t max_entries;
   uint8_t reserved[106];
   kd_download_record_t records[KD_MAX_DOWNLOADS];
   kd_download_entry_t entries[KD_MAX_DOWNLOADS];
} kd_downloads_file_t;

typedef struct kd_downloads
{
   nand_fs_t *nand;
   bool is_disabled; /* for there was no usable file when IOS started */
   kd_downloads_file_t file;
} kd_downloads_t;

void kd_downloads_init(kd_downloads_t *downloads, nand_fs_t *nand);
/* False when there is no usable file */
bool kd_downloads_load(kd_downloads_t *downloads);
void kd_downloads_save(const kd_downloads_t *downloads);

/* The entry the scheduler is to download at time, which is in seconds since 1970, and the subtask
 * of it: the one that waits longest. False when there is none. */
bool kd_downloads_find_due(const kd_downloads_t *downloads, uint64_t time, uint32_t *entry,
      int32_t *subtask);
/* These are for an entry below KD_MAX_DOWNLOADS */
bool kd_downloads_exists(const kd_downloads_t *downloads, uint32_t entry);
/* After a download at time, when it is due again */
void kd_downloads_set_done(kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      uint64_t time, bool succeeded);

/* Whether the file is encrypted and whether it is signed. Only a signed one has a header. */
bool kd_downloads_is_encrypted(const kd_downloads_t *downloads, uint32_t entry);
bool kd_downloads_is_signed(const kd_downloads_t *downloads, uint32_t entry);
/* The 16 bytes of the key it is encrypted with; false when the channel has none */
bool kd_downloads_key(const kd_downloads_t *downloads, uint32_t entry, uint8_t *key);

/* Where it comes from, the VFF it goes to and its name there, with room for the terminator */
#define KD_DOWNLOAD_URL_SIZE (236 + 4)
#define KD_DOWNLOAD_PATH_SIZE 48
#define KD_DOWNLOAD_NAME_SIZE (64 + 4)
void kd_downloads_url(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask, char *out);
void kd_downloads_vff_path(const kd_downloads_t *downloads, uint32_t entry, char *out);
void kd_downloads_name(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      char *out);

RETRO_END_DECLS

#endif
