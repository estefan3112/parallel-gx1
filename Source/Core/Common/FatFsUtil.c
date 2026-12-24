/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FatFsUtil.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Does not compile if diskio.h is included first. */
#include "ff.h"
#include "diskio.h"

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Common/TimeUtil.h"
#include "Common/Timer.h"

#define FATFS_SECTOR_SIZE      512u
#define FATFS_MAX_CLUSTER_SIZE (64u * FATFS_SECTOR_SIZE)
#define FATFS_MEBIBYTE         ((uint64_t)1024 * 1024)
#define FATFS_GIBIBYTE         ((uint64_t)1024 * 1024 * 1024)

#define FATFS_LOG(level) level, COMMON_LOG_COMMON, __FILE__, __LINE__
#define FATFS_ERROR      FATFS_LOG(COMMON_LOG_LERROR)

/* The SD card image FatFs works on */
typedef struct fatfs_sd_card
{
   RFILE *image;
   bool deterministic;
} fatfs_sd_card_t;

/* FatFs keeps global state, so one user at a time. Users are rare and never overlap in
 * practice; one that finds FatFs taken gives up with an error instead of waiting. */
static retro_atomic_int_t s_fatfs_in_use;
static const common_fatfs_callbacks_t *s_callbacks;

static bool fatfs_acquire(void)
{
   if (retro_atomic_cas_int(&s_fatfs_in_use, 0, 1) != 0)
      return true;
   common_log(FATFS_ERROR, "FatFs is busy on another thread");
   return false;
}

static void fatfs_release(void)
{
   retro_atomic_store_release_int(&s_fatfs_in_use, 0);
}

static uint64_t fatfs_align_up(uint64_t value)
{
   value += FATFS_MAX_CLUSTER_SIZE - 1;
   return value - value % FATFS_MAX_CLUSTER_SIZE;
}

static int fatfs_sd_card_read(void *user, uint8_t pdrv, uint8_t *buff, uint32_t sector,
                              unsigned int count)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;
   const uint64_t offset = (uint64_t)sector * FATFS_SECTOR_SIZE;
   const size_t size     = (size_t)count * FATFS_SECTOR_SIZE;

   (void)pdrv;
   if (!rfile_seek(card->image, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START))
   {
      common_log(FATFS_ERROR, "SD image seek failed (offset=%" PRIu64 ")", offset);
      return RES_ERROR;
   }

   if (!rfile_read(card->image, buff, size))
   {
      common_log(FATFS_ERROR, "SD image read failed (offset=%" PRIu64 ", size=%" PRIu64 ")",
                 offset, (uint64_t)size);
      return RES_ERROR;
   }

   return RES_OK;
}

static int fatfs_sd_card_write(void *user, uint8_t pdrv, const uint8_t *buff, uint32_t sector,
                               unsigned int count)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;
   const uint64_t offset = (uint64_t)sector * FATFS_SECTOR_SIZE;
   const size_t size     = (size_t)count * FATFS_SECTOR_SIZE;

   (void)pdrv;
   if (!rfile_seek(card->image, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START))
   {
      common_log(FATFS_ERROR, "SD image seek failed (offset=%" PRIu64 ")", offset);
      return RES_ERROR;
   }

   if (!rfile_write(card->image, buff, size))
   {
      common_log(FATFS_ERROR, "SD image write failed (offset=%" PRIu64 ", size=%" PRIu64 ")",
                 offset, (uint64_t)size);
      return RES_ERROR;
   }

   return RES_OK;
}

static int fatfs_sd_card_ioctl(void *user, uint8_t pdrv, uint8_t cmd, void *buff)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;

   (void)pdrv;
   switch (cmd)
   {
      case CTRL_SYNC:
         return RES_OK;
      case GET_SECTOR_COUNT:
         *(LBA_t*)buff = (LBA_t)(rfile_size(card->image) / FATFS_SECTOR_SIZE);
         return RES_OK;
      default:
         common_log(FATFS_LOG(COMMON_LOG_LWARNING), "Unexpected SD image ioctl %u",
                    (unsigned)cmd);
         return RES_OK;
   }
}

