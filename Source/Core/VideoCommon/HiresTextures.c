/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/HiresTextures.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/Flag.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/Quiesce.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"
#include "Core/ConfigManager.h"
#include "Core/SystemC.h"
#include "VideoCommon/CustomTexture.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"

#define NAME_PREFIX "tex1_"
#define ARBITRARY_SUFFIX "_arb"
/* A full name and its terminator (TEXTURE_NAME_SIZE) */
#define NAME_SIZE 96
#define NUM_WORKERS 2
#define NO_TEXTURE 0xffffffffu

/* What a texture's load field says: who may touch loaded */
enum
{
   LOAD_IDLE,   /* the video thread */
   LOAD_WANTED, /* the first worker to take it */
   LOAD_TAKEN   /* that worker, until it is on s_done; then the video thread */
};

/* The lists a texture can be in, the one asked for last first */
enum
{
   LIST_USED,
   LIST_PENDING, /* waiting to be loaded */
   NUM_LISTS
};

struct hires_texture
{
   mpsc_stack_node_t done; /* first: s_done's chain is cast back */

   /* The file's name less "_arb" and the extension, and its path; one allocation with this */
   const char *name;
   const char *path;
   bool has_arbitrary_mipmaps;

   /* The video thread's */
   bool failed;
   bool listed[NUM_LISTS];
   struct custom_texture *data;
   struct hires_texture *prev[NUM_LISTS];
   struct hires_texture *next[NUM_LISTS];

   retro_atomic_int_t load;
   struct custom_texture *loaded; /* NULL where it failed */
};

struct texture_list
{
   struct hires_texture *head;
   struct hires_texture *tail;
   u32 count;
};

/* What the workers are to load, published whole. They take the next with an atomic add on the
 * cursor; the next batch replaces it, and it goes back to the spares once no worker looks at it,
 * its array kept. */
struct batch
{
   quiesce_node_t node; /* first: the free callback casts it back */
   struct hires_texture **textures;
   u32 count;
   u32 capacity;
   s64 allowed_memory;
   retro_atomic_size_t cursor;
};

/* The pack */
static struct hires_texture **s_textures;
static u32 s_count;
static u32 s_capacity;
/* Open addressed: a name's hash to its place in s_textures, NO_TEXTURE where free; a power of two
 * in size, half full at most */
static u32 *s_index;
static u32 s_index_capacity;
static struct texture_list s_lists[NUM_LISTS];
static retro_atomic_int_t s_update_wanted;

/* The bytes the loaded ones take, and the most they may */
static u64 s_memory_used;
static u64 s_memory_most;

static sthread_t *s_workers[NUM_WORKERS];
static bool s_running;
static common_flag_t s_exit;
/* notified after a batch is published, or s_exit set */
static retro_eventcount_t s_wake;
static quiesce_t s_batch_quiesce;
static retro_atomic_ptr_t s_batch;
static mpsc_stack_t s_spare_batches;
/* the textures workers are through with, and the bytes those take */
static mpsc_stack_t s_done;
static retro_atomic_64_t s_done_memory;
static event_hook_t s_frame_event;

static void out_of_memory(void)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Out of memory for the texture pack");
}

/* ---- the lists */

static void list_remove(u32 which, struct hires_texture *texture)
{
   struct texture_list *list = &s_lists[which];
   struct hires_texture *prev = texture->prev[which];
   struct hires_texture *next = texture->next[which];

   if (!texture->listed[which])
      return;
   if (prev)
      prev->next[which] = next;
   else
      list->head = next;
   if (next)
      next->prev[which] = prev;
   else
      list->tail = prev;
   texture->listed[which] = false;
   list->count--;
}

/* In front, wherever it was */
static void list_push_front(u32 which, struct hires_texture *texture)
{
   struct texture_list *list = &s_lists[which];

   if (list->head == texture)
      return;
   list_remove(which, texture);
   texture->prev[which] = NULL;
   texture->next[which] = list->head;
   if (list->head)
      list->head->prev[which] = texture;
   else
      list->tail = texture;
   list->head = texture;
   texture->listed[which] = true;
   list->count++;
}

/* ---- the workers */

static void retire_batch(quiesce_node_t *node)
{
   mpsc_stack_push(&s_spare_batches, &node->link);
}

/* The next one to load, NULL when there is none */
static struct hires_texture *take_next(void)
{
   struct hires_texture *texture = NULL;
   struct batch *batch;

