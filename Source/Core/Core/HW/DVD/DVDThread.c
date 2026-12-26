/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DVD/DVDThread.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Boot/BootParameters.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"

/* the link is first */
#define RESULT(node) ((dvd_read_result_t*)(node))

static void dvdt_alert(const char *what, u64 from, u64 to)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s (%#x%08x - %#x%08x)", what, (unsigned)(from >> 32), (unsigned)from,
         (unsigned)(to >> 32), (unsigned)to);
}

/* ---- The results */

static void free_result_list(mpsc_stack_node_t *node)
{
   while (node)
   {
      mpsc_stack_node_t *const next = node->next;
      free(RESULT(node)->data);
      free(node);
      node = next;
   }
}

static void free_results(dvd_thread_t *dvdt)
{
   free_result_list(dvdt->result_chain);
   dvdt->result_chain = NULL;
   free_result_list(dvdt->kept_results);
   dvdt->kept_results = NULL;
   free_result_list(mpsc_stack_drain(&dvdt->result_queue));
   free_result_list(mpsc_stack_drain(&dvdt->free_results));
   free_result_list(dvdt->worker_free);
   dvdt->worker_free = NULL;
}

static void give_back_results(dvd_thread_t *dvdt, mpsc_stack_node_t *node)
{
   while (node)
   {
      mpsc_stack_node_t *const next = node->next;
      mpsc_stack_push(&dvdt->free_results, node);
      node = next;
   }
}

static dvd_read_result_t *new_result(void)
{
   return (dvd_read_result_t*)calloc(1, sizeof(dvd_read_result_t));
}

/* Its buffer grows to the largest read, then stays */
static bool make_room(dvd_read_result_t *result, u32 room)
{
   u8 *grown;
   if (result->capacity >= room)
      return true;
   if (!(grown = (u8*)realloc(result->data, room)))
      return false;
   result->data     = grown;
   result->capacity = room;
   return true;
}

/* A result for request with nothing read; NULL when out of memory. The DVD thread is idle and
 * takes nothing from the stack meanwhile: all of it is taken here, one kept, and the rest put
 * back. */
static dvd_read_result_t *take_spare_result(dvd_thread_t *dvdt, const dvd_read_request_t *request)
{
   mpsc_stack_node_t *const spare  = mpsc_stack_drain(&dvdt->free_results);
   dvd_read_result_t *const result = spare ? RESULT(spare) : new_result();
   if (spare)
      give_back_results(dvdt, spare->next);
   if (result)
   {
      result->request = *request;
      result->size    = 0;
   }
   return result;
}

/* Unlinks and returns the result with this id, or with any the first of those that arrived; NULL
 * when it has not. */
static dvd_read_result_t *take_result(dvd_thread_t *dvdt, bool any, u64 id)
{
   mpsc_stack_node_t **link = &dvdt->result_chain;

   if (!mpsc_stack_empty(&dvdt->result_queue))
   {
      while (*link)
         link = &(*link)->next;
      *link = mpsc_stack_reverse(mpsc_stack_drain(&dvdt->result_queue));
   }

   for (link = &dvdt->result_chain; *link; link = &(*link)->next)
   {
      dvd_read_result_t *const result = RESULT(*link);
      if (any || result->request.id == id)
      {
         *link = result->link.next;
         return result;
      }
   }
   return NULL;
}

/* As take_result, waiting for it */
static dvd_read_result_t *wait_for_result(dvd_thread_t *dvdt, u64 id)
{
   dvd_read_result_t *result;
   while (!(result = take_result(dvdt, false, id)))
   {
      const int key = retro_eventcount_prepare_wait(&dvdt->result_ready);
      if (mpsc_stack_empty(&dvdt->result_queue))
         retro_eventcount_commit_wait(&dvdt->result_ready, key);
      else
         retro_eventcount_cancel_wait(&dvdt->result_ready);
   }
   return result;
}

