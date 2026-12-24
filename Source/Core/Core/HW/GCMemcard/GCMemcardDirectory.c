/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCMemcard/GCMemcardDirectory.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/shiftjis.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "Common/CommonPaths.h"
#include "Common/Event.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Thread.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/WiiNand.h"

#define CARD_LOG(level) level, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__
#define CARD_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* The card's header, for one that is not to be made up */
#define HEADER_FILE "MC_SYSTEM_AREA"
#define DELETED_SUFFIX ".deleted"

/* About a second of frontend frames without a write, before the files are written */
#define FLUSH_QUIET_FRAMES 60

/* Past this many saves, and this part of the free blocks, other games' are not loaded, for the
 * running one to have room for new ones */
#define MAX_OTHER_SAVES 112
#define RESERVED_BLOCKS(blocks) ((blocks) / 10)

/* A bit for each block of the card */
#define BLOCK_BITS_SIZE (MEMCARD_MAX_BLOCKS / 32)
#define BLOCK_BIT(bits, block) (((bits)[(block) >> 5] >> ((block) & 31)) & 1)
#define BLOCK_BIT_SET(bits, block) ((bits)[(block) >> 5] |= 1u << ((block) & 31))
#define BLOCK_BIT_CLEAR(bits, block) ((bits)[(block) >> 5] &= ~(1u << ((block) & 31)))

/* A save on the card. Its data is at the card's blocks that it uses (gci_memcard_t's blocks). */
typedef struct gci_save
{
   memcard_dentry_t entry;
   /* the blocks of data in memory, none until they are read or written */
   u16 num_save_blocks;
   u16 num_used_blocks;
   u16 used_blocks[MEMCARD_MAX_BLOCKS]; /* each on the card */
   char filename[PATH_MAX_LENGTH];
   bool dirty;
} gci_save_t;

enum
{
   JOB_IDLE,  /* the CPU thread's, its file written */
   JOB_HELD,  /* the CPU thread's, to be posted */
   JOB_POSTED /* the flush thread's to take */
};

/* A file to write or retire. The CPU thread keeps one for each save it wrote, brought up to date
 * with the blocks that changed for as long as the flush thread has not taken it, and the flush
 * thread gives it back once the file is written: the two never touch the same data. One block of
 * memory: this, room for capacity blocks of the save, and the two names. */
typedef struct gci_job
{
   mpsc_stack_node_t link; /* first: the drained chain is cast back */
   char *filename;         /* PATH_MAX_LENGTH octets */
   char *deleted_name;     /* as many, and the suffix's */
   u32 save_index;
   u32 num_blocks;
   u32 capacity;
   int state;              /* CPU thread only */
   bool retire;            /* rename to deleted_name instead of writing */
   bool failed;            /* the flush thread could not write it */
   memcard_dentry_t entry; /* the file: this, then the blocks */
   u8 tail[1];
} gci_job_t;

typedef struct gci_memcard
{
   memory_card_t base; /* first: the card is cast to it and back */
   /* The card's data, a block for each of its blocks: the system's at the start are not used */
   u8 *blocks;
   /* The block last read or written, at last_data */
   u8 *last_data;
   sthread_t *flush_thread;
   /* The frontend frame of the last block written; the flush waits for a quiet time after it */
   retro_atomic_64_t last_write_frame;
   mpsc_stack_t jobs;      /* for the flush thread */
   mpsc_stack_t done_jobs; /* on their way back */
   /* Each save's latest job, or NULL; an older one is freed once it is back */
   gci_job_t *save_jobs[MEMCARD_DIRLEN];
   common_event_t flush_trigger;
   u32 game_id;
   u32 last_block;         /* 0 for none: the header is not kept here */
   u32 num_saves;
   /* Written to while no save has it */
   u32 loose_blocks[BLOCK_BITS_SIZE];
   /* Changed since the job of the save it is in had it */
   u32 changed_blocks[BLOCK_BITS_SIZE];
   common_flag_t flush_running;
   bool last_writable;     /* the last block's save is dirty */
   memcard_header_t header;
   memcard_directory_t directories[2];
   memcard_bat_t bats[2];
   gci_save_t saves[MEMCARD_DIRLEN];
   char folder[PATH_MAX_LENGTH]; /* with a separator at the end */
} gci_memcard_t;

/* A job's entry and blocks are the file as it is written */
typedef char gci_job_file_check[offsetof(gci_job_t, tail)
   == offsetof(gci_job_t, entry) + MEMCARD_DENTRY_SIZE ? 1 : -1];

/* Names */

/* The file name of a save, "maker-game-name.gci" with what a file system does not take escaped, at
 * out: each part decoded from the card's encoding and cut at its first NUL. */
static void gci_default_filename(const memcard_dentry_t *entry, bool shift_jis, char *out,
      size_t out_size)
{
   size_t (*const decode)(char*, size_t, const char*, size_t) =
      shift_jis ? sjis_to_utf8 : cp1252_to_utf8;
   char maker[3 * sizeof(entry->makercode) + 1];
   char game[3 * sizeof(entry->gamecode) + 1];
   char file[3 * sizeof(entry->filename) + 1];
   char name[sizeof(maker) + sizeof(game) + sizeof(file) + 8];
   decode(maker, sizeof(maker), (const char*)entry->makercode, sizeof(entry->makercode));
   decode(game, sizeof(game), (const char*)entry->gamecode, sizeof(entry->gamecode));
   decode(file, sizeof(file), (const char*)entry->filename, sizeof(entry->filename));
   snprintf(name, sizeof(name), "%s-%s-%s.gci", maker, game, file);
   common_nand_escape_file_name(name, strlen(name), out, out_size);
}

