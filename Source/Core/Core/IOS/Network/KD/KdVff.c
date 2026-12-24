/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdVff.h"

#include <string.h>

/* In this order */
#include "ff.h"

#include "diskio.h"

#include "Common/Align.h"
#include "Common/FatFsUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/Swap.h"

#define SECTOR_SIZE 512u

/* The start of a VFF. The disk follows, without its first sector. */
#define HEADER_SIZE 32u
#define HEADER_ENDIANNESS 4
#define HEADER_VOLUME_SIZE 8
#define HEADER_CLUSTER_SIZE 12
#define BIG_ENDIAN_MARK 0xfeffu

typedef enum vff_action
{
   VFF_WRITE,
   VFF_READ,
   VFF_DELETE
} vff_action_t;

/* What is done with a VFF */
typedef struct vff_job
{
   nand_fs_t *nand;
   const char *path;
   const char *name;
   vff_action_t action;
   union
   {
      const uint8_t *in;
      uint8_t *out;
   } data;
   size_t size;
   uint32_t fd;
   kd_error_t result;
} vff_job_t;

static void log_failure(const vff_job_t *job, const char *what, int code)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "Failed to %s %s in the VFF at %s (%d)", what, job->name, job->path, code);
}

/* The disk */

static bool seek_to(const vff_job_t *job, uint32_t sector)
{
   uint32_t offset;
   /* The first sector is not there */
   return sector != 0 && nand_fs_seek(job->nand, job->fd,
         (sector - 1) * SECTOR_SIZE + HEADER_SIZE, NAND_FS_SEEK_SET, &offset) == NAND_FS_SUCCESS;
}

static int disk_read_sectors(void *user, uint8_t drive, uint8_t *out, uint32_t sector,
      unsigned count)
{
   const vff_job_t *const job = (const vff_job_t*)user;
   uint32_t size              = 0;

   (void)drive;
   if (seek_to(job, sector)
         && nand_fs_read(job->nand, job->fd, out, count * SECTOR_SIZE, &size) == NAND_FS_SUCCESS
         && size == count * SECTOR_SIZE)
      return RES_OK;
   log_failure(job, "read a sector for", (int)sector);
   return RES_ERROR;
}

static int disk_write_sectors(void *user, uint8_t drive, const uint8_t *data, uint32_t sector,
      unsigned count)
{
   const vff_job_t *const job = (const vff_job_t*)user;
   uint32_t size              = 0;

   (void)drive;
   if (seek_to(job, sector) && nand_fs_write(job->nand, job->fd, data, count * SECTOR_SIZE, &size)
         == NAND_FS_SUCCESS)
      return RES_OK;
   log_failure(job, "write a sector for", (int)sector);
   return RES_ERROR;
}

static int disk_control(void *user, uint8_t drive, uint8_t command, void *out)
{
   const vff_job_t *const job = (const vff_job_t*)user;

   (void)drive;
   if (command == GET_SECTOR_COUNT)
   {
      nand_fs_file_status_t status = { 0, 0 };
      nand_fs_get_file_status(job->nand, job->fd, &status);
      *(LBA_t*)out = status.size / SECTOR_SIZE;
   }
   return RES_OK;
}

/* Fills in what FatFs finds in the first sector of other disks */
static bool read_header(const vff_job_t *job, FATFS *fat)
{
   uint8_t header[HEADER_SIZE];
   uint32_t volume_size;
   uint32_t cluster_size;
   uint32_t num_clusters;
   uint32_t table_size;
   uint32_t first_data;
   uint32_t size = 0;

   if (nand_fs_read(job->nand, job->fd, header, sizeof(header), &size) != NAND_FS_SUCCESS
         || size != sizeof(header))
      return false;
   volume_size  = common_read_be32(header + HEADER_VOLUME_SIZE);
   cluster_size = (uint16_t)(common_read_be16(header + HEADER_CLUSTER_SIZE) * 16);
   /* TODO: The little endian ones. These could be deleted too, for the channel to make one that is
    * big endian. */
   if (common_read_be16(header + HEADER_ENDIANNESS) != BIG_ENDIAN_MARK || !cluster_size)
      return false;

   num_clusters = (uint16_t)(volume_size / cluster_size);
   if (num_clusters < 4085)
   {
      fat->fs_type = FS_FAT12;
      table_size   = (num_clusters + 1) / 2 * 3;
   }
   else if (num_clusters < 65525)
   {
      fat->fs_type = FS_FAT16;
      table_size   = num_clusters * 2;
   }
   else
      return false;

   fat->fsize     = common_align_up_u32(table_size, cluster_size) / SECTOR_SIZE;
   fat->n_fats    = 2;
   fat->csize     = 1;
   fat->n_rootdir = 128; /* entries of 32 bytes */
   first_data     = 1 + fat->fsize * 2 + 128 / (SECTOR_SIZE / 32);
   if (num_clusters <= first_data)
      return false;
   /* The clusters there are for files */
   fat->n_fatent  = num_clusters - first_data + 2;
   fat->volbase   = 0;
   fat->fatbase   = 1;
   fat->database  = first_data;
   fat->dirbase   = fat->fatbase + fat->fsize * 2;
   fat->last_clst = 0xffffffff;
   fat->free_clst = 0xffffffff;
   fat->fsi_flag  = 0x80;
   fat->id        = 0;
   fat->cdir      = 0;
   fat->wflag     = 0;
   fat->winsect   = (LBA_t)-1;
   return true;
}