static uint32_t fatfs_system_time(void)
{
   /* the boot's date */
   const time_t now = (time_t)common_date_utc();
   struct tm tm;
   uint32_t fattime = 0;

   /* zeroed, should the host fail to convert it */
   memset(&tm, 0, sizeof(tm));
   common_local_time(now, &tm);

   fattime |= (uint32_t)(tm.tm_year - 80) << 25;
   fattime |= (uint32_t)(tm.tm_mon + 1) << 21;
   fattime |= (uint32_t)tm.tm_mday << 16;
   fattime |= (uint32_t)tm.tm_hour << 11;
   fattime |= (uint32_t)tm.tm_min << 5;
   fattime |= (uint32_t)((tm.tm_sec < 59 ? tm.tm_sec : 59) >> 1);
   return fattime;
}

static uint32_t fatfs_sd_card_time(void *user)
{
   const fatfs_sd_card_t *card = (const fatfs_sd_card_t*)user;

   if (card->deterministic)
      return 0;

   return fatfs_system_time();
}

static void fatfs_sd_card_callbacks(common_fatfs_callbacks_t *callbacks, fatfs_sd_card_t *card)
{
   callbacks->disk_read   = fatfs_sd_card_read;
   callbacks->disk_write  = fatfs_sd_card_write;
   callbacks->disk_ioctl  = fatfs_sd_card_ioctl;
   callbacks->get_fattime = fatfs_sd_card_time;
   callbacks->user        = card;
}

DSTATUS disk_status(BYTE pdrv)
{
   (void)pdrv;
   return 0;
}

DSTATUS disk_initialize(BYTE pdrv)
{
   (void)pdrv;
   return 0;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
   return (DRESULT)s_callbacks->disk_read(s_callbacks->user, pdrv, buff, sector, count);
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
   return (DRESULT)s_callbacks->disk_write(s_callbacks->user, pdrv, buff, sector, count);
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
   return (DRESULT)s_callbacks->disk_ioctl(s_callbacks->user, pdrv, cmd, buff);
}

DWORD get_fattime(void)
{
   if (s_callbacks->get_fattime)
      return (DWORD)s_callbacks->get_fattime(s_callbacks->user);
   return (DWORD)fatfs_system_time();
}

#if FF_USE_LFN == 3 /* match ff.h; currently unused */
void *ff_memalloc(UINT msize)
{
   return malloc(msize);
}

void ff_memfree(void *mblock)
{
   free(mblock);
}
#endif

static const char *fatfs_error_to_string(FRESULT error_code)
{
   /* These are taken from the comment next to each value in ff.h */
   switch (error_code)
   {
      case FR_OK:
         return "Succeeded";
      case FR_DISK_ERR:
         return "A hard error occurred in the low level disk I/O layer";
      case FR_INT_ERR:
         return "Assertion failed";
      case FR_NOT_READY:
         return "The physical drive cannot work";
      case FR_NO_FILE:
         return "Could not find the file";
      case FR_NO_PATH:
         return "Could not find the path";
      case FR_INVALID_NAME:
         return "The path name format is invalid";
      case FR_DENIED:
         return "Access denied due to prohibited access or directory full";
      case FR_EXIST:
         return "Access denied due to prohibited access";
      case FR_INVALID_OBJECT:
         return "The file/directory object is invalid";
      case FR_WRITE_PROTECTED:
         return "The physical drive is write protected";
      case FR_INVALID_DRIVE:
         return "The logical drive number is invalid";
      case FR_NOT_ENABLED:
         return "The volume has no work area";
      case FR_NO_FILESYSTEM:
         return "There is no valid FAT volume";
      case FR_MKFS_ABORTED:
         return "The f_mkfs() aborted due to any problem";
      case FR_TIMEOUT:
         return "Could not get a grant to access the volume within defined period";
      case FR_LOCKED:
         return "The operation is rejected according to the file sharing policy";
      case FR_NOT_ENOUGH_CORE:
         return "LFN working buffer could not be allocated";
      case FR_TOO_MANY_OPEN_FILES:
         return "Number of open files > FF_FS_LOCK";
      case FR_INVALID_PARAMETER:
         return "Given parameter is invalid";
      default:
         break;
   }
   return "Unknown error";
}