/* The console takes two files for the same, and does not copy one to where the other is, when the
 * whole of their codes and names match. Here a name ends at its first NUL: games find their saves
 * whatever comes after it, and the console's menu clears that, which makes the two the same in the
 * middle of a copy and breaks it. */
static bool gci_same_identity(const memcard_dentry_t *a, const memcard_dentry_t *b)
{
   return !memcmp(a->gamecode, b->gamecode, sizeof(a->gamecode))
      && !memcmp(a->makercode, b->makercode, sizeof(a->makercode))
      && !strncmp((const char*)a->filename, (const char*)b->filename, sizeof(a->filename));
}

/* Saves */

/* The save's data block at the index, NULL when it uses none there */
static u8 *gci_save_block(const gci_memcard_t *card, const gci_save_t *save, u32 index)
{
   return index < save->num_used_blocks
      ? &card->blocks[save->used_blocks[index] * MEMCARD_BLOCK_SIZE] : NULL;
}

/* The save's data from its file, to its blocks but for the loose ones, which have it */
static bool gci_save_load(gci_memcard_t *card, gci_save_t *save)
{
   const u32 num_blocks = common_be16_get(save->entry.block_count);
   RFILE *file;
   bool ok;
   u32 i;

   if (!save->filename[0])
      return false;
   file = rfile_open(save->filename, "rb");
   if (!file)
      return false;
   common_log(CARD_LOG(COMMON_LOG_LINFO), "Reading savedata from disk for %s", save->filename);
   ok = rfile_size(file) == num_blocks * MEMCARD_BLOCK_SIZE + MEMCARD_DENTRY_SIZE
      && rfile_seek(file, MEMCARD_DENTRY_SIZE, RETRO_VFS_SEEK_POSITION_START);
   for (i = 0; ok && i < num_blocks; i++)
   {
      u8 *const block = gci_save_block(card, save, i);
      if (block && !BLOCK_BIT(card->loose_blocks, save->used_blocks[i]))
         ok = rfile_read(file, block, MEMCARD_BLOCK_SIZE);
      else
         ok = rfile_seek(file, MEMCARD_BLOCK_SIZE, RETRO_VFS_SEEK_POSITION_CURRENT);
   }
   rfile_close(file);
   if (ok)
      save->num_save_blocks = (u16)num_blocks;
   else
      common_log(CARD_LOG(COMMON_LOG_LERROR), "%s is not of the size it says, or not readable",
            save->filename);
   return ok;
}

/* The save's data is in its blocks: what the game wrote there before the save had them, and the
 * rest from its file. Without one the rest is erased, or for a file_only it is false. */
static bool gci_save_ready(gci_memcard_t *card, gci_save_t *save, bool file_only)
{
   u32 i;
   if (save->num_save_blocks)
      return true;
   if (!gci_save_load(card, save))
   {
      const u32 num_blocks = common_be16_get(save->entry.block_count);
      if (file_only)
         return false;
      for (i = 0; i < num_blocks && i < save->num_used_blocks; i++)
      {
         if (!BLOCK_BIT(card->loose_blocks, save->used_blocks[i]))
            memset(gci_save_block(card, save, i), 0xff, MEMCARD_BLOCK_SIZE);
      }
      save->num_save_blocks = (u16)num_blocks;
   }
   for (i = 0; i < save->num_used_blocks; i++)
   {
      BLOCK_BIT_SET(card->changed_blocks, save->used_blocks[i]);
      BLOCK_BIT_CLEAR(card->loose_blocks, save->used_blocks[i]);
   }
   return true;
}

/* The blocks the save uses, from the card's map in use; none where that has no whole chain, as
 * while it is yet to be written */
static void gci_save_find_blocks(gci_memcard_t *card, gci_save_t *save)
{
   const memcard_bat_t *const bat =
      &card->bats[MEMCARD_COUNTER(&card->bats[1]) > MEMCARD_COUNTER(&card->bats[0])];
   const u32 num_blocks = common_be16_get(save->entry.block_count);
   u16 block            = common_be16_get(save->entry.first_block);
   u32 count            = 0;
   while (block != 0xffff)
   {
      if (block < MEMCARD_SYSTEM_BLOCKS || block >= MEMCARD_MAX_BLOCKS
            || count == MEMCARD_MAX_BLOCKS)
      {
         common_log(CARD_LOG(COMMON_LOG_LERROR), "The block map has no whole chain for save %u",
               (unsigned)(save - card->saves));
         save->num_used_blocks = 0;
         return;
      }
      save->used_blocks[count++] = block;
      block                      = memcard_bat_next(bat, block);
   }
   save->num_used_blocks = (u16)count;
   if (count != num_blocks)
      common_msg_alert(CARD_ALERT, "Warning: Number of blocks indicated by the BAT (%u) does not "
            "match that of the loaded file header (%u)", count, num_blocks);
}

/* The card's block: a save's, a loose one, or one of the system's. NULL for a free one to read,
 * and past the card. */
