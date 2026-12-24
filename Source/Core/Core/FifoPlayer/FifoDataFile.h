/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_FIFOPLAYER_FIFO_DATA_FILE_H
#define CORE_FIFOPLAYER_FIFO_DATA_FILE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FDF_BP_MEM_SIZE 256
#define FDF_CP_MEM_SIZE 256
#define FDF_XF_MEM_SIZE 4096
#define FDF_XF_REGS_SIZE 88
#define FDF_TEX_MEM_SIZE (1024 * 1024)

/* A FIFO log (.dff). The data of its frames and memory updates is lent from the file, read
 * whole and kept: nothing is copied out of it to play. */

enum fdf_memory_update_type
{
   FDF_UPDATE_TEXTURE_MAP   = 0x01,
   FDF_UPDATE_XF_DATA       = 0x02,
   FDF_UPDATE_VERTEX_STREAM = 0x04,
   FDF_UPDATE_TMEM          = 0x08
};

typedef struct fdf_memory_update
{
   uint32_t fifo_position;
   uint32_t address;
   const uint8_t *data;
   uint32_t data_size;
   uint8_t type; /* enum fdf_memory_update_type */
} fdf_memory_update_t;

typedef struct fdf_frame
{
   const uint8_t *fifo_data;
   uint32_t fifo_data_size;
   uint32_t fifo_start;
   uint32_t fifo_end;
   /* sorted by fifo_position */
   const fdf_memory_update_t *memory_updates;
   uint32_t num_memory_updates;
} fdf_frame_t;

typedef struct fifo_data_file
{
   uint32_t bp_mem[FDF_BP_MEM_SIZE];
   uint32_t cp_mem[FDF_CP_MEM_SIZE];
   uint32_t xf_mem[FDF_XF_MEM_SIZE];
   uint32_t xf_regs[FDF_XF_REGS_SIZE];
   /* the RAM sizes it was made with */
   uint32_t mem1_size;
   uint32_t mem2_size;
   char game_id[9]; /* NUL-terminated; the default ID where the log has none */

   uint32_t flags;
   uint32_t version;

   /* the whole file, read once: what the frames and the texture memory lend */
   uint8_t *file;
   const uint8_t *tex_mem; /* FDF_TEX_MEM_SIZE octets at most, tex_mem_size of them */
   uint32_t tex_mem_size;
   /* the frames, then every frame's memory updates, in one block */
   fdf_frame_t *frames;
   uint32_t num_frames;
} fifo_data_file_t;

enum fdf_error
{
   FDF_OK = 0,
   FDF_ERROR_OPEN,
   FDF_ERROR_EMPTY,
   FDF_ERROR_READ,         /* short, out of bounds, or out of memory */
   FDF_ERROR_MAGIC,        /* got the file's magic, expected FDF_FILE_ID */
   FDF_ERROR_VERSION,      /* got the file's minimum loader version, expected the player's */
   FDF_ERROR_MEMORY_SIZE   /* the file's RAM sizes are not the emulated ones */
};

/* Why a load failed, and the values that tell it */
typedef struct fdf_status
{
   enum fdf_error error;
   uint32_t got;
   uint32_t expected;
   /* FDF_ERROR_MEMORY_SIZE: the RAM sizes the log was made with */
   uint32_t mem1_size;
   uint32_t mem2_size;
} fdf_status_t;

#define FDF_FILE_ID 0x0d01f1f0
#define FDF_VERSION_NUMBER 6

/* The log's header alone: its flags, version, game ID and RAM sizes; NULL on failure. */
fifo_data_file_t *fdf_load_header(const char *path, fdf_status_t *status);
/* The whole log, for RAM of mem1_size and mem2_size; NULL on failure. */
fifo_data_file_t *fdf_load(const char *path, uint32_t mem1_size, uint32_t mem2_size,
      fdf_status_t *status);
/* Tells the user why a load failed, for RAM of mem1_size and mem2_size */
void fdf_alert_load_error(const fdf_status_t *status, uint32_t mem1_size, uint32_t mem2_size);
/* NULL is let be */
void fdf_free(fifo_data_file_t *file);

bool fdf_is_wii(const fifo_data_file_t *file);
bool fdf_has_broken_efb_copies(const fifo_data_file_t *file);

#ifdef __cplusplus
}
#endif

#endif