/* A result goes among those kept, which stay in order of id. */
static void keep_result(dvd_thread_t *dvdt, dvd_read_result_t *result)
{
   mpsc_stack_node_t **link = &dvdt->kept_results;
   while (*link && RESULT(*link)->request.id < result->request.id)
      link = &(*link)->next;
   result->link.next = *link;
   *link             = &result->link;
}

/* ---- The DVD thread */

/* A result to fill: one handed back, or a new one while none has been. */
static dvd_read_result_t *take_free_result(dvd_thread_t *dvdt)
{
   mpsc_stack_node_t *node;
   if (!dvdt->worker_free)
      dvdt->worker_free = mpsc_stack_drain(&dvdt->free_results);
   if (!(node = dvdt->worker_free))
      return new_result();
   dvdt->worker_free = node->next;
   return RESULT(node);
}

/* item is the dvd_read_request_t of a read to make. */
static void process_read_request(void *user, void *item)
{
   dvd_thread_t *const dvdt                = (dvd_thread_t*)user;
   const dvd_read_request_t *const request = (const dvd_read_request_t*)item;
   dvd_read_result_t *result;
   u8 *to;

   if (dvdt->disc && file_monitor_is_on())
      file_monitor_log(&dvdt->file_monitor, dvdt->disc, request->partition, request->dvd_offset);

   /* the CPU thread waits for the result, whatever becomes of the read: there is no going on
    * without one */
   if (!(result = take_free_result(dvdt)))
      abort();
   result->request = *request;
   result->size    = 0;
   if (request->reply == DVD_REPLY_DIRECT)
      to = dvdt->direct_to;
   else
      to = make_room(result, request->length) ? result->data : NULL;
   /* a state may have been made with a disc that is not there */
   if (to && dvdt->disc &&
         disc_volume_read(dvdt->disc, request->partition, request->dvd_offset, request->length, to))
      result->size = request->length;

   mpsc_stack_push(&dvdt->result_queue, &result->link);
   retro_eventcount_notify(&dvdt->result_ready);
}

static void wait_until_idle(dvd_thread_t *dvdt)
{
   work_queue_wait(&dvdt->work_queue);
}

/* ---- The disc */

/* What was read from the disc going away stays read. The DVD thread is idle. */
static void materialize_lent_reads(dvd_thread_t *dvdt)
{
   unsigned i;
   for (i = 0; i < dvdt->num_lent_reads; i++)
   {
      const dvd_read_request_t *const request = &dvdt->lent_reads[i];
      dvd_read_result_t *const result         = take_spare_result(dvdt, request);
      const u8 *view;
      if (!result)
         continue;
      view = dvdt->disc ? disc_volume_view(dvdt->disc, request->partition, request->dvd_offset,
                                request->length)
                        : NULL;
      if (view && request->length && make_room(result, request->length))
      {
         memcpy(result->data, view, request->length);
         result->size = request->length;
      }
      keep_result(dvdt, result);
   }
   dvdt->num_lent_reads = 0;
}

void dvdt_set_disc(dvd_thread_t *dvdt, disc_volume_t *disc)
{
   wait_until_idle(dvdt);
   materialize_lent_reads(dvdt);
   disc_volume_close(dvdt->disc);
   dvdt->disc = disc;
}

bool dvdt_has_disc(const dvd_thread_t *dvdt)
{
   return dvdt->disc != NULL;
}

const struct es_blob *dvdt_tmd(dvd_thread_t *dvdt, u64 partition)
{
   wait_until_idle(dvdt);
   return disc_volume_tmd(dvdt->disc, partition);
}

const struct es_blob *dvdt_ticket(dvd_thread_t *dvdt, u64 partition)
{
   wait_until_idle(dvdt);
   return disc_volume_ticket(dvdt->disc, partition);
}

bool dvdt_is_inserted_disc_running(dvd_thread_t *dvdt)
{
   char id[16];
   bool running;

   if (!dvdt->disc)
      return false;
   wait_until_idle(dvdt);
   disc_volume_game_id(dvdt->disc, DISC_PARTITION_NONE, id, sizeof(id));
   running = !strcmp(id, core_game_enter()->id);
   core_game_exit();
   return running;
}

