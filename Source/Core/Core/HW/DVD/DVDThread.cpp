// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DVD/DVDThread.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Timer.h"

#include "Core/Boot/Boot.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/FileMonitor.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/System.h"
#include "Core/SystemC.h"

#include "DiscIO/Enums.h"
#include "DiscIO/Volume.h"

static void dvdt_free_result_list(mpsc_stack_node_t* node);
static void dvdt_give_back_results(dvd_thread_t* dvdt, mpsc_stack_node_t* node);
static void dvdt_free_results(dvd_thread_t* dvdt);
static void dvdt_keep_result(dvd_thread_t* dvdt, dvd_read_result_t* node);
static void dvdt_wait_until_idle(dvd_thread_t* dvdt);
static void dvdt_start_read_internal(dvd_thread_t* dvdt, bool copy_to_ram, u32 output_address,
                                     u64 dvd_offset, u32 length, const DiscIO::Partition& partition,
                                     dvd_reply_t reply_type, s64 ticks_until_completion);
static void dvdt_materialize_lent_reads(dvd_thread_t* dvdt);
static void dvdt_global_finish_read(Core::System& system, u64 id, s64 cycles_late);
static void dvdt_finish_read(dvd_thread_t* dvdt, u64 id, s64 cycles_late);
static void dvdt_process_read_request(void* user, void* item);

void dvdt_construct(dvd_thread_t* dvdt, Core::System* system)
{
  dvdt->finish_read = NULL;
  dvdt->next_id = 0;
  work_queue_init(&dvdt->work_queue, sizeof(dvd_read_request_t));
  mpsc_stack_init(&dvdt->result_queue);
  mpsc_stack_init(&dvdt->free_results);
  retro_eventcount_init(&dvdt->result_ready);
  dvdt->worker_free = NULL;
  dvdt->result_chain = NULL;
  dvdt->kept_results = NULL;
  dvdt->num_lent_reads = 0;
  dvdt->disc = NULL;
  dvdt->system = system;
}

void dvdt_destroy(dvd_thread_t* dvdt)
{
  work_queue_free(&dvdt->work_queue);
  dvdt_free_results(dvdt);
  retro_eventcount_free(&dvdt->result_ready);
  DiscIO::DestroyVolume(dvdt->disc);
}

static void dvdt_free_result_list(mpsc_stack_node_t* node)
{
  while (node)
  {
    mpsc_stack_node_t* const next = node->next;
    std::free(reinterpret_cast<dvd_read_result_t*>(node)->data);
    std::free(node);
    node = next;
  }
}

static void dvdt_give_back_results(dvd_thread_t* dvdt, mpsc_stack_node_t* node)
{
  while (node)
  {
    mpsc_stack_node_t* const next = node->next;
    mpsc_stack_push(&dvdt->free_results, node);
    node = next;
  }
}

/* The DVD thread is idle and takes nothing from the stack meanwhile: all of it is taken here, one
 * kept, and the rest put back. */
static dvd_read_result_t* dvdt_take_spare_result(dvd_thread_t* dvdt, u32 room)
{
  mpsc_stack_node_t* const spare = mpsc_stack_drain(&dvdt->free_results);
  dvd_read_result_t* node = reinterpret_cast<dvd_read_result_t*>(spare);

  if (spare)
    dvdt_give_back_results(dvdt, spare->next);
  else
    node = static_cast<dvd_read_result_t*>(std::calloc(1, sizeof(dvd_read_result_t)));
  if (node && node->capacity < room)
  {
    u8* const grown = static_cast<u8*>(std::realloc(node->data, room));
    if (!grown)
    {
      /* back where it came from, small as it is */
      mpsc_stack_push(&dvdt->free_results, &node->link);
      return NULL;
    }
    node->data = grown;
    node->capacity = room;
  }
  if (node)
    node->size = 0;
  return node;
}