/* How many bytes follow a UTF-8 lead byte, by its leading one bits; -1 for a byte that leads
 * nothing */
static int fatfs_utf8_trail_count(uint8_t lead)
{
   if (lead < 0x80)
      return 0;
   if ((lead & 0xe0) == 0xc0)
      return 1;
   if ((lead & 0xf0) == 0xe0)
      return 2;
   if ((lead & 0xf8) == 0xf0)
      return 3;
   return -1;
}

/* The length of a UTF-8 name in UTF-16 code units, as FatFs stores it: each invalid sequence
 * counts as one replacement character */
static size_t fatfs_utf16_length(const char *name)
{
   const uint8_t *ptr = (const uint8_t*)name;
   size_t length      = 0;

   while (*ptr)
   {
      const uint8_t lead = *ptr++;
      const int trail    = fatfs_utf8_trail_count(lead);

      length++;
      if (trail > 0)
      {
         uint32_t code_point = lead & (0x7fu >> (trail + 1));
         int remaining       = trail;

         /* a terminator is not a continuation byte either */
         for (; remaining != 0 && (*ptr & 0xc0) == 0x80; remaining--)
            code_point = (code_point << 6) | (*ptr++ & 0x3fu);

         /* a surrogate pair, for what is beyond the basic plane */
         if (remaining == 0 && trail == 3 && code_point >= 0x10000 && code_point <= 0x10ffff)
            length++;
      }
   }
   return length;
}

static bool fatfs_check_compatible(const common_fst_entry_t *entry)
{
   size_t i;

   if (!entry->is_directory)
      return true;

   if (entry->num_children > 65536)
   {
      common_log(FATFS_ERROR, "Directory %s has too many entries (%" PRIu64 ")",
                 entry->physical_name, (uint64_t)entry->num_children);
      return false;
   }

   for (i = 0; i < entry->num_children; i++)
   {
      const common_fst_entry_t *child = &entry->children[i];
      const size_t size               = fatfs_utf16_length(child->virtual_name);

      if (size > 255)
      {
         common_log(FATFS_ERROR, "Filename %s (in directory %s) is too long (%" PRIu64 ")",
                    child->virtual_name, entry->physical_name, (uint64_t)size);
         return false;
      }

      if (child->size >= 4 * FATFS_GIBIBYTE)
      {
         common_log(FATFS_ERROR, "File %s (in directory %s) is too large (%" PRIu64 ")",
                    child->virtual_name, entry->physical_name, (uint64_t)child->size);
         return false;
      }

      if (!fatfs_check_compatible(child))
         return false;
   }

   return true;
}

static uint64_t fatfs_tree_size(const common_fst_entry_t *entry)
{
   uint64_t size = 0;
   size_t i;

   if (!entry->is_directory)
      return fatfs_align_up(entry->size);

   for (i = 0; i < entry->num_children; i++)
   {
      /* For simplicity, assume that all names are LFN. */
      const uint64_t num_lfn_entries =
            (fatfs_utf16_length(entry->children[i].virtual_name) + 13 - 1) / 13;
      size += 32;
      size += num_lfn_entries * 32;
   }
   size = fatfs_align_up(size);

   for (i = 0; i < entry->num_children; i++)
      size += fatfs_tree_size(&entry->children[i]);

   return size;
}

