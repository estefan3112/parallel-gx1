/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Core/FifoPlayer/FifoDataFile.h"

/* The RAM sizes of a retail console, what logs before version 5 were made with */
#define FDF_MEM1_SIZE_RETAIL 0x01800000U
#define FDF_MEM2_SIZE_RETAIL 0x04000000U
#define FDF_DEFAULT_GAME_ID "00000000"

#define FDF_FLAG_IS_WII 1

#pragma pack(push, 1)

typedef struct fdf_file_header
{
   uint32_t file_id;
   uint32_t file_version;
   uint32_t min_loader_version;
   uint64_t bp_mem_offset;
   uint32_t bp_mem_size;
   uint64_t cp_mem_offset;
   uint32_t cp_mem_size;
   uint64_t xf_mem_offset;
   uint32_t xf_mem_size;
   uint64_t xf_regs_offset;
   uint32_t xf_regs_size;
   uint64_t frame_list_offset;
   uint32_t frame_count;
   uint32_t flags;
   uint64_t tex_mem_offset;
   uint32_t tex_mem_size;
   /* overridden RAM sizes; without them the player would crash with mismatched settings */
   uint32_t mem1_size;
   uint32_t mem2_size;
   char game_id[8];
   uint8_t reserved[24];
} fdf_file_header_t;

typedef struct fdf_file_frame
{
   uint64_t fifo_data_offset;
   uint32_t fifo_data_size;
   uint32_t fifo_start;
   uint32_t fifo_end;
   uint64_t memory_updates_offset;
   uint32_t num_memory_updates;
   uint8_t reserved[32];
} fdf_file_frame_t;

typedef struct fdf_file_memory_update
{
   uint32_t fifo_position;
   uint32_t address;
   uint64_t data_offset;
   uint32_t data_size;
   uint8_t type;
   uint8_t reserved[3];
} fdf_file_memory_update_t;

#pragma pack(pop)

/* the formats' sizes: a negative array size where one is not as the file has it */
typedef char fdf_header_is_128[sizeof(fdf_file_header_t) == 128 ? 1 : -1];
typedef char fdf_frame_is_64[sizeof(fdf_file_frame_t) == 64 ? 1 : -1];
typedef char fdf_update_is_24[sizeof(fdf_file_memory_update_t) == 24 ? 1 : -1];

static void fdf_fail(fdf_status_t *status, enum fdf_error error, uint32_t got,
      uint32_t expected)
{
   status->error     = error;
   status->got       = got;
   status->expected  = expected;
   status->mem1_size = 0;
   status->mem2_size = 0;
}

/* Whether [offset, offset + size) lies in a file of file_size octets */
static bool fdf_in_file(uint64_t offset, uint64_t size, uint64_t file_size)
{
   return offset <= file_size && size <= file_size - offset;
}

/* The header of the open file into out, and what the file then is from it; NULL on failure */
static fifo_data_file_t *fdf_read_header(RFILE *in, fdf_file_header_t *header,
      fdf_status_t *status)
{
   fifo_data_file_t *file;
   size_t id_length;

   if (rfile_size(in) == 0)
   {
      fdf_fail(status, FDF_ERROR_EMPTY, 0, 0);
      return NULL;
   }
   if (!rfile_read(in, header, sizeof(*header)))
   {
      fdf_fail(status, FDF_ERROR_READ, 0, 0);
      return NULL;
   }
   if (header->file_id != FDF_FILE_ID)
   {
      fdf_fail(status, FDF_ERROR_MAGIC, header->file_id, FDF_FILE_ID);
      return NULL;
   }
   if (header->min_loader_version > FDF_VERSION_NUMBER)
   {
      fdf_fail(status, FDF_ERROR_VERSION, header->min_loader_version, FDF_VERSION_NUMBER);
      return NULL;
   }

   /* overridden RAM sizes from version 5: before, a log was made with the retail ones */
   if (header->file_version < 5)
   {
      header->mem1_size = FDF_MEM1_SIZE_RETAIL;
      header->mem2_size = FDF_MEM2_SIZE_RETAIL;
   }

   file = (fifo_data_file_t*)calloc(1, sizeof(*file));
   if (!file)
   {
      fdf_fail(status, FDF_ERROR_READ, 0, 0);
      return NULL;
   }
   file->flags     = header->flags;
   file->version   = header->file_version;
   file->mem1_size = header->mem1_size;
   file->mem2_size = header->mem2_size;

   /* the game ID from version 6 */
   if (header->file_version < 6)
      memcpy(file->game_id, FDF_DEFAULT_GAME_ID, sizeof(FDF_DEFAULT_GAME_ID));
   else
   {
      for (id_length = 0; id_length < sizeof(header->game_id) && header->game_id[id_length];
            id_length++)
         ;
      memcpy(file->game_id, header->game_id, id_length);
      file->game_id[id_length] = '\0';
   }
   status->error = FDF_OK;
   return file;
}

