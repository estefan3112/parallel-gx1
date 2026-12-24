/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* mksdcard.c
**
** Copyright 2007, The Android Open Source Project
**
** Redistribution and use in source and binary forms, with or without
** modification, are permitted provided that the following conditions are met:
**     * Redistributions of source code must retain the above copyright
**       notice, this list of conditions and the following disclaimer.
**     * Redistributions in binary form must reproduce the above copyright
**       notice, this list of conditions and the following disclaimer in the
**       documentation and/or other materials provided with the distribution.
**     * Neither the name of Google Inc. nor the names of its contributors may
**       be used to endorse or promote products derived from this software
**       without specific prior written permission.
**
** THIS SOFTWARE IS PROVIDED BY Google Inc. ``AS IS'' AND ANY EXPRESS OR
** IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
** MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO
** EVENT SHALL Google Inc. BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
** SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
** PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
** OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
** WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
** OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
** ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* A simple and portable piece of code used to generate a blank FAT32 image file.
 * Modified for Dolphin. */

#include "Common/SDCardUtil.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

#include <streams/file_stream.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Common/Timer.h"

/* Believe me, you *don't* want to change these constants !! */
#define SD_BYTES_PER_SECTOR   512
#define SD_RESERVED_SECTORS   32
#define SD_BACKUP_BOOT_SECTOR 6
#define SD_NUM_FATS           2

/* The sectors that are not blank, one after the other in a single buffer */
#define SD_BOOT_SECTOR   0
#define SD_FSINFO_SECTOR SD_BYTES_PER_SECTOR
#define SD_FAT_HEAD      (2 * SD_BYTES_PER_SECTOR)
#define SD_SECTORS_SIZE  (3 * SD_BYTES_PER_SECTOR)

#define SD_ZEROES_SIZE (64 * 1024)

/* Blank sectors are written from here; never written to, so it takes no room in the binary */
static uint8_t sd_zeroes[SD_ZEROES_SIZE];

/* FAT is little endian on every host */
static void sd_put16(uint8_t *out, uint32_t data)
{
   out[0] = (uint8_t)data;
   out[1] = (uint8_t)(data >> 8);
}

static void sd_put32(uint8_t *out, uint32_t data)
{
   out[0] = (uint8_t)data;
   out[1] = (uint8_t)(data >> 8);
   out[2] = (uint8_t)(data >> 16);
   out[3] = (uint8_t)(data >> 24);
}

/* This is the date and time when creating the disk: the boot's */
static uint32_t sd_serial_id(void)
{
   const time_t now    = (time_t)common_date_utc();
   const struct tm *tm = gmtime(&now);
   const uint16_t lo   = (uint16_t)(tm->tm_mday + ((tm->tm_mon + 1) << 8) + (tm->tm_sec << 8));
   const uint16_t hi   = (uint16_t)(tm->tm_min + (tm->tm_hour << 8) + (tm->tm_year + 1900));

   return lo + ((uint32_t)hi << 16);
}

static uint32_t sd_sectors_per_cluster(uint64_t disk_size)
{
   const uint64_t disk_mb = disk_size / (1024 * 1024);

   if (disk_mb < 260)
      return 1;
   if (disk_mb < 8192)
      return 4;
   if (disk_mb < 16384)
      return 8;
   if (disk_mb < 32768)
      return 16;
   return 32;
}

static uint32_t sd_sectors_per_fat(uint64_t disk_size, uint32_t sectors_per_cluster)
{
   /* Weird computation from MS - see fatgen103.doc for details */
   const uint64_t divider = ((256 * sectors_per_cluster) + SD_NUM_FATS) / 2;

   disk_size -= SD_RESERVED_SECTORS * SD_BYTES_PER_SECTOR; /* Don't count 32 reserved sectors */
   disk_size /= SD_BYTES_PER_SECTOR;                       /* Disk size in sectors */

   return (uint32_t)((disk_size + (divider - 1)) / divider);
}

static void sd_boot_sector_init(uint8_t *boot, uint8_t *info, uint32_t sectors_per_disk,
                                uint32_t sectors_per_cluster, uint32_t sectors_per_fat)
{
   boot[0] = 0xeb;
   boot[1] = 0x5a;
   boot[2] = 0x90;
   memcpy(boot + 3, "MSWIN4.1", 8);
   sd_put16(boot + 0x0b, SD_BYTES_PER_SECTOR); /* Sector size */
   boot[0x0d] = (uint8_t)sectors_per_cluster;  /* Sectors per cluster */
   sd_put16(boot + 0x0e, SD_RESERVED_SECTORS); /* Reserved sectors before first FAT */
   boot[0x10] = SD_NUM_FATS;                   /* Number of FATs */
   /* 0x11: Max root directory entries for FAT12/FAT16, 0 for FAT32
    * 0x13: Total sectors, 0 to use 32-bit value at offset 0x20 */
   boot[0x15] = 0xf8; /* Media descriptor, 0xF8 == hard disk */
   /* 0x16: Sectors per FAT for FAT12/16, 0 for FAT32 */
   sd_put16(boot + 0x18, 9);                /* Sectors per track (whatever) */
   sd_put16(boot + 0x1a, 2);                /* Number of heads (whatever) */
   /* 0x1c: Hidden sectors, 0 */
   sd_put32(boot + 0x20, sectors_per_disk); /* Total sectors */

   /* Extension */
   sd_put32(boot + 0x24, sectors_per_fat); /* Sectors per FAT */
   /* 0x28: FAT flags, 0
    * 0x2a: Version, 0 */
   sd_put32(boot + 0x2c, 2);                     /* Cluster number of root directory start */
   sd_put16(boot + 0x30, 1);                     /* Sector number of FS information sector */
   sd_put16(boot + 0x32, SD_BACKUP_BOOT_SECTOR); /* Sector number of a copy of this boot sector */
   boot[0x40] = 0x80;                            /* Physical drive number */
   boot[0x42] = 0x29;                            /* Extended boot signature ?? */
   sd_put32(boot + 0x43, sd_serial_id());        /* Serial ID */
   memcpy(boot + 0x47, "DOLPHINSD", 9);          /* Volume Label, 11 octets */
   memcpy(boot + 0x52, "FAT32   ", 8);           /* FAT system type, padded with 0x20 */

   boot[SD_BYTES_PER_SECTOR - 2] = 0x55; /* Boot sector signature */
   boot[SD_BYTES_PER_SECTOR - 1] = 0xaa;

   /* FSInfo sector */
   sd_put32(info + 0, 0x41615252);
   sd_put32(info + 484, 0x61417272);
   /* Number of free clusters */
   sd_put32(info + 488, sectors_per_disk - 32 - 2 * sectors_per_fat);
   /* Next free clusters, 0-1 reserved, 2 is used for the root dir */
   sd_put32(info + 492, 3);
   sd_put32(info + 508, 0xaa550000);
}