static void dvdt_free_results(dvd_thread_t* dvdt)
{
  dvdt_free_result_list(dvdt->result_chain);
  dvdt->result_chain = NULL;
  dvdt_free_result_list(dvdt->kept_results);
  dvdt->kept_results = NULL;
  dvdt_free_result_list(mpsc_stack_drain(&dvdt->result_queue));
  dvdt_free_result_list(mpsc_stack_drain(&dvdt->free_results));
  dvdt_free_result_list(dvdt->worker_free);
  dvdt->worker_free = NULL;
}

// CPU thread. Unlinks and returns the result with this id, or every result taken so far when
// id is ~0, without waiting; NULL when none has arrived.
static dvd_read_result_t* dvdt_take_result(dvd_thread_t* dvdt, u64 id)
{
  if (!mpsc_stack_empty(&dvdt->result_queue))
  {
    mpsc_stack_node_t* const arrived = mpsc_stack_reverse(mpsc_stack_drain(&dvdt->result_queue));
    mpsc_stack_node_t** tail = &dvdt->result_chain;
    while (*tail)
      tail = &(*tail)->next;
    *tail = arrived;
  }

  for (mpsc_stack_node_t** link = &dvdt->result_chain; *link; link = &(*link)->next)
  {
    dvd_read_result_t* const node = reinterpret_cast<dvd_read_result_t*>(*link);
    if (id == ~u64{0} || node->request.id == id)
    {
      *link = node->link.next;
      return node;
    }
  }
  return NULL;
}

// CPU thread. A result goes among those kept, which stay in order of id.
static void dvdt_keep_result(dvd_thread_t* dvdt, dvd_read_result_t* node)
{
  mpsc_stack_node_t** link = &dvdt->kept_results;
  while (*link && reinterpret_cast<dvd_read_result_t*>(*link)->request.id < node->request.id)
    link = &(*link)->next;
  node->link.next = *link;
  *link = &node->link;
}

void dvdt_start(dvd_thread_t* dvdt)
{
  dvdt->finish_read = ct_register_event(&dvdt->system->GetCoreTiming(), "FinishReadDVDThread",
                                        dvdt_global_finish_read);

  // This is reset on every launch for determinism, but it doesn't matter
  // much, because this will never get exposed to the emulated game.
  dvdt->next_id = 0;

  /* results for a burst of reads, each with room for the most a read into emulated RAM asks
   * for, before the game makes any: none is allocated in play */
  {
    u32 i;
    for (i = 0; i < DVDT_RESULTS_START; i++)
    {
      dvd_read_result_t* const node =
          static_cast<dvd_read_result_t*>(std::calloc(1, sizeof(dvd_read_result_t)));
      if (!node)
        break;
      node->data = static_cast<u8*>(std::malloc(DVDT_RESULT_ROOM));
      node->capacity = node->data ? DVDT_RESULT_ROOM : 0;
      mpsc_stack_push(&dvdt->free_results, &node->link);
    }
  }

  work_queue_reserve(&dvdt->work_queue, DVDT_RESULTS_START);
  work_queue_start(&dvdt->work_queue, "DVD thread", dvdt_process_read_request, dvdt);
}

void dvdt_stop(dvd_thread_t* dvdt)
{
  work_queue_cancel(&dvdt->work_queue);
  work_queue_shutdown(&dvdt->work_queue);

  dvdt_free_results(dvdt);
  dvdt_free_result_list(dvdt->kept_results);
  dvdt->kept_results = NULL;
  dvdt->num_lent_reads = 0;

  DiscIO::DestroyVolume(dvdt->disc);
  dvdt->disc = NULL;
}