fifo_data_file_t *fdf_load_header(const char *path, fdf_status_t *status)
{
   fdf_file_header_t header;
   fifo_data_file_t *file;
   RFILE *in = rfile_open(path, "rb");
   if (!in)
   {
      fdf_fail(status, FDF_ERROR_OPEN, 0, 0);
      return NULL;
   }
   file = fdf_read_header(in, &header, status);
   rfile_close(in);
   return file;
}

/* A register array: what the file has of it, the rest zero */
static bool fdf_read_regs(uint32_t *regs, uint32_t count, const uint8_t *data,
      uint64_t file_size, uint64_t offset, uint32_t file_count)
{
   const uint32_t n = count < file_count ? count : file_count;
   if (!fdf_in_file(offset, (uint64_t)n * sizeof(uint32_t), file_size))
      return false;
   memcpy(regs, data + offset, n * sizeof(uint32_t));
   return true;
}

/* The rest of the file, read whole into file, after its header; false where it is not whole */
static bool fdf_read_body(fifo_data_file_t *file, RFILE *in, const fdf_file_header_t *header)
{
   const uint64_t file_size = rfile_size(in);
   const uint8_t *data;
   fdf_memory_update_t *updates;
   uint64_t num_updates = 0;
   uint32_t i;

   file->file = (uint8_t*)malloc(file_size ? (size_t)file_size : 1);
   if (!file->file || !rfile_seek(in, 0, RETRO_VFS_SEEK_POSITION_START)
         || !rfile_read(in, file->file, (size_t)file_size))
      return false;
   data = file->file;

   if (!fdf_read_regs(file->bp_mem, FDF_BP_MEM_SIZE, data, file_size, header->bp_mem_offset,
            header->bp_mem_size)
         || !fdf_read_regs(file->cp_mem, FDF_CP_MEM_SIZE, data, file_size,
            header->cp_mem_offset, header->cp_mem_size)
         || !fdf_read_regs(file->xf_mem, FDF_XF_MEM_SIZE, data, file_size,
            header->xf_mem_offset, header->xf_mem_size)
         || !fdf_read_regs(file->xf_regs, FDF_XF_REGS_SIZE, data, file_size,
            header->xf_regs_offset, header->xf_regs_size))
      return false;

   /* texture memory from version 4 */
   if (file->version >= 4)
   {
      const uint32_t size = header->tex_mem_size < FDF_TEX_MEM_SIZE
         ? header->tex_mem_size : FDF_TEX_MEM_SIZE;
      if (!fdf_in_file(header->tex_mem_offset, size, file_size))
         return false;
      file->tex_mem      = data + header->tex_mem_offset;
      file->tex_mem_size = size;
   }

   /* the frames, and the number of memory updates of them all, for one block */
   if (!fdf_in_file(header->frame_list_offset,
            (uint64_t)header->frame_count * sizeof(fdf_file_frame_t), file_size))
      return false;
   for (i = 0; i < header->frame_count; ++i)
   {
      fdf_file_frame_t src;
      memcpy(&src, data + header->frame_list_offset + (uint64_t)i * sizeof(src), sizeof(src));
      if (!fdf_in_file(src.fifo_data_offset, src.fifo_data_size, file_size)
            || !fdf_in_file(src.memory_updates_offset,
               (uint64_t)src.num_memory_updates * sizeof(fdf_file_memory_update_t), file_size))
         return false;
      num_updates += src.num_memory_updates;
   }

   file->frames = (fdf_frame_t*)malloc(header->frame_count * sizeof(fdf_frame_t)
         + (size_t)num_updates * sizeof(fdf_memory_update_t) + 1);
   if (!file->frames)
      return false;
   updates = (fdf_memory_update_t*)(file->frames + header->frame_count);

   for (i = 0; i < header->frame_count; ++i)
   {
      fdf_file_frame_t src;
      fdf_frame_t *dst = &file->frames[i];
      uint32_t j;

      memcpy(&src, data + header->frame_list_offset + (uint64_t)i * sizeof(src), sizeof(src));
      dst->fifo_data          = data + src.fifo_data_offset;
      dst->fifo_data_size     = src.fifo_data_size;
      dst->fifo_start         = src.fifo_start;
      dst->fifo_end           = src.fifo_end;
      dst->memory_updates     = updates;
      dst->num_memory_updates = src.num_memory_updates;

      for (j = 0; j < src.num_memory_updates; ++j)
      {
         fdf_file_memory_update_t src_update;
         memcpy(&src_update, data + src.memory_updates_offset
               + (uint64_t)j * sizeof(src_update), sizeof(src_update));
         if (!fdf_in_file(src_update.data_offset, src_update.data_size, file_size))
            return false;
         updates->fifo_position = src_update.fifo_position;
         updates->address       = src_update.address;
         updates->data          = data + src_update.data_offset;
         updates->data_size     = src_update.data_size;
         updates->type          = src_update.type;
         updates++;
      }
      file->num_frames = i + 1;
   }
   return true;
}