   quiesce_enter(&s_batch_quiesce);
   batch = (struct batch *)retro_atomic_load_acquire_ptr(&s_batch);
   while (batch && !texture)
   {
      size_t place;
      /* What was loaded since fills the memory: no more until the next batch */
      if (retro_atomic_load_acquire_64(&s_done_memory) > batch->allowed_memory)
         retro_atomic_store_release_size(&batch->cursor, batch->count);
      place = retro_atomic_fetch_add_size(&batch->cursor, 1);
      if (place >= batch->count)
         break;
      /* one that an earlier batch had as well may be loaded, or loading, already */
      if (retro_atomic_cas_int(&batch->textures[place]->load, LOAD_WANTED, LOAD_TAKEN))
         texture = batch->textures[place];
   }
   quiesce_exit(&s_batch_quiesce);
   return texture;
}

static bool has_work(void)
{
   struct batch *batch;
   bool has = common_flag_is_set(&s_exit);

   quiesce_enter(&s_batch_quiesce);
   batch = (struct batch *)retro_atomic_load_acquire_ptr(&s_batch);
   if (batch && retro_atomic_load_acquire_size(&batch->cursor) < batch->count)
      has = true;
   quiesce_exit(&s_batch_quiesce);
   return has;
}

static void worker_run(void *unused)
{
   (void)unused;
   common_set_current_thread_name("Texture pack");

   while (!common_flag_is_set(&s_exit))
   {
      struct hires_texture *texture = take_next();
      if (texture)
      {
         texture->loaded = custom_texture_load(texture->path);
         if (texture->loaded)
            retro_atomic_fetch_add_64(&s_done_memory, (s64)texture->loaded->bytes);
         mpsc_stack_push(&s_done, &texture->done);
      }
      else
      {
         /* The check follows the registration, so a notify in between is not lost */
         const int key = retro_eventcount_prepare_wait(&s_wake);
         if (has_work())
            retro_eventcount_cancel_wait(&s_wake);
         else
            retro_eventcount_commit_wait(&s_wake, key);
      }
   }
}

static void start_workers(void)
{
#if !defined(SKIP_ASSETLOADER_THREAD)
   u32 i;
   for (i = 0; i < NUM_WORKERS; i++)
      s_workers[i] = sthread_create(worker_run, NULL);
#endif
}

static void stop_workers(void)
{
   u32 i;
   common_flag_set(&s_exit, true);
   retro_eventcount_notify(&s_wake);
   for (i = 0; i < NUM_WORKERS; i++)
      common_join_thread(&s_workers[i]);
   common_flag_set(&s_exit, false);
}

/* ---- what the video thread has them do */

/* Takes what they loaded */
static void take_loaded(void)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&s_done));

   while (node)
   {
      struct hires_texture *texture = (struct hires_texture *)node;
      node = node->next;

      texture->data = texture->loaded;
      texture->loaded = NULL;
      texture->failed = !texture->data;
      retro_atomic_store_release_int(&texture->load, LOAD_IDLE);
      list_remove(LIST_PENDING, texture);
      if (texture->data)
      {
         s_memory_used += texture->data->bytes;
         retro_atomic_fetch_sub_64(&s_done_memory, (s64)texture->data->bytes);
         common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__, "Loaded %s (%u KiB)",
               texture->path, (unsigned)(texture->data->bytes / 1024));
      }
   }
}

/* Drops those longest out of use, down to a fifth below the most they may take. The GPU keeps
 * what it has of them; they are loaded again when next asked for. */
static void drop_least_used(void)
{
   const u64 enough = s_memory_most / 10 * 8;

   while (s_memory_used > enough && s_lists[LIST_USED].tail)
   {
      struct hires_texture *texture = s_lists[LIST_USED].tail;
      list_remove(LIST_USED, texture);
      if (!texture->data)
         continue;
      s_memory_used -= texture->data->bytes;
      custom_texture_free(texture->data);
      texture->data = NULL;
      common_log(
            COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__, "Unloaded %s", texture->path);
   }
}

/* A spare batch, or a new one, with room for count; NULL out of memory */
static struct batch *get_batch(u32 count)
{
   struct batch *batch = (struct batch *)mpsc_stack_drain(&s_spare_batches);

   if (batch)
   {
      /* the others go back */
      mpsc_stack_node_t *rest = batch->node.link.next;
      while (rest)
      {
         mpsc_stack_node_t *next = rest->next;
         mpsc_stack_push(&s_spare_batches, rest);
         rest = next;
      }
   }
   else
      batch = (struct batch *)calloc(1, sizeof(*batch));
   if (batch && batch->capacity < count)
   {
      u32 capacity = MAX(batch->capacity, 64u);
      struct hires_texture **textures;
      while (capacity < count)
         capacity *= 2;
      textures = (struct hires_texture **)realloc(batch->textures, capacity * sizeof(*textures));
      if (!textures)
      {
         mpsc_stack_push(&s_spare_batches, &batch->node.link);
         return NULL;
      }
      batch->textures = textures;
      batch->capacity = capacity;
   }
   return batch;
}