bool dvdt_update_running_game_metadata(dvd_thread_t *dvdt, u64 partition, const u64 *title_id)
{
   u64 volume_title_id;

   if (!dvdt->disc)
      return false;
   wait_until_idle(dvdt);
   if (title_id && (!disc_volume_title_id(dvdt->disc, partition, &volume_title_id) ||
                         volume_title_id != *title_id))
      return false;
   boot_set_running_partition(dvdt->disc, partition);
   return true;
}

/* ---- The reads */

static void finish_read(core_system_t *system, u64 id, s64 cycles_late)
{
   dvd_thread_t *const dvdt    = core_system_dvd_thread(system);
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   dvd_interrupt_t interrupt   = DVD_INTERRUPT_TRANSFER_COMPLETE;
   dvd_read_result_t *result   = NULL;
   mpsc_stack_node_t **link;
   const dvd_read_request_t *request;
   unsigned i;

   for (i = 0; i < dvdt->num_lent_reads; i++)
   {
      dvd_read_request_t lent;
      const u8 *view;
      if (dvdt->lent_reads[i].id != id)
         continue;

      lent                = dvdt->lent_reads[i];
      dvdt->lent_reads[i] = dvdt->lent_reads[--dvdt->num_lent_reads];

      /* the disc is the one the read started on: a change materializes lent reads first */
      view = disc_volume_view(dvdt->disc, lent.partition, lent.dvd_offset, lent.length);
      if (lent.copy_to_ram)
         mem_copy_to_emu(core_system_memory(system), lent.output_address, view, lent.length);
      dvdi_finish_executing_command(dvdi, lent.reply, interrupt, cycles_late, view, lent.length);
      return;
   }

   /* The DVD thread may finish reads in a different order than they are wanted, so results are
    * looked up by id: among those a savestate holds or held, else among those that arrived. */
   for (link = &dvdt->kept_results; *link; link = &(*link)->next)
   {
      if (RESULT(*link)->request.id != id)
         continue;
      result = RESULT(*link);
      *link  = result->link.next;
      break;
   }
   if (!result)
      result = wait_for_result(dvdt, id);

   request = &result->request;
   if (result->size != request->length)
   {
      dvdt_alert("The disc could not be read", request->dvd_offset,
            request->dvd_offset + request->length);
      dvdi_set_drive_error(dvdi, DVD_ERROR_READ);
      interrupt = DVD_INTERRUPT_ERROR;
   }
   else if (request->copy_to_ram)
      mem_copy_to_emu(
            core_system_memory(system), request->output_address, result->data, request->length);

   /* Notify the emulated software that the command has been executed */
   dvdi_finish_executing_command(
         dvdi, request->reply, interrupt, cycles_late, result->data, result->size);
   mpsc_stack_push(&dvdt->free_results, &result->link);
}

/* Queues what was written to request */
static dvd_read_request_t *start_request(dvd_read_request_t *request, dvd_thread_t *dvdt,
      u64 dvd_offset, u32 length, u64 partition, dvd_reply_t reply)
{
   /* the bytes between the members too: a state has them */
   memset(request, 0, sizeof(*request));
   request->dvd_offset = dvd_offset;
   request->length     = length;
   request->partition  = partition;
   request->reply      = reply;
   request->id         = dvdt->next_id++;
   return request;
}

