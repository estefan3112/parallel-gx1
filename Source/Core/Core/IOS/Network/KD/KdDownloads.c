/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdDownloads.h"

#include <stdio.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/IOS/Network/KD/KdConfig.h"
#include "Core/IOS/Uids.h"

#define DOWNLOADS_PATH "/" WII_WC24CONF_DIR "/nwc24dl.bin"

#define DOWNLOADS_MAGIC 0x5763446cu /* WcDl */

/* An entry's flags */
#define FLAG_UNSIGNED 0x04u
#define FLAG_ENCRYPTED 0x08u
#define FLAG_NOT_SCHEDULED 0x20u

/* A subtask's number goes behind the name and the URL */
#define SUBTASK_FLAG_IN_NAME 0x01u
#define SUBTASK_FLAG_IN_URL 0x02u

#define SUBTASK_FLAG_DISABLED 0x200u

/* Where a channel's wc24pubk.mod has the key: after that of the signature */
#define KEY_OFFSET 512
#define KEY_SIZE 16
#define KEY_FILE_SIZE 544

#define MINUTE 60u

typedef char kd_downloads_size_check[sizeof(kd_downloads_file_t)
      == 128 + KD_MAX_DOWNLOADS * (16 + 512) ? 1 : -1];

void kd_downloads_init(kd_downloads_t *downloads, nand_fs_t *nand)
{
   memset(downloads, 0, sizeof(*downloads));
   downloads->nand = nand;
   if (kd_downloads_load(downloads))
      return;

   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "There is an error in the DL list for WC24. WiiConnect24 downloading will be unavailable "
         "for this current IOS session.");
   downloads->is_disabled = true;
   /* The next boot makes a new one. The file may be gone, as the Wii Menu reloads IOS twice. */
   nand_fs_delete(nand, IOS_PID_KD, IOS_PID_KD, DOWNLOADS_PATH);
}

bool kd_downloads_load(kd_downloads_t *downloads)
{
   kd_downloads_file_t *const file = &downloads->file;

   if (nand_fs_read_file(downloads->nand, DOWNLOADS_PATH, file, sizeof(*file))
         && common_swap32(file->magic) == DOWNLOADS_MAGIC && common_swap32(file->version) == 1)
      return true;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "Failed to read the DL list");
   return false;
}

void kd_downloads_save(const kd_downloads_t *downloads)
{
   if (!nand_fs_write_file(downloads->nand, IOS_PID_KD, IOS_PID_KD, DOWNLOADS_PATH,
            &downloads->file, sizeof(downloads->file)))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "Failed to open or write WC24 DL list file");
}

bool kd_downloads_exists(const kd_downloads_t *downloads, uint32_t entry)
{
   return downloads->file.entries[entry].title_type != 0;
}

/* Finds the first subtask that is due; false when there is none */
static bool find_due_subtask(const kd_download_entry_t *entry, uint64_t time, int32_t *subtask)
{
   int32_t i;

   if (common_swap16(entry->subtask_flags) & SUBTASK_FLAG_DISABLED)
      return false;
   for (i = 0; i < KD_MAX_SUBTASKS; i++)
   {
      const uint64_t due = ((uint64_t)common_swap32(entry->subtask_times[i])
            + common_swap32(entry->server_interval)) * MINUTE;
      if ((common_swap32(entry->subtask_bitmask) & (1u << i)) && due < time)
      {
         *subtask = i;
         return true;
      }
   }
   return false;
}

bool kd_downloads_find_due(const kd_downloads_t *downloads, uint64_t time, uint32_t *entry,
      int32_t *subtask)
{
   uint64_t earliest = UINT64_MAX;
   uint32_t i;

   *subtask = KD_NO_SUBTASK;
   for (i = 0; i < KD_MAX_DOWNLOADS; i++)
   {
      const kd_download_entry_t *const candidate = &downloads->file.entries[i];
      const uint64_t due = (uint64_t)common_swap32(downloads->file.records[i].next_time) * MINUTE;
      int32_t due_subtask = KD_NO_SUBTASK;

      if (!kd_downloads_exists(downloads, i)
            || (common_swap32(candidate->flags) & FLAG_NOT_SCHEDULED) || time < due
            || due >= earliest)
         continue;
      if (candidate->subtask_type >= 1 && candidate->subtask_type <= 4
            && !find_due_subtask(candidate, time, &due_subtask))
         continue;
      earliest = due;
      *entry   = i;
      *subtask = due_subtask;
   }
   return earliest != UINT64_MAX;
}

void kd_downloads_set_done(kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      uint64_t time, bool succeeded)
{
   kd_download_entry_t *const done = &downloads->file.entries[entry];
   uint32_t wait = common_swap16(succeeded ? done->margin : done->retry_frequency);
   uint32_t next;

   if (!succeeded && !wait)
      wait = 24 * 60;
   next = common_swap32((uint32_t)((time + wait * MINUTE) / MINUTE));
   if (subtask != KD_NO_SUBTASK)
      done->subtask_times[subtask] = next;
   downloads->file.records[entry].next_time = next;
}

bool kd_downloads_is_encrypted(const kd_downloads_t *downloads, uint32_t entry)
{
   return (common_swap32(downloads->file.entries[entry].flags) & FLAG_ENCRYPTED) != 0;
}

bool kd_downloads_is_signed(const kd_downloads_t *downloads, uint32_t entry)
{
   return (common_swap32(downloads->file.entries[entry].flags) & FLAG_UNSIGNED) == 0;
}

static void data_path(const kd_downloads_t *downloads, uint32_t entry, const char *name, char *out)
{
   const kd_download_entry_t *const of = &downloads->file.entries[entry];
   sprintf(out, "/title/%08x/%08x/data/%s", (unsigned)common_swap32(of->title_type),
         (unsigned)common_swap32(of->title_code), name);
}

bool kd_downloads_key(const kd_downloads_t *downloads, uint32_t entry, uint8_t *key)
{
   char path[KD_DOWNLOAD_PATH_SIZE];
   uint8_t file[KEY_FILE_SIZE];

   data_path(downloads, entry, "wc24pubk.mod", path);
   if (!nand_fs_read_file(downloads->nand, path, file, sizeof(file)))
      return false;
   memcpy(key, file + KEY_OFFSET, KEY_SIZE);
   return true;
}

void kd_downloads_vff_path(const kd_downloads_t *downloads, uint32_t entry, char *out)
{
   data_path(downloads, entry, "wc24dl.vff", out);
}

/* out has room for 3 more characters than the text has */
static void copy_numbered(const char *text, size_t size, const kd_download_entry_t *entry,
      uint32_t flag, int32_t subtask, char *out)
{
   kd_copy_text(text, size, out, size + 1);
   if (subtask != KD_NO_SUBTASK && (common_swap16(entry->subtask_flags) & flag))
      sprintf(out + strlen(out), ".%02d", (int)subtask);
}

void kd_downloads_url(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask, char *out)
{
   const kd_download_entry_t *const of = &downloads->file.entries[entry];
   copy_numbered(of->url, sizeof(of->url), of, SUBTASK_FLAG_IN_URL, subtask, out);
}

void kd_downloads_name(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      char *out)
{
   const kd_download_entry_t *const of = &downloads->file.entries[entry];
   copy_numbered(of->filename, sizeof(of->filename), of, SUBTASK_FLAG_IN_NAME, subtask, out);
}