/* Has the workers load those waiting for it, the one asked for last first */
static void schedule_pending(void)
{
   struct batch *batch = get_batch(s_lists[LIST_PENDING].count);
   struct hires_texture *texture;
   void *old;

   if (!batch)
   {
      out_of_memory();
      return;
   }
   batch->count = 0;
   for (texture = s_lists[LIST_PENDING].head; texture; texture = texture->next[LIST_PENDING])
   {
      retro_atomic_cas_int(&texture->load, LOAD_IDLE, LOAD_WANTED);
      batch->textures[batch->count++] = texture;
   }
   batch->allowed_memory = (s64)(s_memory_most - s_memory_used);
   retro_atomic_size_init(&batch->cursor, 0);

   old = retro_atomic_exchange_ptr(&s_batch, batch);
   if (old)
      quiesce_retire(&s_batch_quiesce, &((struct batch *)old)->node, retire_batch);
   retro_eventcount_notify(&s_wake);
}

/* ---- the pack */

static u32 hash_name(const char *name)
{
   /* FNV-1a */
   u32 hash = 2166136261u;
   for (; *name; name++)
      hash = (hash ^ (u8)*name) * 16777619u;
   return hash;
}

/* Where name is in the index, or would go */
static u32 find_slot(const char *name)
{
   const u32 mask = s_index_capacity - 1;
   u32 slot = hash_name(name) & mask;
   while (s_index[slot] != NO_TEXTURE && strcmp(s_textures[s_index[slot]]->name, name))
      slot = (slot + 1) & mask;
   return slot;
}

static struct hires_texture *find_texture(const char *name)
{
   const u32 place = s_index[find_slot(name)];
   return place == NO_TEXTURE ? NULL : s_textures[place];
}

/* Room for one more in the pack and its index */
static bool grow_pack(void)
{
   if (s_count == s_capacity)
   {
      const u32 capacity = s_capacity ? s_capacity * 2 : 128;
      struct hires_texture **textures = (struct hires_texture **)realloc(
            s_textures, capacity * sizeof(*textures));
      if (!textures)
         return false;
      s_textures = textures;
      s_capacity = capacity;
   }
   if ((s_count + 1) * 2 > s_index_capacity)
   {
      const u32 capacity = s_index_capacity ? s_index_capacity * 2 : 256;
      u32 *index = (u32 *)malloc(capacity * sizeof(*index));
      u32 i;
      if (!index)
         return false;
      memset(index, 0xff, capacity * sizeof(*index));
      free(s_index);
      s_index = index;
      s_index_capacity = capacity;
      for (i = 0; i < s_count; i++)
         s_index[find_slot(s_textures[i]->name)] = i;
   }
   return true;
}

/* Whether a file's name ends in "_mip" and a number: it is loaded with its texture's first level */
static bool is_further_level(const char *name, size_t length)
{
   size_t at = length;
   while (at && name[at - 1] >= '0' && name[at - 1] <= '9')
      at--;
   return at != length && at >= 4 && !memcmp(name + at - 4, "_mip", 4);
}

/* The pack's texture whose file is at path, added where it is not in it yet; NULL when it is no
 * texture's, another file has the name, or out of memory */
static struct hires_texture *add_file(const char *path, bool *name_taken)
{
   const size_t length = strlen(path);
   size_t dir_end = 0;
   size_t name_end = length;
   size_t name_length;
   struct hires_texture *texture;
   const char *suffix;
   const char *found;
   char *name;
   u32 slot;

   common_path_split(path, length, &dir_end, &name_end);
   name_length = name_end - dir_end;
   if (strncmp(path + dir_end, NAME_PREFIX, sizeof(NAME_PREFIX) - 1)
         || is_further_level(path + dir_end, name_length))
      return NULL;
   if (!grow_pack())
   {
      out_of_memory();
      return NULL;
   }

   texture = (struct hires_texture *)calloc(1, sizeof(*texture) + name_length + 1 + length + 1);
   if (!texture)
   {
      out_of_memory();
      return NULL;
   }
   name = (char *)(texture + 1);
   texture->name = name;
   texture->path = name + name_length + 1;
   memcpy(name, path + dir_end, name_length);
   memcpy(name + name_length + 1, path, length + 1);
   retro_atomic_int_init(&texture->load, LOAD_IDLE);