static void start_read(dvd_thread_t *dvdt, bool copy_to_ram, u32 output_address, u64 dvd_offset,
      u32 length, u64 partition, dvd_reply_t reply, s64 ticks_until_completion)
{
   core_timing_t *const timing = core_system_timing(dvdt->system);
   const bool lent             = dvdt->num_lent_reads < DVDT_MAX_LENT_READS && dvdt->disc &&
         disc_volume_view(dvdt->disc, partition, dvd_offset, length);
   /* written where it is kept */
   dvd_read_request_t *const request =
         start_request(lent ? &dvdt->lent_reads[dvdt->num_lent_reads]
                            : (dvd_read_request_t*)work_queue_item(&dvdt->work_queue),
               dvdt, dvd_offset, length, partition, reply);
   const u64 id = request->id;

   request->copy_to_ram        = copy_to_ram;
   request->output_address     = output_address;
   request->time_started_ticks = ct_ticks(timing);

   if (lent)
   {
      if (file_monitor_is_on())
      {
         wait_until_idle(dvdt);
         file_monitor_log(&dvdt->file_monitor, dvdt->disc, partition, dvd_offset);
      }
      disc_volume_prefetch(dvdt->disc, partition, dvd_offset, length);
      dvdt->num_lent_reads++;
   }
   else
      work_queue_push(&dvdt->work_queue, request);
   ct_schedule_event(timing, ticks_until_completion, dvdt->event_finish_read, id, CT_FROM_CPU);
}

void dvdt_start_read(dvd_thread_t *dvdt, u64 dvd_offset, u32 length, u64 partition,
      dvd_reply_t reply, s64 ticks_until_completion)
{
   start_read(dvdt, false, 0, dvd_offset, length, partition, reply, ticks_until_completion);
}

void dvdt_start_read_to_emulated_ram(dvd_thread_t *dvdt, u32 output_address, u64 dvd_offset,
      u32 length, u64 partition, dvd_reply_t reply, s64 ticks_until_completion)
{
   start_read(dvdt, true, output_address, dvd_offset, length, partition, reply,
         ticks_until_completion);
}

bool dvdt_read_now(dvd_thread_t *dvdt, u8 *to, u64 dvd_offset, u32 length)
{
   dvd_read_request_t *request;
   dvd_read_result_t *result;
   const u8 *view;
   u64 id;
   bool done;

   if (!dvdt->disc || !length)
      return false;
   if ((view = disc_volume_view(dvdt->disc, DISC_PARTITION_NONE, dvd_offset, length)))
   {
      memcpy(to, view, length);
      return true;
   }

   request = start_request((dvd_read_request_t*)work_queue_item(&dvdt->work_queue), dvdt,
         dvd_offset, length, DISC_PARTITION_NONE, DVD_REPLY_DIRECT);
   id              = request->id;
   dvdt->direct_to = to;
   work_queue_push(&dvdt->work_queue, request);
   result = wait_for_result(dvdt, id);
   done   = result->size == length;
   mpsc_stack_push(&dvdt->free_results, &result->link);
   return done;
}

/* ---- */

void dvdt_construct(dvd_thread_t *dvdt, core_system_t *system)
{
   memset(dvdt, 0, sizeof(*dvdt));
   work_queue_init(&dvdt->work_queue, sizeof(dvd_read_request_t));
   mpsc_stack_init(&dvdt->result_queue);
   mpsc_stack_init(&dvdt->free_results);
   retro_eventcount_init(&dvdt->result_ready);
   dvdt->system = system;
}

void dvdt_destroy(dvd_thread_t *dvdt)
{
   work_queue_free(&dvdt->work_queue);
   free_results(dvdt);
   retro_eventcount_free(&dvdt->result_ready);
   disc_volume_close(dvdt->disc);
   dvdt->disc = NULL;
}

void dvdt_start(dvd_thread_t *dvdt)
{
   u32 i;

   dvdt->event_finish_read = ct_register_event(
         core_system_timing(dvdt->system), "FinishReadDVDThread", finish_read);

   /* This is reset on every launch for determinism, but it doesn't matter much, because this will
    * never get exposed to the emulated game. */
   dvdt->next_id = 0;

   /* results for a burst of reads, each with room for the most a read into emulated RAM asks for,
    * before the game makes any: none is allocated in play */
   for (i = 0; i < DVDT_RESULTS_START; i++)
   {
      dvd_read_result_t *const result = new_result();
      if (!result)
         break;
      make_room(result, DVDT_RESULT_ROOM);
      mpsc_stack_push(&dvdt->free_results, &result->link);
   }

   work_queue_reserve(&dvdt->work_queue, DVDT_RESULTS_START);
   work_queue_start(&dvdt->work_queue, "DVD thread", process_read_request, dvdt);
}