static u8 *gci_memcard_block(gci_memcard_t *card, u32 block, bool writing)
{
   u8 *data;
   u32 i;

   switch (block)
   {
      case 0:
         return (u8*)&card->header;
      case 1:
      case 2:
         return (u8*)&card->directories[block - 1];
      case 3:
      case 4:
         return (u8*)&card->bats[block - 3];
      default:
         break;
   }
   if (block == card->last_block && (card->last_writable || !writing))
      return card->last_data;
   if (!card->blocks || block >= MEMCARD_MAX_BLOCKS)
      return NULL;

   for (i = 0; i < card->num_saves; i++)
   {
      gci_save_t *const save = &card->saves[i];
      u32 j;
      if (MEMCARD_DENTRY_IS_FREE(&save->entry))
         continue;
      if (!save->num_used_blocks)
         gci_save_find_blocks(card, save);
      for (j = 0; j < save->num_used_blocks && save->used_blocks[j] != block; j++) { }
      if (j == save->num_used_blocks)
         continue;
      gci_save_ready(card, save, false);
      if (writing)
         save->dirty = true;
      if (j >= save->num_save_blocks)
      {
         common_msg_alert(CARD_ALERT, "Block index (%u) is larger than the number of available "
               "blocks (%u)", j, (unsigned)save->num_save_blocks);
         return NULL;
      }
      break;
   }

   data = &card->blocks[block * MEMCARD_BLOCK_SIZE];
   if (i == card->num_saves && !BLOCK_BIT(card->loose_blocks, block))
   {
      /* No save has it. What is written there stays for the one that gets it, as on a card. */
      if (!writing)
         return NULL;
      memset(data, 0xff, MEMCARD_BLOCK_SIZE);
      BLOCK_BIT_SET(card->loose_blocks, block);
   }
   card->last_data     = data;
   card->last_block    = block;
   card->last_writable = writing;
   return data;
}

/* The directory was written: its entries to the saves */
static void gci_memcard_sync_saves(gci_memcard_t *card)
{
   const memcard_directory_t *const directory = &card->directories[
      MEMCARD_COUNTER(&card->directories[0]) <= MEMCARD_COUNTER(&card->directories[1])];
   u32 i;
   card->last_block = 0;
   for (i = 0; i < MEMCARD_DIRLEN; i++)
   {
      const memcard_dentry_t *const entry = &directory->entries[i];
      gci_save_t *const save              = &card->saves[i];
      if (!MEMCARD_DENTRY_IS_FREE(entry))
      {
         const u32 game_id = common_read_be32(entry->gamecode);
         const bool added  = i >= card->num_saves;
         while (i >= card->num_saves)
         {
            gci_save_t *const new_save = &card->saves[card->num_saves++];
            memset(&new_save->entry, 0xff, sizeof(new_save->entry));
            new_save->num_save_blocks = 0;
            new_save->num_used_blocks = 0;
            new_save->filename[0]     = '\0';
            new_save->dirty           = false;
         }
         if (!added && !memcmp(&save->entry, entry, sizeof(*entry)))
            continue;
         common_log(CARD_LOG(COMMON_LOG_LINFO), "Syncing save %#x", game_id);
         if (!MEMCARD_DENTRY_IS_FREE(&save->entry)
               && common_read_be32(save->entry.gamecode) != game_id)
            common_msg_alert(CARD_ALERT,
                  "Game overwrote with another games save. Data corruption ahead %#x, %#x",
                  common_read_be32(save->entry.gamecode), game_id);
         if (save->entry.first_block.raw != entry->first_block.raw)
         {
            save->num_used_blocks = 0;
            save->num_save_blocks = 0;
         }
         save->entry = *entry;
         save->dirty = true;
         if (!save->num_used_blocks)
            gci_save_find_blocks(card, save);
      }
      else if (i < card->num_saves && !MEMCARD_DENTRY_IS_FREE(&save->entry))
      {
         common_log(CARD_LOG(COMMON_LOG_LINFO), "Clearing and/or deleting save %#x",
               common_read_be32(save->entry.gamecode));
         memset(save->entry.gamecode, 0xff, sizeof(save->entry.gamecode));
         save->num_save_blocks = 0;
         save->num_used_blocks = 0;
         save->dirty           = true;
      }
   }
}

/* Jobs: all of it the CPU thread's but gci_memcard_write_jobs */

/* A job for the save, with room for this many blocks, in place of the one it had; NULL without
 * memory for it */
static gci_job_t *gci_job_new(gci_memcard_t *card, u32 save_index, u32 capacity)
{
   gci_job_t *const old_job = card->save_jobs[save_index];
   const size_t names       = offsetof(gci_job_t, tail) + (size_t)capacity * MEMCARD_BLOCK_SIZE;
   gci_job_t *const job     = (gci_job_t*)malloc(names + 2 * PATH_MAX_LENGTH
         + sizeof(DELETED_SUFFIX));
   if (!job)
      return NULL;
   job->filename     = (char*)job + names;
   job->filename[0]  = '\0';
   job->deleted_name = job->filename + PATH_MAX_LENGTH;
   job->save_index   = save_index;
   job->num_blocks   = 0;
   job->capacity     = capacity;
   job->state        = JOB_IDLE;
   job->retire       = false;
   job->failed       = false;
   /* one that is to be written yet is freed when it is back */
   if (old_job && old_job->state == JOB_IDLE)
      free(old_job);
   card->save_jobs[save_index] = job;
   return job;
}