   /* The last "_arb" is taken out of the name */
   suffix = NULL;
   for (found = name; (found = strstr(found, ARBITRARY_SUFFIX)); found++)
      suffix = found;
   if (suffix)
   {
      const size_t at = (size_t)(suffix - name);
      const size_t skip = sizeof(ARBITRARY_SUFFIX) - 1;
      memmove(name + at, name + at + skip, name_length - at - skip + 1);
      texture->has_arbitrary_mipmaps = true;
   }

   slot = find_slot(name);
   if (s_index[slot] != NO_TEXTURE)
   {
      struct hires_texture *known = s_textures[s_index[slot]];
      free(texture);
      if (!strcmp(known->path, path))
         return known;
      *name_taken = true;
      return NULL;
   }
   s_index[slot] = s_count;
   s_textures[s_count++] = texture;
   return texture;
}

static void clear_pack(void)
{
   struct batch *batch;
   u32 i;

   if (!s_count)
      return;
   /* no worker may hold one as it goes */
   if (s_running)
      stop_workers();
   mpsc_stack_drain(&s_done);
   retro_atomic_store_release_64(&s_done_memory, 0);
   batch = (struct batch *)retro_atomic_exchange_ptr(&s_batch, NULL);
   if (batch)
      mpsc_stack_push(&s_spare_batches, &batch->node.link);
   for (i = 0; i < s_count; i++)
   {
      custom_texture_free(s_textures[i]->data);
      custom_texture_free(s_textures[i]->loaded);
      free(s_textures[i]);
   }
   free(s_textures);
   free(s_index);
   s_textures = NULL;
   s_index = NULL;
   s_count = 0;
   s_capacity = 0;
   s_index_capacity = 0;
   s_memory_used = 0;
   memset(s_lists, 0, sizeof(s_lists));
   if (s_running)
      start_workers();
}

static void find_pack(void)
{
   static const char *const extensions[] = {".png", ".dds"};
   char game_ids[2][CORE_TEXTURE_ID_SIZE];
   path_list_t directories;
   path_list_t files;
   unsigned num_game_ids;
   unsigned d;
   unsigned i;
   u32 preloaded = 0;

   path_list_init(&directories);
   path_list_init(&files);
   /* those of the first ID that has any */
   num_game_ids = core_config_texture_game_ids(game_ids[0], game_ids[1], sizeof(game_ids[0]));
   for (i = 0; i < num_game_ids && !directories.count; i++)
      hires_texture_directories(
            common_file_user_path(D_HIRESTEXTURES_IDX), game_ids[i], &directories);

   for (d = 0; d < directories.count; d++)
   {
      const char *directory = path_list_get(&directories, d);
      bool name_taken = false;

      path_list_clear(&files);
      common_file_search(&directory, 1, extensions, ARRAY_SIZE(extensions), true, &files);
      for (i = 0; i < files.count; i++)
      {
         struct hires_texture *texture = add_file(path_list_get(&files, i), &name_taken);
         if (texture && g_ActiveConfig.bCacheHiresTextures)
         {
            hires_texture_request(texture);
            preloaded++;
         }
      }
      if (name_taken)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "One or more textures at path '%s' were already inserted", directory);
   }
   path_list_free(&files);
   path_list_free(&directories);

   if (num_game_ids)
      core_display_message(g_ActiveConfig.bCacheHiresTextures ?
                  "Preloading '%u' custom textures for '%s%s%s'" :
                  "Found '%u' custom textures for '%s%s%s'",
            g_ActiveConfig.bCacheHiresTextures ? preloaded : s_count, game_ids[0],
            num_game_ids > 1 ? "' or '" : "", num_game_ids > 1 ? game_ids[1] : "");
}

static void update_if_wanted(void)
{
   if (!retro_atomic_load_acquire_int(&s_update_wanted))
      return;
   retro_atomic_exchange_int(&s_update_wanted, 0);
   if (g_ActiveConfig.bHiresTextures)
      find_pack();
   else
      clear_pack();
}

void hires_textures_update(void)
{
   retro_atomic_store_release_int(&s_update_wanted, 1);
}

static void on_frame_end(void *user, void *arg)
{
   (void)user;
   (void)arg;
   update_if_wanted();
   take_loaded();
   if (s_memory_used > s_memory_most)
      drop_least_used();
   if (s_lists[LIST_PENDING].count && s_memory_used <= s_memory_most)
      schedule_pending();
}

