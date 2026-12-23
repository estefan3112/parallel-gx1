// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"

#include "Common/WorkQueueThread.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/FileMonitor.h"

#include "DiscIO/Volume.h"

#include <queues/mpsc_stack.h>
#include <rthreads/retro_eventcount.h>

struct pointer_wrap;
namespace Core
{
class System;
}
typedef struct ct_event_type ct_event_type_t;
namespace DiscIO
{
struct Partition;
}

namespace DiscIO
{
enum class Platform;
class Volume;
}  // namespace DiscIO

namespace IOS::ES
{
class TMDReader;
class TicketReader;
}  // namespace IOS::ES

namespace DVD
{
enum class ReplyType : u32;

}  // namespace DVD

/* A read of the disc, as the DVD thread is asked for it; a state saves it whole, so the layout
 * stays. */
typedef struct dvd_read_request
{
  bool copy_to_ram;
  u32 output_address;
  u64 dvd_offset;
  u32 length;
  DiscIO::Partition partition;

  /* This determines which code DVDInterface will run to reply to the emulated software. We
   * can't use callbacks, because function pointers can't be stored in savestates. */
  DVD::ReplyType reply_type;

  /* IDs are used to uniquely identify a request. They must not be identical to IDs of any other
   * requests that currently exist, but it's fine to re-use IDs of requests that have existed in
   * the past. */
  u64 id;

  /* Only used for logging */
  u64 time_started_ticks;
} dvd_read_request_t;

/* A read done: results travel from the DVD thread to the CPU thread through a lock-free stack */
typedef struct dvd_read_result
{
  mpsc_stack_node_t link; /* first: the drained chain is cast back */
  dvd_read_request_t request;
  u8* data; /* malloc'd, kept across uses */
  u32 size; /* octets read; not request.length when the read failed */
  u32 capacity;
} dvd_read_result_t;

/* Results go back for the DVD thread to fill again, buffers and all. dvdt_start makes
 * DVDT_RESULTS_START of them with DVDT_RESULT_ROOM each: a read into emulated RAM is at most a
 * DVD ECC block. */
#define DVDT_RESULTS_START 64
#define DVDT_RESULT_ROOM 0x8000

/* Reads the disc image can lend: no DVD thread and no buffer, the bytes copied straight from the
 * image when they are due. */
#define DVDT_MAX_LENT_READS 64

/* The thread that reads the disc, and what it read on the way back to the CPU thread. A plain
 * struct and functions on it, as everything here is to be. */
typedef struct dvd_thread
{
  ct_event_type_t* finish_read;

  u64 next_id;

  Common::WorkQueueThreadSP<dvd_read_request_t> work_queue;

  /* the CPU thread takes the results all at once into result_chain, oldest first, and wakes on
   * result_ready */
  mpsc_stack_t free_results;
  mpsc_stack_node_t* worker_free; /* DVD thread only */
  mpsc_stack_t result_queue;
  retro_eventcount_t result_ready;
  mpsc_stack_node_t* result_chain; /* CPU thread only */
  /* Results a savestate holds or held, in order of id: a read finishing looks here first */
  mpsc_stack_node_t* kept_results; /* CPU thread only */

  /* their pages are prefetched when the read starts */
  dvd_read_request_t lent_reads[DVDT_MAX_LENT_READS]; /* CPU thread only */
  int num_lent_reads;

  DiscIO::Volume* disc; /* owned */
  /* where the DVD thread reads dvdt_read_now's request to, handed over with it */
  u8* direct_to;

  FileMonitor::FileLogger file_logger;

  Core::System* system;
} dvd_thread_t;

void dvdt_construct(dvd_thread_t* dvdt, Core::System* system);
void dvdt_destroy(dvd_thread_t* dvdt);

void dvdt_start(dvd_thread_t* dvdt);
void dvdt_stop(dvd_thread_t* dvdt);
void dvdt_do_state(dvd_thread_t* dvdt, struct pointer_wrap* p);

/* takes disc, freeing the one it had */
void dvdt_set_disc(dvd_thread_t* dvdt, DiscIO::Volume* disc);
bool dvdt_has_disc(const dvd_thread_t* dvdt);

bool dvdt_has_wii_hashes(const dvd_thread_t* dvdt);
DiscIO::Platform dvdt_disc_type(const dvd_thread_t* dvdt);
u64 dvdt_partition_offset_to_raw_offset(dvd_thread_t* dvdt, u64 offset,
                                        const DiscIO::Partition& partition);
IOS::ES::TMDReader dvdt_get_tmd(dvd_thread_t* dvdt, const DiscIO::Partition& partition);
IOS::ES::TicketReader dvdt_get_ticket(dvd_thread_t* dvdt, const DiscIO::Partition& partition);
bool dvdt_is_inserted_disc_running(dvd_thread_t* dvdt);
/* Returns true and calls SConfig::SetRunningGameMetadata(Volume&, Partition&) if both of the
 * following conditions are true:
 * - A disc is inserted
 * - title_id is NULL, or the disc's title ID */
bool dvdt_update_running_game_metadata(dvd_thread_t* dvdt, const DiscIO::Partition& partition,
                                       const u64* title_id);

void dvdt_start_read(dvd_thread_t* dvdt, u64 dvd_offset, u32 length,
                     const DiscIO::Partition& partition, DVD::ReplyType reply_type,
                     s64 ticks_until_completion);
/* Length bytes from offset of a GameCube disc into to, on the CPU thread, done when it returns:
 * lent from the image where it can be, else read by the DVD thread straight into to while the
 * CPU thread waits for it, as it waits for any read that is due. No emulated time passes and the
 * drive is not told. False when there is no disc or the read fails. */
bool dvdt_read_now(dvd_thread_t* dvdt, u8* to, u64 dvd_offset, u32 length);
void dvdt_start_read_to_emulated_ram(dvd_thread_t* dvdt, u32 output_address, u64 dvd_offset,
                                     u32 length, const DiscIO::Partition& partition,
                                     DVD::ReplyType reply_type, s64 ticks_until_completion);