/* The save's job as it is to be posted: a held one is brought up to date where it is, any other is
 * added to the list, which ends at *tail */
static bool gci_job_prepare(gci_memcard_t *card, u32 save_index, bool retire,
      mpsc_stack_node_t ***tail)
{
   const gci_save_t *const save = &card->saves[save_index];
   const u32 num_blocks         = retire ? 0 : save->num_save_blocks;
   gci_job_t *job               = card->save_jobs[save_index];
   bool whole;
   u32 i;

   /* Another one where the flush thread has it, it is for another file, or it is too small */
   if (!job || job->state == JOB_POSTED || job->capacity < num_blocks
         || (job->state == JOB_HELD && (job->retire || strcmp(job->filename, save->filename))))
   {
      job = gci_job_new(card, save_index, num_blocks);
      if (!job)
         return false;
   }

   whole           = job->num_blocks != num_blocks;
   job->num_blocks = num_blocks;
   job->retire     = retire;
   job->failed     = false;
   job->entry      = save->entry;
   strlcpy(job->filename, save->filename, PATH_MAX_LENGTH);
   for (i = 0; i < num_blocks; i++)
   {
      u8 *const dest        = &job->tail[(size_t)i * MEMCARD_BLOCK_SIZE];
      const u8 *const block = gci_save_block(card, save, i);
      if (!block)
      {
         memset(dest, 0xff, MEMCARD_BLOCK_SIZE);
         continue;
      }
      if (whole || BLOCK_BIT(card->changed_blocks, save->used_blocks[i]))
         memcpy(dest, block, MEMCARD_BLOCK_SIZE);
      BLOCK_BIT_CLEAR(card->changed_blocks, save->used_blocks[i]);
   }

   if (job->state != JOB_HELD)
   {
      job->state     = JOB_HELD;
      job->link.next = NULL;
      **tail         = &job->link;
      *tail          = &job->link.next;
   }
   return true;
}

/* Takes back the jobs the flush thread is done with; a save it could not write is dirty again */
static void gci_memcard_collect_jobs(gci_memcard_t *card)
{
   mpsc_stack_node_t *node = mpsc_stack_drain(&card->done_jobs);
   while (node)
   {
      gci_job_t *const job = (gci_job_t*)node;
      node                 = node->next;
      if (card->save_jobs[job->save_index] != job)
      {
         free(job);
         continue;
      }
      job->state = JOB_IDLE;
      if (job->failed)
         card->saves[job->save_index].dirty = true;
   }
}

/* The saves are others now: their jobs are not brought up to date any more */
static void gci_memcard_forget_jobs(gci_memcard_t *card)
{
   u32 i;
   for (i = 0; i < MEMCARD_DIRLEN; i++)
   {
      if (card->save_jobs[i] && card->save_jobs[i]->state == JOB_IDLE)
         free(card->save_jobs[i]);
      card->save_jobs[i] = NULL;
   }
}

/* Whether there is such a file, or another save is to have it */
static bool gci_memcard_name_is_taken(const gci_memcard_t *card, const gci_save_t *save)
{
   u32 i;
   for (i = 0; i < card->num_saves; i++)
   {
      if (&card->saves[i] != save && !strcmp(card->saves[i].filename, save->filename))
         return true;
   }
   return common_file_exists(save->filename);
}

/* A new save's file, by its name and no other file's */
static void gci_memcard_name_save(gci_memcard_t *card, gci_save_t *save)
{
   char *const name  = save->filename;
   const size_t size = sizeof(save->filename);
   const size_t base = strlcpy(name, card->folder, size);
   int i;
   gci_default_filename(&save->entry, common_be16_get(card->header.data.encoding) != 0,
         name + base, size - base);
   /* 0s before the ".gci", as long as there is room */
   for (i = 0; i < 10 && gci_memcard_name_is_taken(card, save); i++)
   {
      const size_t length = strlen(name);
      if (length < 4 || length + 1 >= size)
         break;
      memmove(name + length - 3, name + length - 4, 5);
      name[length - 4] = '0';
   }
   if (gci_memcard_name_is_taken(card, save))
      common_msg_alert(CARD_ALERT, "Failed to find new filename.\n%s\n will be overwritten", name);
}