static void sd_fat_init(uint8_t *fat)
{
   sd_put32(fat, 0x0ffffff8);     /* Reserve cluster 1, media id in low byte */
   sd_put32(fat + 4, 0x0fffffff); /* Reserve cluster 2 */
   sd_put32(fat + 8, 0x0fffffff); /* End of cluster chain for root dir */
}

static bool sd_write_sector(RFILE *file, const uint8_t *sector)
{
   return rfile_write(file, sector, SD_BYTES_PER_SECTOR);
}

/* count blank sectors */
static bool sd_write_empty(RFILE *file, uint32_t count)
{
   uint64_t left = (uint64_t)count * SD_BYTES_PER_SECTOR;

   while (left > 0)
   {
      const size_t len = left < SD_ZEROES_SIZE ? (size_t)left : SD_ZEROES_SIZE;

      if (!rfile_write(file, sd_zeroes, len))
         return false;
      left -= len;
   }
   return true;
}

/* The layout:
 *
 *  boot_sector
 *  fsinfo_sector
 *  empty
 *  backup boot sector
 *  backup fsinfo sector
 *  SD_RESERVED_SECTORS - 4 empty sectors
 *  first fat
 *  second fat
 *  zero sectors
 */
static bool sd_write_image(RFILE *file, const uint8_t *sectors, uint32_t sectors_per_disk,
                           uint32_t sectors_per_fat)
{
   unsigned i;

   if (!sd_write_sector(file, sectors + SD_BOOT_SECTOR)
       || !sd_write_sector(file, sectors + SD_FSINFO_SECTOR)
       || !sd_write_empty(file, SD_BACKUP_BOOT_SECTOR - 2)
       || !sd_write_sector(file, sectors + SD_BOOT_SECTOR)
       || !sd_write_sector(file, sectors + SD_FSINFO_SECTOR)
       || !sd_write_empty(file, SD_RESERVED_SECTORS - 2 - SD_BACKUP_BOOT_SECTOR))
      return false;

   for (i = 0; i < SD_NUM_FATS; i++)
   {
      if (!sd_write_sector(file, sectors + SD_FAT_HEAD)
          || !sd_write_empty(file, sectors_per_fat - 1))
         return false;
   }

   return sd_write_empty(file,
                         sectors_per_disk - SD_RESERVED_SECTORS - SD_NUM_FATS * sectors_per_fat);
}

bool common_sd_card_create(uint64_t disk_size_mb, const char *filename)
{
   /* Convert MB to bytes */
   const uint64_t disk_size = disk_size_mb * 1024 * 1024;
   uint8_t sectors[SD_SECTORS_SIZE];
   uint32_t sectors_per_cluster;
   uint32_t sectors_per_disk;
   uint32_t sectors_per_fat;
   RFILE *file;
   bool ok;

   if (disk_size < 0x800000 || disk_size > 0x800000000ULL)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "Trying to create SD Card image of size %" PRIu64 "MB is out of range (8MB-32GB)",
                 (uint64_t)(disk_size / (1024 * 1024)));
      return false;
   }

   /* Pretty unlikely to overflow. */
   sectors_per_disk    = (uint32_t)(disk_size / SD_BYTES_PER_SECTOR);
   sectors_per_cluster = sd_sectors_per_cluster(disk_size);
   sectors_per_fat     = sd_sectors_per_fat(disk_size, sectors_per_cluster);

   memset(sectors, 0, sizeof(sectors));
   sd_boot_sector_init(sectors + SD_BOOT_SECTOR, sectors + SD_FSINFO_SECTOR, sectors_per_disk,
                       sectors_per_cluster, sectors_per_fat);
   sd_fat_init(sectors + SD_FAT_HEAD);

   file = rfile_open(filename, "wb");
   if (!file)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "Could not create file '%s', aborting...", filename);
      return false;
   }

   ok = sd_write_image(file, sectors, sectors_per_disk, sectors_per_fat);
   rfile_close(file);
   if (ok)
      return true;

   common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
              "Could not write to '%s', aborting...", filename);
   if (filestream_delete(filename) != 0)
   {
      const common_error_string_t error = common_last_strerror();
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "Deleting '%s' failed: %s", filename, error.str);
   }
   return false;
}
