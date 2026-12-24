/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCMemcard/GCMemcardRaw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Thread.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"

#define CARD_LOG(level) level, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__
#define CARD_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

#define MBIT_SIZE (1024 * 1024 / 8)
#define SYSTEM_SIZE (MEMCARD_SYSTEM_BLOCKS * MEMCARD_BLOCK_SIZE)

/* About fifteen seconds of frontend frames */
#define FLUSH_INTERVAL_FRAMES (15 * 60)

typedef struct raw_memcard
{
   memory_card_t base; /* first: the card is cast to it and back */
   /* The card, which the CPU thread writes and the flush thread writes to the file from. A block
    * that changes while it is written is marked again after, so the file has it whole the next
    * time; the last time is once the CPU thread is done with the card. */
   u8 *data;
   char *filename;
   sthread_t *flush_thread;
   u32 size;
   u32 num_blocks;
   /* One bit per block: set by the CPU thread after a change, taken by the flush thread */
   retro_atomic_int_t changed[MEMCARD_MAX_BLOCKS / 32];
   /* Flush thread: the blocks it took and has yet to write */
   u32 dirty_blocks[MEMCARD_MAX_BLOCKS / 32];
   common_flag_t flush_running;
   common_flag_t dirty;
   /* Not written to, which makes no file */
   bool blank;
} raw_memcard_t;

/* The marked blocks to the file, a run of them at a time, or the whole card */
static bool raw_memcard_write_changes(raw_memcard_t *card, RFILE *file, bool whole)
{
   u32 block, end, i;

   /* What is changed from here on is marked again and written the next time; a block stays marked
    * until it is written */
   for (i = 0; i < MEMCARD_MAX_BLOCKS / 32; i++)
      card->dirty_blocks[i] |= (u32)retro_atomic_exchange_int(&card->changed[i], 0);

   if (whole)
   {
      if (!rfile_write(file, card->data, card->size))
         return false;
      memset(card->dirty_blocks, 0, sizeof(card->dirty_blocks));
      return true;
   }

   for (block = 0; block < card->num_blocks; block = end)
   {
      const u32 offset = block * MEMCARD_BLOCK_SIZE;
      u32 length;
      if (!card->dirty_blocks[block >> 5])
      {
         end = (block | 31) + 1;
         continue;
      }
      for (end = block; end < card->num_blocks
            && (card->dirty_blocks[end >> 5] >> (end & 31)) & 1; end++) { }
      if (end == block)
      {
         end++;
         continue;
      }
      length = end * MEMCARD_BLOCK_SIZE < card->size ? (end - block) * MEMCARD_BLOCK_SIZE
         : card->size - offset;
      if (!rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START)
            || !rfile_write(file, &card->data[offset], length))
         return false;
      for (i = block; i < end; i++)
         card->dirty_blocks[i >> 5] &= ~(1u << (i & 31));
   }
   return true;
}

static void raw_memcard_flush_thread(void *data)
{
   raw_memcard_t *const card = (raw_memcard_t*)data;
   char thread_name[48];
   bool running = true;

   if (!config_get_bool(&SESSION_SAVE_DATA_WRITABLE))
      return;
   snprintf(thread_name, sizeof(thread_name), "Memcard %s flushing thread",
         exi_slot_name(card->base.slot));
   common_set_current_thread_name(thread_name);

   while (running)
   {
      RFILE *file;
      bool whole;

      /* Stopped: once more, then the end */
      running = frame_clock_wait_until(frame_clock_now() + FLUSH_INTERVAL_FRAMES,
            &card->flush_running.val);
      if (!common_flag_test_and_set(&card->dirty, false))
         continue;

      /* The file is opened each time, as it may be gone or another one by now. Only the blocks
       * that changed are written over a card of the right size. */
      file  = rfile_open(card->filename, "r+b");
      whole = !file || rfile_size(file) != card->size
         || card->size > MEMCARD_MAX_BLOCKS * MEMCARD_BLOCK_SIZE;
      if (!file)
      {
         common_file_create_full_path(card->filename);
         file = rfile_open(card->filename, "wb");
      }
      if (!file)
      {
         common_msg_alert(CARD_ALERT, "Could not write memory card file %s.\n\n"
               "It may be write protected, or its folder may be gone. Nothing more is saved to it.",
               card->filename);
         return;
      }
      if (!raw_memcard_write_changes(card, file, whole))
         common_flag_set(&card->dirty, true);
      rfile_close(file);
      if (running)
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
               "Wrote to Memory Card %c", card->base.slot == EXI_SLOT_A ? 'A' : 'B');
   }
}