/* The file entry describes, open in src, copied into the SD image */
static bool fatfs_pack_file(RFILE *src, const common_fst_entry_t *entry, uint8_t *tmp_buffer)
{
   FIL dst;
   FRESULT error_code;
   uint64_t src_size;
   uint64_t size;

   memset(&dst, 0, sizeof(dst));
   error_code = f_open(&dst, entry->virtual_name, FA_CREATE_ALWAYS | FA_WRITE);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to open file %s in SD image: %s", entry->physical_name,
                 fatfs_error_to_string(error_code));
      return false;
   }

   src_size = rfile_size(src);
   if (src_size != entry->size)
   {
      common_log(FATFS_ERROR,
                 "File at %s does not match previously read filesize (%" PRIu64 " != %" PRIu64
                 ")",
                 entry->physical_name, (uint64_t)entry->size, src_size);
      return false;
   }

   if (entry->size >= 4 * FATFS_GIBIBYTE)
   {
      common_log(FATFS_ERROR, "File at %s is too large to fit into FAT (%" PRIu64 " >= 4GiB)",
                 entry->physical_name, (uint64_t)entry->size);
      return false;
   }

   size = entry->size;
   while (size > 0)
   {
      const UINT chunk_size = size < FATFS_MAX_CLUSTER_SIZE ? (UINT)size : FATFS_MAX_CLUSTER_SIZE;
      UINT written_size;

      if (!rfile_read(src, tmp_buffer, chunk_size))
      {
         common_log(FATFS_ERROR, "Failed to read data from file at %s", entry->physical_name);
         return false;
      }

      error_code = f_write(&dst, tmp_buffer, chunk_size, &written_size);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to write file %s to SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }

      if (written_size != chunk_size)
      {
         common_log(FATFS_ERROR, "Failed to write bytes of file %s to SD image (%u != %u)",
                    entry->physical_name, written_size, chunk_size);
         return false;
      }

      size -= chunk_size;
   }

   error_code = f_close(&dst);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to close file %s in SD image: %s", entry->physical_name,
                 fatfs_error_to_string(error_code));
      return false;
   }

   return true;
}

static bool fatfs_pack(const common_fst_entry_t *entry, bool is_root, uint8_t *tmp_buffer)
{
   FRESULT error_code;
   size_t i;

   if (!entry->is_directory)
   {
      bool packed;
      RFILE *const src = rfile_open(entry->physical_name, "rb");

      if (!src)
      {
         common_log(FATFS_ERROR, "Failed to open file %s", entry->physical_name);
         return false;
      }

      packed = fatfs_pack_file(src, entry, tmp_buffer);
      if (!rfile_close(src) && packed)
      {
         common_log(FATFS_ERROR, "Failed to close file %s", entry->physical_name);
         return false;
      }
      return packed;
   }

   if (!is_root)
   {
      error_code = f_mkdir(entry->virtual_name);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to make directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }

      error_code = f_chdir(entry->virtual_name);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to entry directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }
   }

   for (i = 0; i < entry->num_children; i++)
   {
      if (!fatfs_pack(&entry->children[i], false, tmp_buffer))
         return false;
   }

   if (!is_root)
   {
      error_code = f_chdir("..");
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to leave directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }
   }

   return true;
}