/* The dirty saves to jobs for the flush thread */
static void gci_memcard_queue_saves(gci_memcard_t *card)
{
   /* The jobs that are not taken yet come back, oldest first, and are posted again in that order,
    * so of two for the same file the later one still wins */
   mpsc_stack_node_t *jobs  = mpsc_stack_reverse(mpsc_stack_drain(&card->jobs));
   mpsc_stack_node_t **tail = &jobs;
   u32 i, j;
   for (; *tail; tail = &(*tail)->next)
      ((gci_job_t*)*tail)->state = JOB_HELD;
   gci_memcard_collect_jobs(card);

   for (i = 0; i < card->num_saves; i++)
   {
      gci_save_t *const save = &card->saves[i];
      const bool is_free     = MEMCARD_DENTRY_IS_FREE(&save->entry);
      if (save->dirty && !is_free)
      {
         if (!save->num_save_blocks)
         {
            /* The save's entry is new or has changed, and its data was not read or written since.
             * It waits for that, unless its file or blocks written before the entry have it. */
            if (!save->num_used_blocks)
               gci_save_find_blocks(card, save);
            for (j = 0; j < save->num_used_blocks
                  && !BLOCK_BIT(card->loose_blocks, save->used_blocks[j]); j++) { }
            if (!save->num_used_blocks
                  || !gci_save_ready(card, save, j == save->num_used_blocks))
               continue;
         }
         if (!save->filename[0])
            gci_memcard_name_save(card, save);
         save->dirty = !gci_job_prepare(card, i, false, &tail);
      }
      else if (save->dirty && save->filename[0] && gci_job_prepare(card, i, true, &tail))
      {
         save->dirty           = false;
         save->filename[0]     = '\0';
         save->num_save_blocks = 0;
         save->num_used_blocks = 0;
      }

      /* Only the running game's saves stay in memory, all of them: some games have several and do
       * not write them at once, and those go in a state. Another's file has all of it only once
       * its job is back: until then what is here is what is read. */
      if (!is_free && !save->dirty && save->num_save_blocks
            && common_read_be32(save->entry.gamecode) != card->game_id
            && (!card->save_jobs[i] || card->save_jobs[i]->state == JOB_IDLE))
         save->num_save_blocks = 0;
   }

   while (jobs)
   {
      mpsc_stack_node_t *const next = jobs->next;
      ((gci_job_t*)jobs)->state     = JOB_POSTED;
      mpsc_stack_push(&card->jobs, jobs);
      jobs = next;
   }
}

/* The flush thread's, and once that is gone gci_memcard_free's: writes the queued jobs, the newest
 * for each file */
static void gci_memcard_write_jobs(gci_memcard_t *card)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&card->jobs));
   while (node)
   {
      gci_job_t *const job          = (gci_job_t*)node;
      mpsc_stack_node_t *const next = node->next;
      const mpsc_stack_node_t *later;
      for (later = next; later; later = later->next)
      {
         if (!strcmp(((const gci_job_t*)later)->filename, job->filename))
            break;
      }
      if (later) { }
      else if (job->retire)
      {
         strlcpy(job->deleted_name, job->filename, PATH_MAX_LENGTH);
         strlcat(job->deleted_name, DELETED_SUFFIX, PATH_MAX_LENGTH + sizeof(DELETED_SUFFIX));
         if (common_file_exists(job->deleted_name))
            common_file_delete(job->deleted_name);
         common_file_rename(job->filename, job->deleted_name);
      }
      else
      {
         /* The entry, then the blocks: replaced whole or left as it was, a save is never half
          * written */
         const int64_t size = MEMCARD_DENTRY_SIZE + (int64_t)job->num_blocks * MEMCARD_BLOCK_SIZE;
         job->failed        = !filestream_write_file_atomic(job->filename, &job->entry, size);
         if (job->failed)
            common_log(CARD_LOG(COMMON_LOG_LERROR), "Failed to save data to %s", job->filename);
      }
      mpsc_stack_push(&card->done_jobs, node);
      node = next;
   }
}

static void gci_memcard_flush_thread(void *data)
{
   gci_memcard_t *const card = (gci_memcard_t*)data;
   char thread_name[48];

   if (!config_get_bool(&SESSION_SAVE_DATA_WRITABLE))
      return;
   snprintf(thread_name, sizeof(thread_name), "Memcard %s flushing thread",
         exi_slot_name(card->base.slot));
   common_set_current_thread_name(thread_name);

   for (;;)
   {
      uint64_t quiet_from;
      common_event_wait(&card->flush_trigger);
      if (!common_flag_is_set(&card->flush_running))
         return;
      do
      {
         quiet_from = (uint64_t)retro_atomic_load_acquire_64(&card->last_write_frame);
         if (!frame_clock_wait_until(quiet_from + FLUSH_QUIET_FRAMES, &card->flush_running.val))
            return;
      } while ((uint64_t)retro_atomic_load_acquire_64(&card->last_write_frame) != quiet_from);
      gci_memcard_write_jobs(card);
   }
}

/* Loading */

/* Puts the save in the next free entry, whose filename and entry are read, on the card: false when
 * it does not go there */
static bool gci_memcard_load_save(gci_memcard_t *card)
{
   gci_save_t *const save       = &card->saves[card->num_saves];
   memcard_bat_t *const bat     = &card->bats[0];
   const u16 num_blocks         = common_be16_get(save->entry.block_count);
   const common_be16_t last     = bat->last_allocated_block;
   const common_be16_t free_was = bat->free_blocks;
   const char *problem          = NULL;
   u16 first_block              = 0;
   u32 i;

   for (i = 0; i < card->num_saves && !problem; i++)
   {
      if (gci_same_identity(&save->entry, &card->saves[i].entry))
         problem = "a save on the card has the same name";
   }
   /* The most free blocks of a card; a save has at least one */
   if (!problem && (!num_blocks || num_blocks > MEMCARD_FREE_BLOCKS(MEMCARD_MBITS_2043)))
      problem = "it is an invalid GCI";
   if (!problem)
   {
      first_block = memcard_bat_assign(bat, num_blocks);
      if (first_block == 0xffff)
         problem = "there are not enough free blocks on the card";
   }
   if (!problem)
   {
      save->entry.first_block = common_be16_make(first_block);
      gci_save_find_blocks(card, save);
      if (!save->num_used_blocks || !gci_save_load(card, save))
      {
         problem = "its data could not be read";
         /* the blocks are free again */
         memset(&bat->map[first_block - MEMCARD_SYSTEM_BLOCKS], 0, num_blocks * sizeof(u16));
         bat->last_allocated_block = last;
         bat->free_blocks          = free_was;
      }
   }
   if (problem)
   {
      common_log(CARD_LOG(COMMON_LOG_LERROR), "%s was not loaded: %s", save->filename, problem);
      return false;
   }

   memcard_lock_save(&card->header, &save->entry, gci_save_block(card, save, 0), num_blocks);
   /* The running game's saves are the ones it writes: what that takes is made now */
   if (common_read_be32(save->entry.gamecode) == card->game_id)
      gci_job_new(card, card->num_saves, num_blocks);
   card->directories[0].entries[card->num_saves++] = save->entry;
   return true;
}

