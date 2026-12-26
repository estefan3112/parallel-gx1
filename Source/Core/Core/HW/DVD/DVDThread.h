/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_DVD_THREAD_H
#define CORE_HW_DVD_DVD_THREAD_H

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_common_api.h>
#include <rthreads/retro_eventcount.h>

#include "Common/CommonTypes.h"
#include "Common/WorkQueue.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/FileMonitor.h"
#include "Core/SystemC.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeC.h"

RETRO_BEGIN_DECLS

struct ct_event_type;
struct es_blob;
struct pointer_wrap;

/* A read of the disc, as the DVD thread is asked for it; a state saves it whole, so the layout
 * stays. */
typedef struct dvd_read_request
{
   bool copy_to_ram;
   u32 output_address;
   u64 dvd_offset;
   u32 length;
   u64 partition;

   /* This determines which code DVDInterface will run to reply to the emulated software. We can't
    * use callbacks, because function pointers can't be stored in savestates. */
   dvd_reply_t reply;

   /* IDs are used to uniquely identify a request. They must not be identical to IDs of any other
    * requests that currently exist, but it's fine to re-use IDs of requests that have existed in
    * the past. */
   u64 id;

   u64 time_started_ticks; /* only saved in states */
} dvd_read_request_t;

/* A read done: results travel from the DVD thread to the CPU thread through a lock-free stack */
typedef struct dvd_read_result
{
   mpsc_stack_node_t link; /* first: the drained chain is cast back */
   dvd_read_request_t request;
   u8 *data; /* malloc'd, kept across uses */
   u32 size; /* octets read; not request.length when the read failed */
   u32 capacity;
} dvd_read_result_t;

/* Results go back for the DVD thread to fill again, buffers and all. dvdt_start makes
 * DVDT_RESULTS_START of them with DVDT_RESULT_ROOM each: a read into emulated RAM is at most a DVD
 * ECC block. */
#define DVDT_RESULTS_START 64
#define DVDT_RESULT_ROOM   0x8000

/* Reads the disc image can lend: no DVD thread and no buffer, the bytes copied straight from the
 * image when they are due. */
#define DVDT_MAX_LENT_READS 64

/* The thread that reads the disc, and what it read on the way back to the CPU thread, which all of
 * the functions are for */
struct dvd_thread
{
   struct ct_event_type *event_finish_read;

   u64 next_id;

   work_queue_t work_queue; /* of dvd_read_request_t */

   /* the CPU thread takes the results all at once into result_chain, oldest first, and wakes on
    * result_ready */
   mpsc_stack_t free_results;
   mpsc_stack_node_t *worker_free; /* DVD thread only */
   mpsc_stack_t result_queue;
   retro_eventcount_t result_ready;
   mpsc_stack_node_t *result_chain; /* CPU thread only */
   /* Results a savestate holds or held, in order of id: a read finishing looks here first */
   mpsc_stack_node_t *kept_results; /* CPU thread only */

   /* their pages are prefetched when the read starts */
   dvd_read_request_t lent_reads[DVDT_MAX_LENT_READS]; /* CPU thread only */
   unsigned num_lent_reads;

   disc_volume_t *disc; /* owned */
   /* where the DVD thread reads dvdt_read_now's request to, handed over with it */
   u8 *direct_to;

   file_monitor_t file_monitor;

   core_system_t *system;
};

void dvdt_construct(dvd_thread_t *dvdt, core_system_t *system);
void dvdt_destroy(dvd_thread_t *dvdt);

void dvdt_start(dvd_thread_t *dvdt);
void dvdt_stop(dvd_thread_t *dvdt);
void dvdt_do_state(dvd_thread_t *dvdt, struct pointer_wrap *p);

/* Takes disc, NULL for none, and closes the one it had */
void dvdt_set_disc(dvd_thread_t *dvdt, disc_volume_t *disc);
bool dvdt_has_disc(const dvd_thread_t *dvdt);
/* Whether the disc in the drive is that of the running game */
bool dvdt_is_inserted_disc_running(dvd_thread_t *dvdt);
/* As dvdi_update_running_game_metadata, for a partition */
bool dvdt_update_running_game_metadata(dvd_thread_t *dvdt, u64 partition, const u64 *title_id);
/* The TMD and the ticket of a partition, lent by the disc that is in the drive */
const struct es_blob *dvdt_tmd(dvd_thread_t *dvdt, u64 partition);
const struct es_blob *dvdt_ticket(dvd_thread_t *dvdt, u64 partition);

/* These need a disc; what is read is there when so many ticks have passed. dvdt_start_read lends
 * it to dvdi_finish_executing_command. */
void dvdt_start_read(dvd_thread_t *dvdt, u64 dvd_offset, u32 length, u64 partition,
      dvd_reply_t reply, s64 ticks_until_completion);
void dvdt_start_read_to_emulated_ram(dvd_thread_t *dvdt, u32 output_address, u64 dvd_offset,
      u32 length, u64 partition, dvd_reply_t reply, s64 ticks_until_completion);
/* Length bytes from offset of a GameCube disc into to, on the CPU thread, done when it returns:
 * lent from the image where it can be, else read by the DVD thread straight into to while the CPU
 * thread waits for it, as it waits for any read that is due. No emulated time passes and the drive
 * is not told. False when there is no disc or the read fails. */
bool dvdt_read_now(dvd_thread_t *dvdt, u8 *to, u64 dvd_offset, u32 length);

RETRO_END_DECLS

#endif