bool common_fatfs_sync_sd_folder_to_image(uint64_t image_size)
{
   char temp_image_path[PATH_MAX_LENGTH];
   common_fst_entry_t root;
   common_fatfs_callbacks_t callbacks;
   fatfs_sd_card_t card;
   MKFS_PARM options;
   FATFS fs;
   FRESULT error_code;
   uint64_t size          = image_size;
   uint8_t *tmp_buffer    = NULL;
   bool mounted           = false;
   bool result            = false;
   const char *source_dir = common_file_user_path(D_WIISDCARDSYNCFOLDER_IDX);
   const char *image_path = common_file_user_path(F_WIISDCARDIMAGE_IDX);

   if (!*source_dir || !*image_path)
      return false;

   common_log(FATFS_LOG(COMMON_LOG_LINFO),
              "Starting SD card conversion from folder %s to file %s", source_dir, image_path);

   if (!common_file_is_directory(source_dir))
   {
      common_log(FATFS_ERROR, "%s is not a directory, not converting", source_dir);
      return false;
   }

   common_file_scan_directory_tree(source_dir, true, &root);
   if (!fatfs_check_compatible(&root))
      goto free_root;

   if (size == 0)
   {
      /* Allocate a reasonable amount of free space */
      uint64_t extra;

      size  = fatfs_tree_size(&root);
      extra = size / 2;
      if (extra < 512 * FATFS_MEBIBYTE)
         extra = 512 * FATFS_MEBIBYTE;
      else if (extra > 8 * FATFS_GIBIBYTE)
         extra = 8 * FATFS_GIBIBYTE;
      size += extra;
   }
   size = fatfs_align_up(size);

   if (!fatfs_acquire())
      goto free_root;
   card.image         = NULL;
   card.deterministic = false;
   fatfs_sd_card_callbacks(&callbacks, &card);
   s_callbacks = &callbacks;

   if (!common_file_temp_name(image_path, temp_image_path, sizeof(temp_image_path)))
      goto release;
   card.image = rfile_open(temp_image_path, "w+b");
   if (!card.image)
   {
      common_log(FATFS_ERROR, "Failed to create or overwrite SD image at %s", image_path);
      goto release;
   }

   if (!rfile_truncate(card.image, size))
   {
      common_log(FATFS_ERROR, "Failed to allocate %" PRIu64 " bytes for SD image at %s", size,
                 image_path);
      goto delete_image;
   }

   memset(&options, 0, sizeof(options));
   options.fmt     = FM_FAT32 | FM_SFD;
   options.n_fat   = 0; /* Number of FATs: automatic */
   options.align   = 1; /* Alignment of the data region (in sectors) */
   options.n_root  = 0; /* Number of root directory entries: automatic (and unused for FAT32) */
   options.au_size = 0; /* Cluster size: automatic */

   tmp_buffer = (uint8_t*)calloc(1, FATFS_MAX_CLUSTER_SIZE);
   if (!tmp_buffer)
      goto delete_image;
   error_code = f_mkfs("", &options, tmp_buffer, FATFS_MAX_CLUSTER_SIZE);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to initialize SD image filesystem: %s",
                 fatfs_error_to_string(error_code));
      goto delete_image;
   }

   memset(&fs, 0, sizeof(fs));
   error_code = f_mount(&fs, "", 0);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to mount SD image filesystem: %s",
                 fatfs_error_to_string(error_code));
      goto delete_image;
   }
   mounted = true;

   if (!fatfs_pack(&root, true, tmp_buffer))
   {
      common_log(FATFS_ERROR, "Failed to pack folder %s to SD image at %s", source_dir,
                 temp_image_path);
      goto delete_image;
   }

   /* unmount before closing the image */
   f_unmount("");
   mounted = false;

   {
      const bool closed = rfile_close(card.image);
      card.image        = NULL;
      if (!closed)
      {
         common_log(FATFS_ERROR, "Failed to close SD image at %s", temp_image_path);
         goto delete_image;
      }
   }

   if (!common_file_rename(temp_image_path, image_path))
   {
      common_log(FATFS_ERROR, "Failed to rename SD image from %s to %s", temp_image_path,
                 image_path);
      goto delete_image;
   }

   common_log(FATFS_LOG(COMMON_LOG_LINFO), "Successfully packed folder %s to SD image at %s",
              source_dir, image_path);
   result = true;

delete_image:
   if (mounted)
      f_unmount("");
   free(tmp_buffer);
   if (!result)
   {
      /* delete temp file in failure case */
      rfile_close(card.image);
      common_file_delete(temp_image_path);
   }
release:
   s_callbacks = NULL;
   fatfs_release();
free_root:
   common_fst_entry_free(&root);
   return result;
}

/* The rest of src, a file in the SD image, copied into dst, the host file at path */
static bool fatfs_unpack_file(FIL *src, RFILE *dst, const char *path, uint8_t *tmp_buffer)
{
   uint32_t size = (uint32_t)f_size(src);

   while (size > 0)
   {
      const UINT chunk_size = size < FATFS_MAX_CLUSTER_SIZE ? size : FATFS_MAX_CLUSTER_SIZE;
      UINT read_size;
      const FRESULT error_code = f_read(src, tmp_buffer, chunk_size, &read_size);

      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to read from file %s in SD image: %s", path,
                    fatfs_error_to_string(error_code));
         return false;
      }

      if (read_size != chunk_size)
      {
         common_log(FATFS_ERROR, "Failed to read bytes of file %s in SD image (%u != %u)", path,
                    read_size, chunk_size);
         return false;
      }

      if (!rfile_write(dst, tmp_buffer, chunk_size))
      {
         common_log(FATFS_ERROR, "Failed to write to file %s", path);
         return false;
      }

      size -= chunk_size;
   }
   return true;
}