/* The saves in the folder: the running game's, which are all to be there, then the others' as far
 * as there is room */
static void gci_memcard_load_saves(gci_memcard_t *card)
{
   const bool current_game_only = config_get_bool(&SESSION_GCI_FOLDER_CURRENT_GAME_ONLY);
   const int reserved_blocks    = (int)RESERVED_BLOCKS(
         MEMCARD_FREE_BLOCKS(common_be16_get(card->header.data.size_mbits)));
   bool failed                  = false;
   path_list_t filenames;
   int pass;

   path_list_init(&filenames);
   common_file_search_one(card->folder, ".gci", false, &filenames);
   for (pass = 0; pass < (current_game_only ? 1 : 2); pass++)
   {
      const u32 max_saves = pass ? MAX_OTHER_SAVES + 1 : MEMCARD_DIRLEN;
      unsigned i;
      for (i = 0; i < filenames.count && card->num_saves < max_saves; i++)
      {
         gci_save_t *const save = &card->saves[card->num_saves];
         strlcpy(save->filename, path_list_get(&filenames, i), sizeof(save->filename));
         save->num_save_blocks = 0;
         save->num_used_blocks = 0;
         if (!rfile_read_first(save->filename, &save->entry, sizeof(save->entry)))
         {
            if (!pass)
               common_log(CARD_LOG(COMMON_LOG_LERROR), "Failed to load header of %s",
                     save->filename);
            continue;
         }
         if ((common_read_be32(save->entry.gamecode) == card->game_id) != !pass)
            continue;
         if (!pass)
            failed |= !gci_memcard_load_save(card);
         else if (common_be16_get(card->bats[0].free_blocks)
               - common_be16_get(save->entry.block_count) >= reserved_blocks)
            gci_memcard_load_save(card);
      }
   }
   path_list_free(&filenames);
   if (failed)
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Warning: Save file(s) of the current game failed to load.");
}

/* The saves of the slot's raw card, if that has a file, to files in the folder */
static void gci_migrate_raw_card(const char *folder, exi_slot_t slot)
{
   char *const card_name = main_memcard_path(slot, g_core_config.region, 0);
   const size_t base     = strlen(folder);
   memcard_image_t image;
   rfile_loan_t loan;
   char *path;
   u32 i;

   if (!common_file_exists(card_name) || !rfile_loan_begin(&loan, card_name))
   {
      free(card_name);
      return;
   }
   /* a character of the name is six escaped at most */
   path = (char*)malloc(base + sizeof(memcard_dentry_t) * 6 + 16);
   if (path && memcard_image_open(&image, loan.data, loan.size))
   {
      memcpy(path, folder, base);
      for (i = 0; i < MEMCARD_DIRLEN; i++)
      {
         const memcard_dentry_t *const entry = memcard_image_save(&image, i);
         char name[sizeof(entry->makercode) + sizeof(entry->gamecode) + MEMCARD_DENTRY_STRLEN + 3];
         size_t length                       = 0;
         u16 block;
         u32 left;
         RFILE *file;
         bool ok;
         if (!entry)
            continue;

         /* the parts of the name as they are on the card, unlike a new save's */
         memcpy(name, entry->makercode, 2);
         name[2] = '-';
         memcpy(&name[3], entry->gamecode, 4);
         name[7] = '-';
         while (length < MEMCARD_DENTRY_STRLEN && entry->filename[length])
            length++;
         memcpy(&name[8], entry->filename, length);
         common_nand_escape_file_name(name, 8 + length, path + base,
               sizeof(memcard_dentry_t) * 6);
         strcat(path + base, ".gci");

         /* straight from the card, the blocks in a row at once */
         file  = rfile_open(path, "wb");
         ok    = file && rfile_write(file, entry, sizeof(*entry));
         block = common_be16_get(entry->first_block);
         left  = common_be16_get(entry->block_count);
         while (ok && left)
         {
            const u16 first = block;
            u32 count       = 0;
            do
            {
               block = memcard_bat_next(image.bat, block);
               count++;
            } while (count < left && block == first + count);
            ok    = rfile_write(file, &image.data[first * MEMCARD_BLOCK_SIZE],
                  count * MEMCARD_BLOCK_SIZE);
            left -= count;
         }
         if (!rfile_close(file) || !ok)
            common_log(CARD_LOG(COMMON_LOG_LERROR), "Failed to write %s", path);
      }
   }
   free(path);
   rfile_loan_end(&loan);
   free(card_name);
}

static void gci_copy_text(void *user, const char *value)
{
   strlcpy((char*)user, value, PATH_MAX_LENGTH);
}