void dvdt_stop(dvd_thread_t *dvdt)
{
   work_queue_cancel(&dvdt->work_queue);
   work_queue_shutdown(&dvdt->work_queue);

   free_results(dvdt);
   dvdt->num_lent_reads = 0;

   disc_volume_close(dvdt->disc);
   dvdt->disc = NULL;
}

static void load_kept_results(dvd_thread_t *dvdt, pointer_wrap_t *p, u32 count)
{
   /* the results this one replaces go back to be filled again, and the state's are read into ones
    * that were handed back: a load allocates none where enough are free */
   give_back_results(dvdt, dvdt->kept_results);
   dvdt->kept_results = NULL;
   for (; count; count--)
   {
      dvd_read_request_t request;
      dvd_read_result_t *result;
      u64 id   = 0;
      u32 size = 0;
      memset(&request, 0, sizeof(request));
      POINTER_WRAP_DO(p, id);
      POINTER_WRAP_DO(p, request);
      POINTER_WRAP_DO(p, size);
      /* a state that ends before this has no more of them */
      if (!pointer_wrap_is_read(p) || size > (size_t)(p->ptr_end - *p->ptr_current))
      {
         p->mode = POINTER_WRAP_MEASURE;
         return;
      }
      request.id = id;
      result     = take_spare_result(dvdt, &request);
      if (result && make_room(result, size))
      {
         pointer_wrap_do(p, result->data, size);
         result->size = size;
      }
      else
         *p->ptr_current += size; /* it is one that could not be read */
      if (result)
         keep_result(dvdt, result);
   }
}

/* The state holds the results as a count, then each one's id, request, and octets behind their
 * count. */
void dvdt_do_state(dvd_thread_t *dvdt, pointer_wrap_t *p)
{
   dvd_read_result_t *result;
   mpsc_stack_node_t *node;
   bool had_disc = dvdt_has_disc(dvdt);
   u32 count     = 0;

   /* Ensure all requests are completed, with their results in result_queue. */
   wait_until_idle(dvdt);

   /* The results that arrived are kept, in order of id, with those a state loaded. This won't
    * affect the behavior of finish_read. */
   while ((result = take_result(dvdt, true, 0)))
      keep_result(dvdt, result);
   /* Lent reads are saved as the results the DVD thread would have made; a state loaded has only
    * those. */
   if (pointer_wrap_is_read(p))
      dvdt->num_lent_reads = 0;
   else
      materialize_lent_reads(dvdt);

   for (node = dvdt->kept_results; node; node = node->next)
      count++;
   POINTER_WRAP_DO(p, count);
   if (pointer_wrap_is_read(p))
      load_kept_results(dvdt, p, count);
   else
   {
      for (node = dvdt->kept_results; node; node = node->next)
      {
         result = RESULT(node);
         POINTER_WRAP_DO(p, result->request.id);
         POINTER_WRAP_DO(p, result->request);
         POINTER_WRAP_DO(p, result->size);
         if (result->size)
            pointer_wrap_do(p, result->data, result->size);
      }
   }

   POINTER_WRAP_DO(p, dvdt->next_id);

   /* The disc isn't savestated (because it points to files on the local system). Instead, we check
    * that the status of the disc is the same as when the savestate was made. This won't catch
    * cases of having the wrong disc inserted, though.
    * TODO: Check the game ID, disc number, revision? */
   pointer_wrap_do_bool(p, &had_disc);
   if (had_disc && !dvdt->disc)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "An inserted disc was expected but not found.");
   else if (!had_disc && dvdt->disc)
   {
      disc_volume_close(dvdt->disc);
      dvdt->disc = NULL;
   }

   /* TODO: Savestates can be smaller if the buffers of results aren't saved, but instead get
    * re-read from the disc when loading the savestate. */
}