/* A child's name that would leave its directory: one with a separator, or made of dots */
static bool fatfs_is_path_traversal(const char *name)
{
   if (strchr(name, '\\') || strchr(name, '/'))
      return true;
   while (*name == '.')
      name++;
   return *name == '\0';
}

static bool fatfs_unpack_one(char *path, size_t path_len, bool is_directory, const char *name,
                             uint8_t *tmp_buffer);

/* The directory FatFs is in, unpacked into the host directory at path: path is a buffer of
 * PATH_MAX_LENGTH that holds path_len characters, and is lent to the children's paths */
static bool fatfs_unpack_directory(char *path, size_t path_len, uint8_t *tmp_buffer)
{
   DIR directory;
   FILINFO entry;
   FRESULT error_code;

   memset(&directory, 0, sizeof(directory));
   error_code = f_opendir(&directory, ".");
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to open directory %s in SD image: %s", path,
                 fatfs_error_to_string(error_code));
      return false;
   }

   memset(&entry, 0, sizeof(entry));
   for (;;)
   {
      size_t name_len;
      bool unpacked;

      error_code = f_readdir(&directory, &entry);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to read directory %s in SD image: %s", path,
                    fatfs_error_to_string(error_code));
         return false;
      }

      if (entry.fname[0] == '\0')
         break;

      /* FATFS indicates entries that have neither a short nor a long filename this way.
       * These are likely corrupted file entries so just skip them. */
      if (entry.fname[0] == '?' && entry.fname[1] == '\0' && entry.altname[0] == '\0')
         continue;

      /* Check for path traversal attacks. */
      if (fatfs_is_path_traversal(entry.fname))
      {
         common_log(FATFS_ERROR,
                    "Path traversal attack detected in directory %s in SD image, child filename "
                    "is %s",
                    path, entry.fname);
         return false;
      }

      name_len = strlen(entry.fname);
      if (path_len + 1 + name_len >= PATH_MAX_LENGTH)
      {
         common_log(FATFS_ERROR, "Path of %s in directory %s in SD image is too long",
                    entry.fname, path);
         return false;
      }
      path[path_len] = '/';
      memcpy(path + path_len + 1, entry.fname, name_len + 1);
      unpacked = fatfs_unpack_one(path, path_len + 1 + name_len, (entry.fattrib & AM_DIR) != 0,
                                  entry.fname, tmp_buffer);
      path[path_len] = '\0';
      if (!unpacked)
         return false;
   }

   error_code = f_closedir(&directory);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to close directory %s in SD image: %s", path,
                 fatfs_error_to_string(error_code));
      return false;
   }

   return true;
}

/* The file or directory called name in the directory FatFs is in, unpacked to path */
static bool fatfs_unpack_one(char *path, size_t path_len, bool is_directory, const char *name,
                             uint8_t *tmp_buffer)
{
   FRESULT error_code;

   if (!is_directory)
   {
      FIL src;
      RFILE *dst;
      bool copied;

      memset(&src, 0, sizeof(src));
      error_code = f_open(&src, name, FA_READ);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to open file %s in SD image: %s", path,
                    fatfs_error_to_string(error_code));
         return false;
      }

      dst = rfile_open(path, "wb");
      if (!dst)
      {
         common_log(FATFS_ERROR, "Failed to open file %s", path);
         return false;
      }
      copied = fatfs_unpack_file(&src, dst, path, tmp_buffer);
      if (!rfile_close(dst) && copied)
      {
         common_log(FATFS_ERROR, "Failed to close file %s", path);
         return false;
      }
      if (!copied)
         return false;

      error_code = f_close(&src);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to close file %s in SD image: %s", path,
                    fatfs_error_to_string(error_code));
         return false;
      }

      return true;
   }

   if (!common_file_create_dir(path))
   {
      common_log(FATFS_ERROR, "Failed to create directory %s", path);
      return false;
   }

   error_code = f_chdir(name);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to enter directory %s in SD image: %s", path,
                 fatfs_error_to_string(error_code));
      return false;
   }

   if (!fatfs_unpack_directory(path, path_len, tmp_buffer))
      return false;

   error_code = f_chdir("..");
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to leave directory %s in SD image: %s", path,
                 fatfs_error_to_string(error_code));
      return false;
   }

   return true;
}