/* The slot's folder, with a separator at the end, at folder: PATH_MAX_LENGTH octets */
static void gci_open_folder(char *folder, exi_slot_t slot)
{
   common_file_info_t info;
   bool migrate;

   config_read_string(&MAIN_GCI_FOLDER_PATH_OVERRIDE[slot], gci_copy_text, folder);
   migrate = !*folder;
   if (migrate)
   {
      char *const path = main_gci_folder_path(slot, g_core_config.region);
      strlcpy(folder, path, PATH_MAX_LENGTH);
      free(path);
   }

   common_file_stat(folder, &info);
   if (info.exists && !info.is_directory)
   {
      const size_t length = strlen(folder);
      char *const moved   = (char*)malloc(length + sizeof(".original"));
      if (moved)
      {
         memcpy(moved, folder, length);
         memcpy(moved + length, ".original", sizeof(".original"));
      }
      if (moved && common_file_rename(folder, moved))
      {
         common_msg_alert(CARD_ALERT, "%s was not a directory, moved to *.original", folder);
         info.exists = false;
      }
      else
         common_msg_alert(CARD_ALERT, "%s is not a directory, failed to move to *.original.\n"
               "Verify your write permissions or move the file elsewhere: nothing can be saved",
               folder);
      free(moved);
   }
   strlcat(folder, DIR_SEP, PATH_MAX_LENGTH);
   if (!info.exists)
   {
      common_file_create_full_path(folder);
      if (migrate)
         gci_migrate_raw_card(folder, slot);
   }
}

/* The game whose saves are the ones to load: the first four characters of its ID */
static u32 gci_running_game(void)
{
   char game_id[CORE_GAME_ID_SIZE];
   core_config_game_id(game_id, sizeof(game_id));
   if (strlen(game_id) < 4 || !strcmp(game_id, CORE_NO_GAME_ID)
         || core_config_title_id() == WII_SYSTEM_MENU_TITLE)
      return 0;
   return common_read_be32(game_id);
}

memory_card_t *gci_memcard_new(exi_slot_t slot, const memcard_header_data_t *header_data)
{
   gci_memcard_t *const card = (gci_memcard_t*)calloc(1, sizeof(*card));
   char *header_name;

   if (!card)
      abort();
   card->base.slot       = slot;
   card->base.size_mbits = common_be16_get(header_data->size_mbits);
   card->base.is_folder  = true;
   card->game_id         = gci_running_game();
   gci_open_folder(card->folder, slot);

   common_event_init(&card->flush_trigger);
   common_flag_init(&card->flush_running, true);
   retro_atomic_64_init(&card->last_write_frame, 0);
   mpsc_stack_init(&card->jobs);
   mpsc_stack_init(&card->done_jobs);

   memcard_header_format(&card->header, header_data);
   memcard_directory_format(&card->directories[0]);
   memcard_bat_format(&card->bats[0], card->base.size_mbits);

   card->blocks = (u8*)calloc(MEMCARD_MAX_BLOCKS, MEMCARD_BLOCK_SIZE);
   header_name  = (char*)malloc(strlen(card->folder) + sizeof(HEADER_FILE));
   if (!card->blocks || !header_name)
      common_msg_alert(CARD_ALERT, "Out of memory for the GCI folder's memory card");
   else
   {
      strcpy(header_name, card->folder);
      strcat(header_name, HEADER_FILE);
      rfile_read_first(header_name, &card->header, sizeof(card->header));
      gci_memcard_load_saves(card);
   }
   free(header_name);

   memcard_directory_fix_checksums(&card->directories[0]);
   memcard_bat_fix_checksums(&card->bats[0]);
   card->directories[1] = card->directories[0];
   card->bats[1]        = card->bats[0];
   if (card->blocks)
      card->flush_thread = sthread_create(gci_memcard_flush_thread, card);
   return &card->base;
}

void gci_memcard_free(memory_card_t *base)
{
   gci_memcard_t *const card = (gci_memcard_t*)base;
   common_flag_set(&card->flush_running, false);
   common_event_set(&card->flush_trigger);
   frame_clock_wake_all();
   if (card->flush_thread)
      common_join_thread(&card->flush_thread);

   gci_memcard_queue_saves(card);
   gci_memcard_write_jobs(card);
   gci_memcard_collect_jobs(card);
   gci_memcard_forget_jobs(card);
   common_event_free(&card->flush_trigger);
   free(card->blocks);
   free(card);
}

void gci_memcard_read(memory_card_t *base, u32 address, u32 length, u8 *dest)
{
   gci_memcard_t *const card = (gci_memcard_t*)base;
   /* most often a byte or a page more of the last block */
   if (card->last_block && address / MEMCARD_BLOCK_SIZE == card->last_block
         && length <= MEMCARD_BLOCK_SIZE - address % MEMCARD_BLOCK_SIZE)
   {
      memcpy(dest, &card->last_data[address % MEMCARD_BLOCK_SIZE], length);
      return;
   }
   while (length)
   {
      const u32 offset      = address % MEMCARD_BLOCK_SIZE;
      const u32 left        = MEMCARD_BLOCK_SIZE - offset;
      const u32 part        = length < left ? length : left;
      const u8 *const block = gci_memcard_block(card, address / MEMCARD_BLOCK_SIZE, false);
      if (block)
         memcpy(dest, &block[offset], part);
      else
         memset(dest, 0xff, part);
      address += part;
      dest    += part;
      length  -= part;
   }
}