void dvdt_do_state(dvd_thread_t* dvdt, pointer_wrap_t* p)
{
  // Ensure all requests are completed with results Push'd to dvdt->result_queue.
  dvdt_wait_until_idle(dvdt);

  // The results that arrived are kept, in order of id, with those a state loaded: the state
  // holds them as a count, then each one's id, request, and octets behind their count.
  // This won't affect the behavior of FinishRead.
  while (dvd_read_result_t* const node = dvdt_take_result(dvdt, ~u64{0}))
    dvdt_keep_result(dvdt, node);
  // Lent reads are saved as the results the DVD thread would have made; a state loaded has
  // only those.
  if (pointer_wrap_is_read(p))
    dvdt->num_lent_reads = 0;
  else
    dvdt_materialize_lent_reads(dvdt);

  {
    u32 count = 0;
    mpsc_stack_node_t* link;
    for (link = dvdt->kept_results; link; link = link->next)
      count++;
    POINTER_WRAP_DO(p, count);
    if (pointer_wrap_is_read(p))
    {
      /* the results this one replaces go back to be filled again, and the state's are read into
       * ones that were handed back: a load allocates none where enough are free */
      dvdt_give_back_results(dvdt, dvdt->kept_results);
      dvdt->kept_results = NULL;
      for (; count != 0; --count)
      {
        dvd_read_result_t* node;
        u64 id = 0;
        u32 size = 0;
        dvd_read_request_t request;
        POINTER_WRAP_DO(p, id);
        POINTER_WRAP_DO(p, request);
        POINTER_WRAP_DO(p, size);
        node = dvdt_take_spare_result(dvdt, size);
        if (!node)
        {
          /* not kept: its octets are passed over */
          u8 passed[256];
          while (size)
          {
            const u32 part = size < sizeof(passed) ? size : (u32)sizeof(passed);
            pointer_wrap_do(p, passed, part);
            size -= part;
          }
          continue;
        }
        node->request = request;
        node->request.id = id;
        node->size = size;
        if (size)
          pointer_wrap_do(p, node->data, size);
        dvdt_keep_result(dvdt, node);
      }
    }
    else
    {
      for (link = dvdt->kept_results; link; link = link->next)
      {
        dvd_read_result_t* const node = reinterpret_cast<dvd_read_result_t*>(link);
        u64 id = node->request.id;
        u32 size = node->size;
        POINTER_WRAP_DO(p, id);
        POINTER_WRAP_DO(p, node->request);
        POINTER_WRAP_DO(p, size);
        if (size)
          pointer_wrap_do(p, node->data, size);
      }
    }
  }

  POINTER_WRAP_DO(p, dvdt->next_id);

  // dvdt->disc isn't savestated (because it points to files on the
  // local system). Instead, we check that the status of the disc
  // is the same as when the savestate was made. This won't catch
  // cases of having the wrong disc inserted, though.
  // TODO: Check the game ID, disc number, revision?
  bool had_disc = dvdt_has_disc(dvdt);
  pointer_wrap_do_bool(p, &had_disc);
  if (had_disc != dvdt_has_disc(dvdt))
  {
    if (had_disc)
      PanicAlert("An inserted disc was expected but not found.");
    else
    {
      DiscIO::DestroyVolume(dvdt->disc);
      dvdt->disc = NULL;
    }
  }

  // TODO: Savestates can be smaller if the buffers of results aren't saved,
  // but instead get re-read from the disc when loading the savestate.

  // TODO: It would be possible to create a savestate faster by stopping
  // the DVD thread regardless of whether there are pending requests.

  // After loading a savestate, the debug log in FinishRead will report
  // screwed up times for requests that were submitted before the savestate
  // was made. Handling that properly may be more effort than it's worth.
}

void dvdt_set_disc(dvd_thread_t* dvdt, DiscIO::Volume* disc)
{
  dvdt_wait_until_idle(dvdt);
  // what was read from the disc going away stays read
  dvdt_materialize_lent_reads(dvdt);
  DiscIO::DestroyVolume(dvdt->disc);
  dvdt->disc = disc;
}

bool dvdt_has_disc(const dvd_thread_t* dvdt)
{
  return dvdt->disc != NULL;
}

bool dvdt_has_wii_hashes(const dvd_thread_t* dvdt)
{
  // HasWiiHashes is thread-safe, so calling WaitUntilIdle isn't necessary.
  return dvdt->disc->HasWiiHashes();
}

disc_platform_t dvdt_disc_type(const dvd_thread_t* dvdt)
{
  // GetVolumeType is thread-safe, so calling WaitUntilIdle isn't necessary.
  return dvdt->disc->GetVolumeType();
}