bool common_fatfs_sync_sd_image_to_folder(void)
{
   common_fatfs_callbacks_t callbacks;
   fatfs_sd_card_t card;
   FATFS fs;
   FRESULT error_code;
   char *paths            = NULL;
   char *target           = NULL; /* the target directory without its trailing separator */
   char *backup           = NULL;
   uint8_t *tmp_buffer    = NULL;
   size_t target_len;
   bool target_dir_exists;
   bool mounted           = false;
   bool result            = false;
   const char *image_path = common_file_user_path(F_WIISDCARDIMAGE_IDX);
   const char *target_dir = common_file_user_path(D_WIISDCARDSYNCFOLDER_IDX);

   if (!*image_path || !*target_dir)
      return false;

   if (!fatfs_acquire())
      return false;
   /* the time shouldn't matter since we're not modifying the SD image here, but initialize it
    * to something consistent just in case */
   card.image         = NULL;
   card.deterministic = true;
   fatfs_sd_card_callbacks(&callbacks, &card);
   s_callbacks = &callbacks;

   common_log(FATFS_LOG(COMMON_LOG_LINFO),
              "Starting SD card conversion from file %s to folder %s", image_path, target_dir);

   card.image = rfile_open(image_path, "r+b");
   if (!card.image)
   {
      common_log(FATFS_ERROR, "Failed to open SD image at %s", image_path);
      goto release;
   }

   memset(&fs, 0, sizeof(fs));
   error_code = f_mount(&fs, "", 0);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to mount SD image file system: %s",
                 fatfs_error_to_string(error_code));
      goto close_image;
   }
   mounted = true;

   target_len = strlen(target_dir) - 1;
   paths      = (char*)malloc(2 * PATH_MAX_LENGTH);
   tmp_buffer = (uint8_t*)calloc(1, FATFS_MAX_CLUSTER_SIZE);
   if (!paths || !tmp_buffer || target_len >= PATH_MAX_LENGTH)
      goto close_image;
   target = paths;
   backup = paths + PATH_MAX_LENGTH;
   memcpy(target, target_dir, target_len);
   target[target_len] = '\0';

   /* Most systems don't offer atomic directory renaming, so it's simpler to directly work on
    * the actual one and rollback if needed. */
   target_dir_exists = common_file_is_directory(target_dir);
   if (!common_file_temp_name(target, backup, PATH_MAX_LENGTH))
      goto close_image;

   if (target_dir_exists)
   {
      if (!common_file_rename(target, backup))
      {
         common_log(FATFS_ERROR, "Failed to move old SD folder to %s", backup);
         goto close_image;
      }
   }

   if (!fatfs_unpack_one(target, target_len, true, "", tmp_buffer))
   {
      common_log(FATFS_ERROR, "Failed to unpack SD image %s to %s", image_path, target_dir);
      target[target_len] = '\0';
      common_file_delete_dir_recursively(target);
      if (target_dir_exists)
         common_file_rename(backup, target);
      goto close_image;
   }

   /* unmount before closing the image */
   f_unmount("");
   mounted = false;

   if (target_dir_exists)
      common_file_delete_dir_recursively(backup);

   /* even if this fails the conversion has already succeeded, so we still return true */
   {
      const bool closed = rfile_close(card.image);
      card.image        = NULL;
      if (!closed)
         common_log(FATFS_ERROR, "Failed to close SD image %s", image_path);
   }

   common_log(FATFS_LOG(COMMON_LOG_LINFO), "Successfully unpacked SD image %s to %s",
              image_path, target_dir);
   result = true;

close_image:
   if (mounted)
      f_unmount("");
   free(tmp_buffer);
   free(paths);
   rfile_close(card.image);
release:
   s_callbacks = NULL;
   fatfs_release();
   return result;
}

bool common_fatfs_run(const common_fatfs_callbacks_t *callbacks, void (*function)(void *user),
                      void *user)
{
   if (!fatfs_acquire())
      return false;
   s_callbacks = callbacks;
   function(user);
   s_callbacks = NULL;
   fatfs_release();
   return true;
}