void gci_memcard_write(memory_card_t *base, u32 address, u32 length, const u8 *src)
{
   gci_memcard_t *const card = (gci_memcard_t*)base;
   while (length)
   {
      const u32 index  = address / MEMCARD_BLOCK_SIZE;
      const u32 offset = address % MEMCARD_BLOCK_SIZE;
      const u32 left   = MEMCARD_BLOCK_SIZE - offset;
      const u32 part   = length < left ? length : left;
      u8 *const block  = gci_memcard_block(card, index, true);
      if (block)
      {
         memcpy(&block[offset], src, part);
         if (index >= MEMCARD_SYSTEM_BLOCKS)
            BLOCK_BIT_SET(card->changed_blocks, index);
         /* What comes after a directory's entries is written last, the update counter there */
         else if ((index == 1 || index == 2)
               && offset + part > offsetof(memcard_directory_t, padding))
            gci_memcard_sync_saves(card);
      }
      else
         common_log(CARD_LOG(COMMON_LOG_LERROR), "Write to block %#x, past the card", index);
      if (offset + part == MEMCARD_BLOCK_SIZE)
      {
         gci_memcard_queue_saves(card);
         /* what is written to the block again finds its save again, and makes it dirty */
         card->last_block = 0;
         retro_atomic_store_release_64(&card->last_write_frame, (int64_t)frame_clock_now());
         common_event_set(&card->flush_trigger);
      }
      address += part;
      src     += part;
      length  -= part;
   }
}

void gci_memcard_clear_block(memory_card_t *base, u32 address)
{
   gci_memcard_t *const card = (gci_memcard_t*)base;
   const u32 index           = address / MEMCARD_BLOCK_SIZE;
   u8 *const block           =
      address % MEMCARD_BLOCK_SIZE ? NULL : gci_memcard_block(card, index, true);
   if (!block)
      return;
   memset(block, 0xff, MEMCARD_BLOCK_SIZE);
   if (index >= MEMCARD_SYSTEM_BLOCKS)
      BLOCK_BIT_SET(card->changed_blocks, index);
}

/* The data blocks come before the numbers of the blocks they are kept at, so they are read where
 * they lie in the state and put in place once those are */
static void gci_save_do_state(gci_memcard_t *card, gci_save_t *save, struct pointer_wrap *p)
{
   u32 num_save_blocks = save->num_save_blocks;
   u32 num_used_blocks = save->num_used_blocks;
   u8 *data;
   u32 i;

   POINTER_WRAP_DO(p, save->entry);
   pointer_wrap_do_bool(p, &save->dirty);
   pointer_wrap_do_cstring(p, save->filename, sizeof(save->filename));

   POINTER_WRAP_DO(p, num_save_blocks);
   if (num_save_blocks > MEMCARD_MAX_BLOCKS)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   data = pointer_wrap_skip(p, num_save_blocks * MEMCARD_BLOCK_SIZE);
   if (data && p->mode == POINTER_WRAP_WRITE)
   {
      for (i = 0; i < num_save_blocks; i++)
      {
         const u8 *const block = gci_save_block(card, save, i);
         if (block)
            memcpy(&data[i * MEMCARD_BLOCK_SIZE], block, MEMCARD_BLOCK_SIZE);
         else
            memset(&data[i * MEMCARD_BLOCK_SIZE], 0xff, MEMCARD_BLOCK_SIZE);
      }
   }

   POINTER_WRAP_DO(p, num_used_blocks);
   if (num_used_blocks > MEMCARD_MAX_BLOCKS)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, save->used_blocks, num_used_blocks * sizeof(*save->used_blocks));
   if (!pointer_wrap_is_read(p))
      return;
   for (i = 0; i < num_used_blocks; i++)
   {
      if (save->used_blocks[i] >= MEMCARD_MAX_BLOCKS)
      {
         save->num_save_blocks = 0;
         save->num_used_blocks = 0;
         p->mode               = POINTER_WRAP_MEASURE;
         return;
      }
   }
   save->num_save_blocks = (u16)num_save_blocks;
   save->num_used_blocks = (u16)num_used_blocks;
   for (i = 0; data && i < num_save_blocks && i < num_used_blocks; i++)
      memcpy(gci_save_block(card, save, i), &data[i * MEMCARD_BLOCK_SIZE], MEMCARD_BLOCK_SIZE);
}

void gci_memcard_do_state(memory_card_t *base, struct pointer_wrap *p)
{
   gci_memcard_t *const card = (gci_memcard_t*)base;
   u32 num_saves             = card->num_saves;
   u32 i;
   card->last_block = 0;
   pointer_wrap_do_cstring(p, card->folder, sizeof(card->folder));
   POINTER_WRAP_DO(p, card->header);
   POINTER_WRAP_DO(p, card->directories);
   POINTER_WRAP_DO(p, card->bats);
   POINTER_WRAP_DO(p, num_saves);
   if (num_saves > MEMCARD_DIRLEN || !card->blocks)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   for (i = 0; i < num_saves; i++)
      gci_save_do_state(card, &card->saves[i], p);
   if (pointer_wrap_is_read(p))
   {
      card->num_saves = num_saves;
      gci_memcard_forget_jobs(card);
   }
}