/* The files in it */

static kd_error_t write_file(const vff_job_t *job)
{
   const uint8_t *data = job->data.in;
   size_t size         = job->size;
   FIL file;
   FRESULT result;

   memset(&file, 0, sizeof(file));
   result = f_open(&file, job->name, FA_CREATE_ALWAYS | FA_WRITE);
   if (result != FR_OK)
   {
      log_failure(job, "open", (int)result);
      return KD_ERR_FILE_OPEN;
   }
   while (size > 0)
   {
      const UINT chunk = (UINT)(size < 32768 ? size : 32768);
      UINT written     = 0;
      result           = f_write(&file, data, chunk, &written);
      if (result != FR_OK || written != chunk)
      {
         log_failure(job, "write", (int)result);
         return KD_ERR_FILE_WRITE;
      }
      data += chunk;
      size -= chunk;
   }
   result = f_close(&file);
   if (result != FR_OK)
   {
      log_failure(job, "close", (int)result);
      return KD_ERR_FILE_CLOSE;
   }
   return KD_OK;
}

static kd_error_t read_file(const vff_job_t *job)
{
   UINT size = 0;
   FIL file;
   FRESULT result;

   memset(&file, 0, sizeof(file));
   result = f_open(&file, job->name, FA_READ);
   if (result != FR_OK)
   {
      log_failure(job, "open", (int)result);
      return KD_ERR_FILE_OPEN;
   }
   result = f_read(&file, job->data.out, (UINT)job->size, &size);
   if (result != FR_OK || size != job->size)
   {
      log_failure(job, "read", (int)result);
      f_close(&file);
      return KD_ERR_FILE_READ;
   }
   return f_close(&file) == FR_OK ? KD_OK : KD_ERR_FILE_CLOSE;
}

static kd_error_t delete_file(const vff_job_t *job)
{
   const FRESULT result = f_unlink(job->name);
   if (result == FR_OK)
      return KD_OK;
   log_failure(job, "delete", (int)result);
   return KD_ERR_BROKEN;
}

/* With FatFs on the VFF */
static void run_job(void *user)
{
   vff_job_t *const job = (vff_job_t*)user;
   FATFS fat;

   if (nand_fs_open(job->nand, job->path, NAND_FS_READ_WRITE, &job->fd) != NAND_FS_SUCCESS)
   {
      log_failure(job, "open the disk for", 0);
      job->result = job->action == VFF_WRITE ? KD_ERR_FILE_OPEN : KD_ERR_NOT_FOUND;
      return;
   }

   memset(&fat, 0, sizeof(fat));
   job->result = job->action == VFF_WRITE ? KD_ERR_FILE_READ : KD_ERR_BROKEN;
   if (f_mount(&fat, "", 0) == FR_OK)
   {
      if (!read_header(job, &fat))
         log_failure(job, "mount the disk for", 0);
      else if (job->action == VFF_WRITE)
         job->result = write_file(job);
      else if (job->action == VFF_READ)
         job->result = read_file(job);
      else
         job->result = delete_file(job);
      f_unmount("");
   }
   nand_fs_close(job->nand, job->fd);
}

static kd_error_t run(vff_job_t *job)
{
   common_fatfs_callbacks_t disk;

   disk.disk_read   = disk_read_sectors;
   disk.disk_write  = disk_write_sectors;
   disk.disk_ioctl  = disk_control;
   disk.get_fattime = NULL;
   disk.user        = job;
   job->result      = KD_ERR_FATAL;
   common_fatfs_run(&disk, run_job, job);
   return job->result;
}

kd_error_t kd_vff_write(nand_fs_t *nand, const char *path, const char *name, const void *data,
      size_t size)
{
   vff_job_t job;
   job.nand    = nand;
   job.path    = path;
   job.name    = name;
   job.action  = VFF_WRITE;
   job.data.in = (const uint8_t*)data;
   job.size    = size;
   return run(&job);
}

kd_error_t kd_vff_read(nand_fs_t *nand, const char *path, const char *name, void *data,
      size_t size)
{
   vff_job_t job;
   job.nand     = nand;
   job.path     = path;
   job.name     = name;
   job.action   = VFF_READ;
   job.data.out = (uint8_t*)data;
   job.size     = size;
   return run(&job);
}

kd_error_t kd_vff_delete(nand_fs_t *nand, const char *path, const char *name)
{
   vff_job_t job;
   job.nand     = nand;
   job.path     = path;
   job.name     = name;
   job.action   = VFF_DELETE;
   job.data.out = NULL;
   job.size     = 0;
   return run(&job);
}