u64 dvdt_partition_offset_to_raw_offset(dvd_thread_t* dvdt, u64 offset,
                                        const DiscIO::Partition& partition)
{
  // PartitionOffsetToRawOffset is thread-safe, so calling WaitUntilIdle isn't necessary.
  return dvdt->disc->PartitionOffsetToRawOffset(offset, partition);
}

const es_blob_t* dvdt_tmd(dvd_thread_t* dvdt, u64 partition)
{
  dvdt_wait_until_idle(dvdt);
  return &static_cast<const es_blob_t&>(dvdt->disc->GetTMD(DiscIO::Partition(partition)));
}

const es_blob_t* dvdt_ticket(dvd_thread_t* dvdt, u64 partition)
{
  dvdt_wait_until_idle(dvdt);
  return &static_cast<const es_blob_t&>(dvdt->disc->GetTicket(DiscIO::Partition(partition)));
}

bool dvdt_is_inserted_disc_running(dvd_thread_t* dvdt)
{
  if (!dvdt->disc)
    return false;

  dvdt_wait_until_idle(dvdt);

  const bool running = dvdt->disc->GetGameID() == core_game_enter()->id;
  core_game_exit();
  return running;
}

bool dvdt_update_running_game_metadata(dvd_thread_t* dvdt, const DiscIO::Partition& partition,
                                       const u64* title_id)
{
  if (!dvdt->disc)
    return false;

  dvdt_wait_until_idle(dvdt);

  if (title_id)
  {
    u64 volume_title_id;
    if (!dvdt->disc->GetTitleID(partition, &volume_title_id) || volume_title_id != *title_id)
      return false;
  }

  boot_set_running_game(*dvdt->disc, partition);
  return true;
}

static void dvdt_wait_until_idle(dvd_thread_t* dvdt)
{
  ASSERT(core_is_cpu_thread());

  work_queue_wait(&dvdt->work_queue);
}

void dvdt_start_read(dvd_thread_t* dvdt, u64 dvd_offset, u32 length,
                     const DiscIO::Partition& partition, dvd_reply_t reply_type,
                     s64 ticks_until_completion)
{
  dvdt_start_read_internal(dvdt, false, 0, dvd_offset, length, partition, reply_type,
                           ticks_until_completion);
}

void dvdt_start_read_to_emulated_ram(dvd_thread_t* dvdt, u32 output_address, u64 dvd_offset,
                                     u32 length, const DiscIO::Partition& partition,
                                     dvd_reply_t reply_type, s64 ticks_until_completion)
{
  dvdt_start_read_internal(dvdt, true, output_address, dvd_offset, length, partition, reply_type,
                           ticks_until_completion);
}

static void dvdt_start_read_internal(dvd_thread_t* dvdt, bool copy_to_ram, u32 output_address,
                                     u64 dvd_offset, u32 length, const DiscIO::Partition& partition,
                                     dvd_reply_t reply_type, s64 ticks_until_completion)
{
  ASSERT(core_is_cpu_thread());

  auto& core_timing = dvdt->system->GetCoreTiming();

  const bool lent = dvdt->num_lent_reads < DVDT_MAX_LENT_READS && dvdt->disc &&
                    dvdt->disc->View(dvd_offset, length, partition);
  const u64 id = dvdt->next_id++;
  /* written where it is kept */
  dvd_read_request_t* const request =
      lent ? &dvdt->lent_reads[dvdt->num_lent_reads] :
             static_cast<dvd_read_request_t*>(work_queue_item(&dvdt->work_queue));

  std::memset(static_cast<void*>(request), 0, sizeof(*request));
  request->copy_to_ram = copy_to_ram;
  request->output_address = output_address;
  request->dvd_offset = dvd_offset;
  request->length = length;
  request->partition = partition;
  request->reply_type = reply_type;
  request->id = id;
  request->time_started_ticks = ct_ticks(&core_timing);

  if (lent)
  {
    dvdt->file_logger.Log(*dvdt->disc, partition, dvd_offset);
    dvdt->disc->Prefetch(dvd_offset, length, partition);
    dvdt->num_lent_reads++;
  }
  else
  {
    work_queue_push(&dvdt->work_queue, request);
  }
  ct_schedule_event(&core_timing, ticks_until_completion, dvdt->finish_read, id, CT_FROM_CPU);
}