void hires_textures_init(void)
{
   /* Half of the system's memory, but 2 GiB at least are left alone */
   const u64 system = common_mem_physical();
   const u64 unused = MAX(system / 2, MIN(system, (u64)2 << 30));

   s_memory_most = system - unused;
   if (!s_memory_most)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Not enough system memory for custom textures.");
#if !defined(SKIP_RESOURCE_WORKER_THREAD)
   quiesce_init(&s_batch_quiesce);
   retro_eventcount_init(&s_wake);
   start_workers();
   s_running = true;
   event_hook_register(&s_frame_event, &video_events_get()->after_frame_event, on_frame_end, NULL);
#endif
}

void hires_textures_free(void)
{
   mpsc_stack_node_t *node;

   if (!s_running)
   {
      clear_pack();
      return;
   }
   event_hook_remove(&s_frame_event);
   stop_workers();
   s_running = false;
   clear_pack();
   /* what was retired is all in the spares then */
   quiesce_deinit(&s_batch_quiesce);
   for (node = mpsc_stack_drain(&s_spare_batches); node;)
   {
      struct batch *batch = (struct batch *)node;
      node = node->next;
      free(batch->textures);
      free(batch);
   }
   retro_eventcount_free(&s_wake);
}

struct hires_texture *hires_textures_search(
      const char *base, const char *texture, const char *tlut, const char *format)
{
   struct hires_texture *found;
   char name[NAME_SIZE];

   update_if_wanted();
   if (!s_count || !base[0])
      return NULL;

   snprintf(name, sizeof(name), "%s_%s%s_%s", base, texture, tlut, format);
   found = find_texture(name);
   if (!found)
   {
      /* one for any palette */
      snprintf(name, sizeof(name), "%s_%s_$_%s", base, texture, format);
      found = find_texture(name);
   }
   if (!found)
   {
      /* one for any texture */
      snprintf(name, sizeof(name), "%s_$%s_%s", base, tlut, format);
      found = find_texture(name);
   }
   return found;
}

bool hires_texture_has_arbitrary_mipmaps(const struct hires_texture *texture)
{
   return texture->has_arbitrary_mipmaps;
}

const char *hires_texture_path(const struct hires_texture *texture)
{
   return texture->path;
}

void hires_texture_touch(struct hires_texture *texture)
{
   list_push_front(LIST_USED, texture);
}

const struct custom_texture *hires_texture_request(struct hires_texture *texture)
{
   list_push_front(LIST_USED, texture);
   if (!texture->data && !texture->failed)
      list_push_front(LIST_PENDING, texture);
   return texture->data;
}

/* ---- where packs are */

/* Whether the .txt file at path is named after the game id, its first three characters or "all" */
static bool matches_game_id(const char *path, const char *game_id)
{
   const size_t id_length = strlen(game_id);
   const size_t length = strlen(path);
   size_t dir_end = 0;
   size_t name_end = length;
   size_t name_length;

   common_path_split(path, length, &dir_end, &name_end);
   path += dir_end;
   name_length = name_end - dir_end;
   return (name_length == id_length && !memcmp(path, game_id, id_length))
         || (name_length == MIN(id_length, 3) && !memcmp(path, game_id, name_length))
         || (name_length == 3 && !memcmp(path, "all", 3));
}

void hires_texture_directories(const char *root_directory, const char *game_id, path_list_t *result)
{
   const size_t root_length = strlen(root_directory);
   const size_t id_length = strlen(game_id);
   char *directory = (char *)malloc(root_length + id_length + 1);
   path_list_t files;
   unsigned i;

   if (!directory)
      return;
   memcpy(directory, root_directory, root_length);
   memcpy(directory + root_length, game_id, id_length + 1);
   /* that of the ID, or else of its first three characters, for every region */
   if (!common_file_exists(directory))
      directory[root_length + MIN(id_length, 3)] = '\0';
   if (common_file_exists(directory))
      path_list_add(result, directory);
   free(directory);

   /* And those with a file named after it somewhere in them:
    * "<root directory>/My folder/gameids/<gameid>.txt" adds "<root directory>/My folder" */
   path_list_init(&files);
   common_file_search_one(root_directory, ".txt", true, &files);
   for (i = 0; i < files.count; i++)
   {
      const char *file = path_list_get(&files, i);
      const char *separator;
      if (strlen(file) < root_length || !matches_game_id(file, game_id))
         continue;
      separator = strchr(file + root_length, DIR_SEP_CHR);
      path_list_add_len(result, file, separator ? (size_t)(separator - file) : strlen(file));
   }
   path_list_free(&files);

   path_list_sort_unique(result);
}