fifo_data_file_t *fdf_load(const char *path, uint32_t mem1_size, uint32_t mem2_size,
      fdf_status_t *status)
{
   fdf_file_header_t header;
   fifo_data_file_t *file;
   RFILE *in = rfile_open(path, "rb");
   if (!in)
   {
      fdf_fail(status, FDF_ERROR_OPEN, 0, 0);
      return NULL;
   }
   file = fdf_read_header(in, &header, status);
   if (file && (header.mem1_size != mem1_size || header.mem2_size != mem2_size))
   {
      /* the sizes are set from the header before the hardware starts: never seen, should be */
      fdf_fail(status, FDF_ERROR_MEMORY_SIZE, 0, 0);
      status->mem1_size = header.mem1_size;
      status->mem2_size = header.mem2_size;
      fdf_free(file);
      file = NULL;
   }
   if (file && !fdf_read_body(file, in, &header))
   {
      fdf_fail(status, FDF_ERROR_READ, 0, 0);
      fdf_free(file);
      file = NULL;
   }
   rfile_close(in);
   return file;
}

static bool fdf_alert(const char *format, unsigned a, unsigned b)
{
   return common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         format, a, b);
}

void fdf_alert_load_error(const fdf_status_t *status, uint32_t mem1_size, uint32_t mem2_size)
{
   switch (status->error)
   {
      case FDF_ERROR_EMPTY:
         common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "DFF file size is 0; corrupt/incomplete file?");
         break;
      case FDF_ERROR_READ:
         common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Failed to read DFF file.");
         break;
      case FDF_ERROR_MAGIC:
         fdf_alert("DFF file magic number is incorrect: got %08x, expected %08x", status->got,
               status->expected);
         break;
      case FDF_ERROR_VERSION:
         fdf_alert("The DFF's minimum loader version (%u) exceeds the version of this FIFO Player"
               " (%u)", status->got, status->expected);
         break;
      case FDF_ERROR_MEMORY_SIZE:
         common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Emulated memory size mismatch!\n"
               "Current: MEM1 %08X (%u MiB), MEM2 %08X (%u MiB)\n"
               "DFF: MEM1 %08X (%u MiB), MEM2 %08X (%u MiB)",
               (unsigned)mem1_size, (unsigned)(mem1_size / 0x100000),
               (unsigned)mem2_size, (unsigned)(mem2_size / 0x100000),
               (unsigned)status->mem1_size, (unsigned)(status->mem1_size / 0x100000),
               (unsigned)status->mem2_size, (unsigned)(status->mem2_size / 0x100000));
         break;
      default:
         break;
   }
}

void fdf_free(fifo_data_file_t *file)
{
   if (!file)
      return;
   free(file->frames);
   free(file->file);
   free(file);
}

bool fdf_is_wii(const fifo_data_file_t *file)
{
   return (file->flags & FDF_FLAG_IS_WII) != 0;
}

bool fdf_has_broken_efb_copies(const fifo_data_file_t *file)
{
   return file->version < 2;
}