memory_card_t *raw_memcard_new(exi_slot_t slot, const memcard_header_data_t *header_data)
{
   raw_memcard_t *const card = (raw_memcard_t*)calloc(1, sizeof(*card));
   const u16 size_mbits      = common_be16_get(header_data->size_mbits);
   RFILE *file;
   u32 blocks, i;

   if (!card)
      abort();
   card->base.slot       = slot;
   card->base.size_mbits = size_mbits;
   card->filename        = main_memcard_path(slot, g_core_config.region,
         size_mbits < MEMCARD_MBITS_2043 ? MEMCARD_FREE_BLOCKS(size_mbits) : 0);

   file = rfile_open(card->filename, "rb");
   if (file)
   {
      int64_t got;
      card->size            = (u32)rfile_size(file);
      card->base.size_mbits = (u16)(card->size / MBIT_SIZE);
      card->data            = (u8*)malloc(card->size ? card->size : 1);
      if (!card->data)
         card->size = 0;
      common_log(CARD_LOG(COMMON_LOG_LINFO), "Reading memory card %s", card->filename);
      got = card->size ? filestream_read(file, card->data, card->size) : 0;
      if (got < 0)
         got = 0;
      if (got < card->size)
         memset(&card->data[got], 0xff, (size_t)(card->size - got));
      rfile_close(file);
   }
   else
   {
      card->blank = true;
      card->size  = (u32)size_mbits * MBIT_SIZE;
      card->data  = card->size ? (u8*)malloc(card->size) : NULL;
      if (card->data)
      {
         memcard_format(card->data, header_data);
         memset(&card->data[SYSTEM_SIZE], 0xff, card->size - SYSTEM_SIZE);
      }
      else
         card->size = 0;
      common_log(CARD_LOG(COMMON_LOG_LINFO), "A new memory card: there is no %s",
            card->filename);
   }

   blocks           = (card->size + MEMCARD_BLOCK_SIZE - 1) / MEMCARD_BLOCK_SIZE;
   card->num_blocks = blocks < MEMCARD_MAX_BLOCKS ? blocks : MEMCARD_MAX_BLOCKS;
   for (i = 0; i < MEMCARD_MAX_BLOCKS / 32; i++)
      retro_atomic_int_init(&card->changed[i], 0);
   common_flag_init(&card->dirty, false);
   common_flag_init(&card->flush_running, true);
   card->flush_thread = sthread_create(raw_memcard_flush_thread, card);
   return &card->base;
}

void raw_memcard_free(memory_card_t *base)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   if (card->flush_thread)
   {
      common_flag_set(&card->flush_running, false);
      frame_clock_wake_all();
      common_join_thread(&card->flush_thread);
   }
   free(card->data);
   free(card->filename);
   free(card);
}

/* The blocks these bytes are in are to be written, once the bytes are in place */
static void raw_memcard_mark(raw_memcard_t *card, u32 address, u32 length)
{
   if (length)
   {
      const u32 last = (address + length - 1) / MEMCARD_BLOCK_SIZE;
      u32 block      = address / MEMCARD_BLOCK_SIZE;
      for (; block <= last && block < MEMCARD_MAX_BLOCKS; block++)
         retro_atomic_fetch_or_int(&card->changed[block >> 5], (int)(1u << (block & 31)));
   }
   card->blank = false;
   common_flag_set(&card->dirty, true);
}

static bool raw_memcard_has(const raw_memcard_t *card, u32 address, u32 length)
{
   if (length <= card->size && address <= card->size - length)
      return true;
   common_log(CARD_LOG(COMMON_LOG_LERROR), "%u bytes at %#x are not on the memory card", length,
         address);
   return false;
}

void raw_memcard_read(memory_card_t *base, u32 address, u32 length, u8 *dest)
{
   const raw_memcard_t *const card = (const raw_memcard_t*)base;
   if (raw_memcard_has(card, address, length))
      memcpy(dest, &card->data[address], length);
}

void raw_memcard_write(memory_card_t *base, u32 address, u32 length, const u8 *src)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   if (!raw_memcard_has(card, address, length))
      return;
   memcpy(&card->data[address], src, length);
   raw_memcard_mark(card, address, length);
}

void raw_memcard_clear_block(memory_card_t *base, u32 address)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   if (address % MEMCARD_BLOCK_SIZE || !raw_memcard_has(card, address, MEMCARD_BLOCK_SIZE))
      return;
   memset(&card->data[address], 0xff, MEMCARD_BLOCK_SIZE);
   raw_memcard_mark(card, address, MEMCARD_BLOCK_SIZE);
}

void raw_memcard_clear_all(memory_card_t *base)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   if (!card->size)
      return;
   memset(card->data, 0xff, card->size);
   raw_memcard_mark(card, 0, card->size);
}

void raw_memcard_take_header(memory_card_t *base, const memcard_header_data_t *header_data)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   if (card->blank && card->size)
      memcard_format(card->data, header_data);
}

void raw_memcard_do_state(memory_card_t *base, struct pointer_wrap *p)
{
   raw_memcard_t *const card = (raw_memcard_t*)base;
   u32 size                  = card->size;
   POINTER_WRAP_DO(p, card->base.slot);
   /* the card's size is the one it was made with: a state of another size is not loaded */
   POINTER_WRAP_DO(p, size);
   if (size != card->size)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, card->data, card->size);
   if (pointer_wrap_is_read(p))
      raw_memcard_mark(card, 0, card->size);
}