bool dvdt_read_now(dvd_thread_t* dvdt, u8* to, u64 dvd_offset, u32 length)
{
  dvd_read_request_t* request;
  dvd_read_result_t* node;
  u64 id;
  const u8* view;
  bool done;

  if (!dvdt->disc || !length)
    return false;
  view = dvdt->disc->View(dvd_offset, length, DiscIO::PARTITION_NONE);
  if (view)
  {
    std::memcpy(to, view, length);
    return true;
  }

  id = dvdt->next_id++;
  request = static_cast<dvd_read_request_t*>(work_queue_item(&dvdt->work_queue));
  std::memset(static_cast<void*>(request), 0, sizeof(*request));
  request->dvd_offset = dvd_offset;
  request->length = length;
  request->partition = DiscIO::PARTITION_NONE;
  request->reply_type = DVD_REPLY_DIRECT;
  request->id = id;
  dvdt->direct_to = to;
  work_queue_push(&dvdt->work_queue, request);
  while (!(node = dvdt_take_result(dvdt, id)))
  {
    const int key = retro_eventcount_prepare_wait(&dvdt->result_ready);
    if (!mpsc_stack_empty(&dvdt->result_queue))
    {
      retro_eventcount_cancel_wait(&dvdt->result_ready);
      continue;
    }
    retro_eventcount_commit_wait(&dvdt->result_ready, key);
  }
  done = node->size == length;
  mpsc_stack_push(&dvdt->free_results, &node->link);
  return done;
}

static void dvdt_materialize_lent_reads(dvd_thread_t* dvdt)
{
  for (int i = 0; i < dvdt->num_lent_reads; i++)
  {
    const dvd_read_request_t& request = dvdt->lent_reads[i];
    const u8* data =
        dvdt->disc ? dvdt->disc->View(request.dvd_offset, request.length, request.partition) : NULL;
    dvd_read_result_t* const node = dvdt_take_spare_result(dvdt, data ? request.length : 0);
    if (!node)
      continue;
    node->request = request;
    if (data && request.length)
    {
      std::memcpy(node->data, data, request.length);
      node->size = request.length;
    }
    dvdt_keep_result(dvdt, node);
  }
  dvdt->num_lent_reads = 0;
}

static void dvdt_global_finish_read(Core::System& system, u64 id, s64 cycles_late)
{
  dvdt_finish_read(&system.GetDVDThread(), id, cycles_late);
}

static void dvdt_finish_read(dvd_thread_t* dvdt, u64 id, s64 cycles_late)
{
  for (int i = 0; i < dvdt->num_lent_reads; i++)
  {
    if (dvdt->lent_reads[i].id != id)
      continue;

    const dvd_read_request_t request = dvdt->lent_reads[i];
    dvdt->lent_reads[i] = dvdt->lent_reads[--dvdt->num_lent_reads];

    // the disc is the one the read started on: a change materializes lent reads first
    const u8* data = dvdt->disc->View(request.dvd_offset, request.length, request.partition);
    if (request.copy_to_ram)
      mem_copy_to_emu(&dvdt->system->GetMemory(), request.output_address, data, request.length);
    dvdi_finish_executing_command(&dvdt->system->GetDVDInterface(), request.reply_type,
                                  DVD_INTERRUPT_TRANSFER_COMPLETE, cycles_late, data,
                                  request.length);
    return;
  }

  // The DVD thread may finish reads in a different order than they are wanted, so results
  // are looked up by id: in the map a savestate load filled, else among those that arrived.
  dvd_read_result_t* node = NULL;
  mpsc_stack_node_t** link;
  for (link = &dvdt->kept_results; *link; link = &(*link)->next)
  {
    if (reinterpret_cast<dvd_read_result_t*>(*link)->request.id == id)
    {
      node = reinterpret_cast<dvd_read_result_t*>(*link);
      *link = node->link.next;
      break;
    }
  }
  while (!node && !(node = dvdt_take_result(dvdt, id)))
  {
    const int key = retro_eventcount_prepare_wait(&dvdt->result_ready);
    if (!mpsc_stack_empty(&dvdt->result_queue))
    {
      retro_eventcount_cancel_wait(&dvdt->result_ready);
      continue;
    }
    retro_eventcount_commit_wait(&dvdt->result_ready, key);
  }
  // We have now obtained the right ReadResult.

  const dvd_read_request_t& request = node->request;
  const u8* const data = node->data;
  const size_t size = node->size;

  DEBUG_LOG(DVDINTERFACE, "Disc has been read. Emulated time including delay: %" PRIu64 " us.",
            (u64)((ct_ticks(&dvdt->system->GetCoreTiming()) - request.time_started_ticks) /
                  (st_ticks_per_second(&dvdt->system->GetSystemTimers()) / 1000000)));

  auto& dvd_interface = dvdt->system->GetDVDInterface();
  dvd_interrupt_t interrupt;
  if (size != request.length)
  {
    PanicAlert("The disc could not be read (at %#" PRIx64 " - %#" PRIx64 ").",
               (u64)request.dvd_offset, (u64)(request.dvd_offset + request.length));

    dvdi_set_drive_error(&dvd_interface, DVD::DriveError::ReadError);
    interrupt = DVD_INTERRUPT_ERROR;
  }
  else
  {
    if (request.copy_to_ram)
    {
      auto& memory = dvdt->system->GetMemory();
      mem_copy_to_emu(&memory, request.output_address, data, request.length);
    }

    interrupt = DVD_INTERRUPT_TRANSFER_COMPLETE;
  }

  // Notify the emulated software that the command has been executed
  dvdi_finish_executing_command(&dvd_interface, request.reply_type, interrupt, cycles_late, data,
                                size);

  mpsc_stack_push(&dvdt->free_results, &node->link);
}

// DVD thread. A result to fill: one handed back, or a new one while none has been.
static dvd_read_result_t* dvdt_take_free_result(dvd_thread_t* dvdt)
{
  mpsc_stack_node_t* node;
  if (!dvdt->worker_free)
    dvdt->worker_free = mpsc_stack_drain(&dvdt->free_results);
  node = dvdt->worker_free;
  if (!node)
    return static_cast<dvd_read_result_t*>(std::calloc(1, sizeof(dvd_read_result_t)));
  dvdt->worker_free = node->next;
  return reinterpret_cast<dvd_read_result_t*>(node);
}

// DVD thread. item is the dvd_read_request_t of a read to make.
static void dvdt_process_read_request(void* user, void* item)
{
  dvd_thread_t* const dvdt = (dvd_thread_t*)user;
  const dvd_read_request_t* const request = (const dvd_read_request_t*)item;

  dvdt->file_logger.Log(*dvdt->disc, request->partition, request->dvd_offset);

  dvd_read_result_t* const node = dvdt_take_free_result(dvdt);
  node->request = *request;
  node->size = 0;
  if (request->reply_type == DVD_REPLY_DIRECT)
  {
    if (node->request.length &&
        dvdt->disc->Read(request->dvd_offset, request->length, dvdt->direct_to, request->partition))
    {
      node->size = request->length;
    }
    mpsc_stack_push(&dvdt->result_queue, &node->link);
    retro_eventcount_notify(&dvdt->result_ready);
    return;
  }
  if (node->capacity < request->length)
  {
    // grows to the largest read, then stays
    u8* const grown = static_cast<u8*>(std::realloc(node->data, request->length));
    if (grown)
    {
      node->data = grown;
      node->capacity = request->length;
    }
  }
  if (node->capacity >= request->length &&
      dvdt->disc->Read(request->dvd_offset, request->length, node->data, request->partition))
  {
    node->size = request->length;
  }

  mpsc_stack_push(&dvdt->result_queue, &node->link);
  retro_eventcount_notify(&dvdt->result_ready);
}
