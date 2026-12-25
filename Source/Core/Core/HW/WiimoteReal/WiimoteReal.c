/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteReal/WiimoteReal.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Quiesce.h"
#include "Common/Swap.h"
#include "Common/Thread.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/DataReport.h"
#include "Core/HW/WiimoteReal/WiimoteRealIO.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"
#include "Core/SystemC.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#define LOG_NOTICE  COMMON_LOG_LNOTICE, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_ERROR   COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_WARNING COMMON_LOG_LWARNING, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_INFO    COMMON_LOG_LINFO, COMMON_LOG_WIIMOTE, __FILE__, __LINE__

/* The records each ring holds: over a second of input at a remote's 200 reports a second */
#define REPORT_RING_RECORDS 256

/* In frames of the frontend's */
#define POOL_FRAMES         (5 * 60) /* a remote no slot takes is kept this long */
#define MANAGER_TICK_FRAMES 15
#define SCAN_FRAMES         30
#define WRITE_TEST_FRAMES   60 /* without a report sent */
#define OPEN_RETRY_FRAMES   6

/* How often in a row a remote asked what it is may have nothing to say */
#define SILENT_READS_MAX 5

#define MAX_POOL_REMOTES 16
/* The number a remote in the pool has, for messages */
#define POOL_INDEX 99

/* What the manager is asked for, one bit each */
#define ASK_STOP             1
#define ASK_POPULATE         2
#define ASK_SOURCE_CHANGE(i) (4 << (i))
#define ASK_SOURCE_CHANGES   (((1 << MAX_BBMOTES) - 1) << 2)

/* The scanner's modes */
enum
{
   SCAN_MODE_NONE = 0,
   SCAN_MODE_CONTINUOUS,
   SCAN_MODE_ONCE
};

/* What the threads hand each other in the rings. A record never straddles a ring's end, so each is
 * written and read where it is. */
typedef struct read_record
{
   uint8_t size;
   uint8_t data[WM_MAX_PAYLOAD];
   uint8_t padding[32 - 1 - WM_MAX_PAYLOAD];
} read_record_t;

typedef struct write_record
{
   uint64_t frame; /* sent once the frame clock is there */
   uint8_t size;
   uint8_t data[WM_MAX_PAYLOAD];
} write_record_t;

typedef char record_size_check[sizeof(read_record_t) == 32 && sizeof(write_record_t) == 32 ? 1
      : -1];

/* The ids of the remotes there are, so none is taken twice, one after another with their
 * terminators. The scanner reads them and adds to them, a remote that goes takes its own out; each
 * change swaps in a copy. */
typedef struct known_ids
{
   quiesce_node_t node; /* first: what frees it has this */
   size_t size;         /* of ids, in bytes */
   char ids[1];
} known_ids_t;

typedef struct pool_entry
{
   wiimote_real_t *remote;
   uint64_t frame; /* it came at */
} pool_entry_t;

/* A slot's remote, given to or taken from the CPU thread by the manager */
typedef struct slot_change
{
   unsigned index;
   wiimote_real_t *remote;
} slot_change_t;

static quiesce_t s_known_ids_quiesce;
static retro_atomic_ptr_t s_known_ids;

/* The remotes in the slots. One changes only in a job the manager gives the CPU thread, so the
 * emulated Bluetooth, which keeps the pointer, never sees one go away under it. */
static retro_atomic_ptr_t s_slots[MAX_BBMOTES];

/* The manager's: remotes no open slot takes, oldest first */
static pool_entry_t s_pool[MAX_POOL_REMOTES];
static unsigned s_pool_count;

/* What the manager is to do. It waits on the frame clock, which also wakes it for this. */
static mpsc_stack_t s_found; /* the remotes', by their link */
static retro_atomic_int_t s_asks;

static sthread_t *s_scan_thread;
static common_flag_t s_running; /* the scanner and the manager */
static retro_atomic_int_t s_scan_requested;
static retro_atomic_int_t s_scan_mode; /* SCAN_MODE_* */

/* The ids */

static void free_known_ids(quiesce_node_t *node)
{
   free(node);
}

static bool has_id(const known_ids_t *known, const char *id)
{
   const char *p;
   if (!known)
      return false;
   for (p = known->ids; p < known->ids + known->size; p += strlen(p) + 1)
   {
      if (!strcmp(p, id))
         return true;
   }
   return false;
}

/* add put in, where it is not there, and remove taken out; NULL for neither */
static void edit_known_ids(const char *add, const char *remove)
{
   quiesce_enter(&s_known_ids_quiesce);
   for (;;)
   {
      known_ids_t *const known = (known_ids_t*)retro_atomic_load_acquire_ptr(&s_known_ids);
      const bool adding        = add && !has_id(known, add);
      const size_t add_size    = adding ? strlen(add) + 1 : 0;
      known_ids_t *next;
      char *out;

      if (!adding && !(remove && has_id(known, remove)))
         break;
      next = (known_ids_t*)malloc(sizeof(*next) + (known ? known->size : 0) + add_size);
      if (!next)
         break;
      out = next->ids;
      if (known)
      {
         const char *p = known->ids;
         while (p < known->ids + known->size)
         {
            const size_t length = strlen(p) + 1;
            if (!remove || strcmp(p, remove))
            {
               memcpy(out, p, length);
               out += length;
            }
            p += length;
         }
      }
      if (adding)
      {
         memcpy(out, add, add_size);
         out += add_size;
      }
      next->size = (size_t)(out - next->ids);
      if (!next->size)
      {
         free(next);
         next = NULL;
      }

      if (retro_atomic_cas_ptr(&s_known_ids, known, next))
      {
         if (known)
            quiesce_retire(&s_known_ids_quiesce, &known->node, free_known_ids);
         break;
      }
      free(next);
   }
   quiesce_exit(&s_known_ids_quiesce);
}

bool wiimote_real_is_new(const char *id)
{
   bool is_new;
   quiesce_enter(&s_known_ids_quiesce);
   is_new = !has_id((const known_ids_t*)retro_atomic_load_acquire_ptr(&s_known_ids), id);
   quiesce_exit(&s_known_ids_quiesce);
   return is_new;
}

/* Wii software too looks at the start of a name only */

bool wiimote_real_is_remote_name(const wchar_t *name)
{
   return name && !wcsncmp(name, L"Nintendo RVL-CNT", 16);
}

bool wiimote_real_is_balance_board_name(const wchar_t *name)
{
   return name && !wcsncmp(name, L"Nintendo RVL-WBC", 16);
}

bool wiimote_real_is_known_device(uint16_t vid, uint16_t pid)
{
   return vid == 0x057e && (pid == 0x0306 || pid == 0x0330);
}

/* What is sent to a remote. The thread that has the remote writes the ring. */

static int remote_number(wiimote_real_t *remote)
{
   return retro_atomic_load_acquire_int(&remote->index) + 1;
}

/* A report of an id and size bytes, first and then rest, once frame has come. With the ring full
 * the host has stopped taking reports, and the write thread is about to give the remote up: it is
 * dropped. */
static void queue_report(wiimote_real_t *remote, uint64_t frame, uint8_t id, size_t size,
      uint8_t first, const uint8_t *rest)
{
   void *span;
   write_record_t *record;

   if (size + 2 > WM_MAX_PAYLOAD)
   {
      common_log(LOG_WARNING,
            "Wiimote %d: dropped a %u-byte report, longer than a Wii Remote takes",
            remote_number(remote), (unsigned)size + 2);
      return;
   }
   if (!retro_spsc_write_reserve(&remote->write_reports, &span, sizeof(*record)))
      return;
   record          = (write_record_t*)span;
   record->frame   = frame;
   record->size    = (uint8_t)(size + 2);
   record->data[0] = WIIMOTE_REAL_OUTPUT;
   record->data[1] = id;
   record->data[2] = first;
   if (size > 1)
      memcpy(record->data + 3, rest, size - 1);
   retro_spsc_write_end(&remote->write_reports, sizeof(*record));
   retro_eventcount_notify(&remote->write_wake);
}

/* One that is sent right away, unless it is of the rumble only, and changes nothing */
static void send_report(wiimote_real_t *remote, uint8_t id, size_t size, uint8_t first,
      const uint8_t *rest)
{
   if (size)
   {
      const bool rumble = first & 1;
      if (id == WM_OUTPUT_RUMBLE && rumble == remote->rumble)
         return;
      if (id == WM_OUTPUT_SPEAKER_ENABLE)
         remote->speaker_enabled = (first & 4) != 0;
      else if (id == WM_OUTPUT_SPEAKER_MUTE)
         remote->speaker_muted = (first & 4) != 0;
      remote->rumble = rumble;
   }
   queue_report(remote, 0, id, size, first, rest);
}

/* The four lights, one bit each */
static void send_leds(wiimote_real_t *remote, unsigned leds)
{
   send_report(remote, WM_OUTPUT_LED, 1, (uint8_t)(leds << 4), NULL);
}

/* How a remote that was just switched on reports; the rumble stops too */
static void reset_reporting(wiimote_real_t *remote)
{
   const uint8_t mode       = WM_INPUT_CORE;
   remote->last_report_size = 0;
   send_report(remote, WM_OUTPUT_REPORT_MODE, 2, 0, &mode);
}

/* Shakes it for some 200 ms, and asks for its status */
static void greet(wiimote_real_t *remote)
{
   const uint64_t now = frame_clock_now();
   const uint8_t mode = WM_INPUT_CORE;
   queue_report(remote, now, WM_OUTPUT_REPORT_MODE, 2, 1, &mode);
   queue_report(remote, now + 12, WM_OUTPUT_REQUEST_STATUS, 1, 0, NULL);
}

static void unlink_remote(wiimote_real_t *remote)
{
   retro_atomic_store_release_int(&remote->linked, 0);
   reset_reporting(remote);
}

/* What the emulated Bluetooth has it as (HidSource.h) */

static void source_set_index(hid_source_t *source, uint8_t index)
{
   (void)source;
   (void)index;
}

static void source_linked(hid_source_t *source)
{
   wiimote_real_t *const remote = (wiimote_real_t*)source;
   retro_atomic_store_release_int(&remote->linked, 1);
   /* what came before is not for this */
   retro_spsc_skip(&remote->read_reports, retro_spsc_read_avail(&remote->read_reports));
   reset_reporting(remote);
}

static void source_unlinked(hid_source_t *source)
{
   unlink_remote((wiimote_real_t*)source);
}

static void source_prepare(hid_source_t *source, bool is_sensor_bar_on)
{
   /* it has its controls itself */
   (void)source;
   (void)is_sensor_bar_on;
}

static bool is_data_report(const uint8_t *data, unsigned size)
{
   return size >= 2 && data[1] >= WM_INPUT_CORE;
}

/* Remotes send 200 reports a second once a Wii has the connection in sniff mode, which a PC's
 * Bluetooth does not do, and then only 100. Games send no speaker data unless it is near 200, and
 * some have other trouble, so the last data report can be repeated; but that stops some games from
 * seeing motion gestures. */
static void source_update(hid_source_t *source)
{
   wiimote_real_t *const remote = (wiimote_real_t*)source;
   const void *span;
   size_t avail;

   if (!config_get_bool(&MAIN_REAL_WII_REMOTE_REPEAT_REPORTS)
         || !is_data_report(remote->last_report, remote->last_report_size))
      remote->last_report_size = 0;

   /* The latest data report, or the first that is something else. The ring's end can part what is
    * there in two. */
   while ((avail = retro_spsc_read_begin(&remote->read_reports, &span)) >= sizeof(read_record_t))
   {
      const read_record_t *record = (const read_record_t*)span;
      const size_t last           = avail / sizeof(*record) - 1;
      size_t i                    = 0;
      bool is_data;

      while ((is_data = is_data_report(record[i].data, record[i].size)) && i < last)
         i++;
      remote->last_report_size = record[i].size;
      memcpy(remote->last_report, record[i].data, record[i].size);
      retro_spsc_read_end(&remote->read_reports, (i + 1) * sizeof(*record));
      if (!is_data)
         break;
   }

   if (remote->last_report_size)
      wiimote_device_report(source->target, remote->last_report[0], remote->last_report + 1,
            remote->last_report_size - 1u);
}

static void source_output(hid_source_t *source, const uint8_t *data, uint32_t size)
{
   wiimote_real_t *const remote = (wiimote_real_t*)source;
   uint8_t id, first;

   if (!size)
   {
      common_log(LOG_WARNING, "Wiimote %d: dropped an empty report", remote_number(remote));
      return;
   }
   id    = data[0];
   first = size > 1 ? data[1] : 0;
   size--;

   /* A remote with every light off looks as if it was not connected: it gets them all */
   if (id == WM_OUTPUT_LED && !(first & 0xf0))
      first |= 0xf0;
   /* Only the rumble of speaker data that is not to be heard */
   else if (id == WM_OUTPUT_SPEAKER_DATA
         && (!retro_atomic_load_acquire_int(&remote->speaker_allowed) || !remote->speaker_enabled
               || remote->speaker_muted))
   {
      id     = WM_OUTPUT_RUMBLE;
      size   = 1;
      first &= 1;
   }
   send_report(remote, id, size, first, data + 2);
}

static bool source_is_button_held(hid_source_t *source)
{
   const wiimote_real_t *const remote = (const wiimote_real_t*)source;
   return remote->last_report_size >= 4
      && wm_data_buttons(wm_data_layout_of(remote->last_report[1]), remote->last_report + 2);
}

static const hid_source_ops_t s_source_ops = {
   source_set_index,
   source_linked,
   source_unlinked,
   source_prepare,
   source_update,
   source_output,
   source_is_button_held
};

/* A remote and its threads */

static void refresh_config(void *user)
{
   wiimote_real_t *const remote = (wiimote_real_t*)user;
   retro_atomic_store_release_int(&remote->speaker_allowed,
         config_get_bool(&MAIN_WIIMOTE_ENABLE_SPEAKER) ? 1 : 0);
   retro_atomic_store_release_int(&remote->dump_port, config_get_int(&MAIN_BB_DUMP_PORT));
}

wiimote_real_t *wiimote_real_new(size_t size, const wiimote_real_io_t *io, const char *id)
{
   wiimote_real_t *const remote = (wiimote_real_t*)calloc(1, size);
   const size_t id_size         = strlen(id) + 1;

   if (!remote)
      return NULL;
   remote->id = (char*)malloc(id_size);
   if (!remote->id
         || !retro_spsc_init(&remote->read_reports, REPORT_RING_RECORDS * sizeof(read_record_t))
         || !retro_spsc_init(&remote->write_reports, REPORT_RING_RECORDS * sizeof(write_record_t)))
   {
      retro_spsc_free(&remote->read_reports);
      free(remote->id);
      free(remote);
      return NULL;
   }
   memcpy(remote->id, id, id_size);
   remote->source.ops        = &s_source_ops;
   remote->io                = io;
   remote->read_dump_socket  = -1;
   remote->write_dump_socket = -1;
   retro_eventcount_init(&remote->write_wake);
   common_event_init(&remote->ready);
   remote->config_callback_id = common_config_add_callback(refresh_config, remote);
   refresh_config(remote);
   return remote;
}

bool wiimote_real_open(wiimote_real_t *remote)
{
   if (!retro_atomic_load_acquire_int(&remote->open))
   {
      if (!remote->io->open(remote))
         return false;
      retro_atomic_store_release_int(&remote->open, 1);
   }
   return true;
}

static bool is_open(wiimote_real_t *remote)
{
   return retro_atomic_load_acquire_int(&remote->open) != 0;
}

static void close_remote(wiimote_real_t *remote)
{
   if (retro_atomic_exchange_int(&remote->open, 0))
      remote->io->close(remote);
}

void wiimote_real_free(wiimote_real_t *remote)
{
   if (!remote)
      return;
   if (remote->write_thread)
   {
      /* which stops the read thread */
      common_flag_set(&remote->run, false);
      retro_eventcount_notify(&remote->write_wake);
      common_join_thread(&remote->write_thread);
   }
   close_remote(remote);
   if (remote->io->release)
      remote->io->release(remote);
   /* closed: the scanner can have it again */
   edit_known_ids(NULL, remote->id);

   common_config_remove_callback(remote->config_callback_id);
   if (remote->read_dump_socket >= 0)
      net_close(remote->read_dump_socket);
   if (remote->write_dump_socket >= 0)
      net_close(remote->write_dump_socket);
   retro_eventcount_free(&remote->write_wake);
   common_event_free(&remote->ready);
   retro_spsc_free(&remote->write_reports);
   retro_spsc_free(&remote->read_reports);
   free(remote->id);
   free(remote);
}

/* A Balance Board's report to the dump port, where there is one */
static void dump_report(wiimote_real_t *remote, int *sock, const uint8_t *data, size_t size)
{
   const int port = retro_atomic_load_acquire_int(&remote->dump_port);
   if (port <= 0 || retro_atomic_load_acquire_int(&remote->index) != WIIMOTE_BALANCE_BOARD)
      return;
   if (*sock < 0)
      *sock = net_udp_open(0);
   if (*sock >= 0)
      net_udp_sendto(*sock, data, size, net_loopback_ipv4(), (uint16_t)port);
}

static void read_thread_func(void *data)
{
   wiimote_real_t *const remote = (wiimote_real_t*)data;

   common_set_current_thread_name("Wiimote Read Thread");

   while (common_flag_is_set(&remote->run))
   {
      /* Into the ring; with it full, the core has stopped taking reports, and it is dropped */
      read_record_t scratch;
      read_record_t *record = &scratch;
      void *span;
      int size;
      bool keep, reserved;

      reserved = retro_spsc_write_reserve(&remote->read_reports, &span, sizeof(*record));
      if (reserved)
         record = (read_record_t*)span;
      size = remote->io->read(remote, record->data);
      keep = size > 0 && retro_atomic_load_acquire_int(&remote->linked);
      if (keep)
         dump_report(remote, &remote->read_dump_socket, record->data, sizeof(record->data));
      if (reserved)
      {
         record->size = (uint8_t)size;
         retro_spsc_write_end(&remote->read_reports, keep ? sizeof(*record) : 0);
      }

      if (!size)
      {
         common_log(LOG_WARNING, "Reading from Wiimote %d failed.", remote_number(remote));
         common_flag_set(&remote->run, false);
         retro_eventcount_notify(&remote->write_wake);
      }
   }
}

/* The write thread: the next report, once it is time for it, NULL for none */
static const write_record_t *due_report(wiimote_real_t *remote)
{
   const void *span;
   const write_record_t *record;
   if (retro_spsc_peek_span(&remote->write_reports, &span) < sizeof(*record))
      return NULL;
   record = (const write_record_t*)span;
   return record->frame <= frame_clock_now() ? record : NULL;
}

static void write_thread_func(void *data)
{
   wiimote_real_t *const remote = (wiimote_real_t*)data;
   sthread_t *read_thread;
   uint64_t last_write;
   bool ok;

   common_set_current_thread_name("Wiimote Write Thread");

   ok = wiimote_real_open(remote);
   /* Once more a few frames later, it might take a moment to settle. The manager waits on this:
    * with the core on the way out, no more frames come. */
   if (!ok && frame_clock_wait_until(frame_clock_now() + OPEN_RETRY_FRAMES, &s_running.val))
      ok = wiimote_real_open(remote);
   common_event_set(&remote->ready);
   if (!ok)
      return;

   read_thread = sthread_create(read_thread_func, remote);
   last_write  = frame_clock_now();

   while (common_flag_is_set(&remote->run))
   {
      const write_record_t *const record = due_report(remote);
      int written;

      if (record)
      {
         dump_report(remote, &remote->write_dump_socket, record->data, record->size);
         written = remote->io->write(remote, record->data, record->size);
         retro_spsc_skip(&remote->write_reports, sizeof(*record));
      }
      else if (frame_clock_now() - last_write >= WRITE_TEST_FRAMES)
      {
         /* Windows and the DolphinBar notice that a remote has gone by a write only. This one also
          * keeps the rumble from being stuck. The manager wakes this thread for it. */
         static const uint8_t rumble_off[] = { WIIMOTE_REAL_OUTPUT, WM_OUTPUT_RUMBLE, 0 };
         written = remote->io->write(remote, rumble_off, sizeof(rumble_off));
      }
      else
      {
         const int key = retro_eventcount_prepare_wait(&remote->write_wake);
         if (due_report(remote) || !common_flag_is_set(&remote->run))
            retro_eventcount_cancel_wait(&remote->write_wake);
         else
            retro_eventcount_commit_wait(&remote->write_wake, key);
         continue;
      }

      last_write = frame_clock_now();
      if (written <= 0)
      {
         common_log(LOG_WARNING, "Writing to Wiimote %d failed.", remote_number(remote));
         common_flag_set(&remote->run, false);
      }
   }

   if (remote->io->wake)
      remote->io->wake(remote);
   common_join_thread(&read_thread);

   common_log(LOG_NOTICE, "Disconnecting Wiimote %d.", remote_number(remote));
   close_remote(remote);
}

/* The manager: its threads running, whether it is open */
static bool connect_remote(wiimote_real_t *remote, int index)
{
   retro_atomic_store_release_int(&remote->index, index);
   if (!remote->write_thread)
   {
      common_flag_set(&remote->run, true);
      remote->write_thread = sthread_create(write_thread_func, remote);
      if (!remote->write_thread)
         return false;
      common_event_wait(&remote->ready);
   }
   return is_open(remote);
}

bool wiimote_real_ask_is_balance_board(wiimote_real_t *remote)
{
   /* The extension started, by 0x55 to 0xa400f0 and 0x00 to 0xa400fb */
   static const uint8_t start_extension[2][WM_MAX_PAYLOAD] = {
      { WIIMOTE_REAL_OUTPUT, WM_OUTPUT_WRITE_DATA, 0x04, 0xa4, 0x00, 0xf0, 0x01, 0x55 },
      { WIIMOTE_REAL_OUTPUT, WM_OUTPUT_WRITE_DATA, 0x04, 0xa4, 0x00, 0xfb, 0x01, 0x00 }
   };
   static const uint8_t request_status[] = { WIIMOTE_REAL_OUTPUT, WM_OUTPUT_REQUEST_STATUS, 0 };
   /* Two bytes at 0xa400fe, which tell the extension */
   static const uint8_t read_extension_id[] = { WIIMOTE_REAL_OUTPUT, WM_OUTPUT_READ_DATA, 0x04,
      0xa4, 0x00, 0xfe, 0x02, 0x00 };
   uint8_t data[WM_MAX_PAYLOAD];
   unsigned silent = 0;
   const wiimote_real_io_t *const io = remote->io;

   if (!wiimote_real_open(remote))
      return false;
   if (       io->write(remote, start_extension[0], sizeof(start_extension[0])) <= 0
         || io->write(remote, start_extension[1], sizeof(start_extension[1])) <= 0
         || io->write(remote, request_status, sizeof(request_status)) <= 0)
   {
      common_log(LOG_ERROR, "Failed to start the extension of a Wiimote.");
      return false;
   }

   /* It may send other reports before the answers, but does not have to answer at all */
   while (silent < SILENT_READS_MAX && common_flag_is_set(&s_running))
   {
      const int size = io->read(remote, data);
      if (!size)
         return false;
      if (size < 0)
      {
         silent++;
         continue;
      }

      if (data[1] == WM_INPUT_STATUS && size >= 2 + (int)sizeof(wm_input_status_t))
      {
         const wm_input_status_t *const status = (const wm_input_status_t*)(data + 2);
         /* A Balance Board is its extension */
         if (!status->extension
               || io->write(remote, read_extension_id, sizeof(read_extension_id)) <= 0)
            return false;
         silent = 0;
      }
      else if (data[1] == WM_INPUT_READ_DATA_REPLY
            && size >= 1 + (int)sizeof(wm_input_read_data_reply_t))
      {
         const wm_input_read_data_reply_t *const reply =
            (const wm_input_read_data_reply_t*)(data + 1);
         const uint16_t address = common_swap16(reply->address);
         if (address != 0x00fe)
         {
            common_log(LOG_ERROR, "A Wiimote sent the data at address %X, not its extension's id",
                  (unsigned)address);
            return false;
         }
         return reply->data[0] == 0x04 && reply->data[1] == 0x02;
      }
      else if (data[1] == WM_INPUT_ACK && size >= 1 + (int)sizeof(wm_input_ack_t))
      {
         const wm_input_ack_t *const ack = (const wm_input_ack_t*)(data + 1);
         if (ack->acknowledged_id == WM_OUTPUT_READ_DATA && ack->error_code != WM_ERROR_NONE)
         {
            common_log(LOG_WARNING,
                  "Failed to read a Wiimote's extension's id: taken for no Balance Board.");
            return false;
         }
      }
   }
   return false;
}

/* The manager */

static void ask_manager(int asks)
{
   retro_atomic_fetch_or_int(&s_asks, asks);
   frame_clock_wake_all();
}

static wiimote_real_t *slot_remote(unsigned index)
{
   return (wiimote_real_t*)retro_atomic_load_acquire_ptr(&s_slots[index]);
}

static bool is_slot_open(unsigned index)
{
   return config_get_int(&WIIMOTE_SOURCES[index]) == WIIMOTE_SOURCE_REAL && !slot_remote(index);
}

/* The CPU thread: the slot's remote into the change, or the other way round, and the emulated
 * Bluetooth told */
static void swap_slot_on_cpu(void *context)
{
   slot_change_t *const change = (slot_change_t*)context;
   change->remote = (wiimote_real_t*)retro_atomic_exchange_ptr(&s_slots[change->index],
         change->remote);
   wiimote_update_source(change->index);
}

static wiimote_real_t *swap_slot(unsigned index, wiimote_real_t *remote)
{
   slot_change_t change;
   change.index  = index;
   change.remote = remote;
   core_run_on_cpu_thread(core_system_instance(), swap_slot_on_cpu, &change);
   return change.remote;
}

static void stop_slots_on_cpu(void *context)
{
   unsigned i;
   (void)context;
   for (i = 0; i < MAX_BBMOTES; i++)
   {
      wiimote_real_t *const remote = slot_remote(i);
      if (remote && is_open(remote))
         unlink_remote(remote);
   }
}

/* Whether the slot was to have a remote and took this one: *remote is then what is left to be
 * freed, NULL unless the CPU thread had gone and did not do it */
static bool put_in_slot(wiimote_real_t **remote, unsigned index)
{
   if (!is_slot_open(index))
      return false;
   if (!connect_remote(*remote, (int)index))
   {
      common_log(LOG_ERROR, "Failed to connect real wiimote.");
      return false;
   }
   greet(*remote);
   send_leds(*remote, 1u << (index % WIIMOTE_BALANCE_BOARD));

   *remote = swap_slot(index, *remote);
   common_log(LOG_NOTICE, "Connected real wiimote to slot %u.", index + 1);
   return true;
}

/* Frees it, and keeps the others in order */
static void remove_from_pool(unsigned index)
{
   wiimote_real_free(s_pool[index].remote);
   s_pool_count--;
   memmove(&s_pool[index], &s_pool[index + 1], (s_pool_count - index) * sizeof(s_pool[0]));
}

/* Takes the remote */
static void add_to_pool(wiimote_real_t *remote)
{
   if (s_pool_count == MAX_POOL_REMOTES)
      common_log(LOG_ERROR, "Too many real wiimotes waiting in the pool.");
   else if (!connect_remote(remote, POOL_INDEX))
      common_log(LOG_ERROR, "Failed to connect real wiimote.");
   else
   {
      unlink_remote(remote);
      s_pool[s_pool_count].remote = remote;
      s_pool[s_pool_count].frame  = frame_clock_now();
      s_pool_count++;
      return;
   }
   wiimote_real_free(remote);
}

static void fill_slots(void)
{
   unsigned i;
   for (i = 0; i < MAX_WIIMOTES && s_pool_count; i++)
   {
      if (put_in_slot(&s_pool[0].remote, i))
         remove_from_pool(0);
   }
}

static void run_asks(void)
{
   const int asks          = retro_atomic_exchange_int(&s_asks, 0);
   mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&s_found));
   bool populate           = (asks & (ASK_POPULATE | ASK_SOURCE_CHANGES)) != 0;
   unsigned i;

   if (asks & ASK_STOP)
      core_run_on_cpu_thread(core_system_instance(), stop_slots_on_cpu, NULL);

   for (i = 0; i < MAX_BBMOTES; i++)
   {
      wiimote_real_t *remote;
      if (!(asks & ASK_SOURCE_CHANGE(i)))
         continue;
      remote = swap_slot(i, NULL);
      /* The pool is not for Balance Boards */
      if (remote && i != WIIMOTE_BALANCE_BOARD)
         add_to_pool(remote);
      else
         wiimote_real_free(remote);
   }

   while (node)
   {
      wiimote_real_t *remote =
         (wiimote_real_t*)((char*)node - offsetof(wiimote_real_t, link));
      node = node->next;
      if (remote->is_balance_board)
      {
         if (!put_in_slot(&remote, WIIMOTE_BALANCE_BOARD))
            common_log(LOG_NOTICE, "No open slot for real balance board.");
         wiimote_real_free(remote);
      }
      else
      {
         add_to_pool(remote);
         populate = true;
      }
   }

   if (populate)
      ciface_platform_populate_devices(fill_slots);
}

static void manager_tick(uint8_t pool_leds)
{
   unsigned i;

   for (i = 0; i < MAX_BBMOTES; i++)
   {
      wiimote_real_t *const remote = slot_remote(i);
      if (!remote)
         continue;
      if (!is_open(remote))
         wiimote_real_free(swap_slot(i, NULL));
      else
         /* to look at its later reports, and how long it has not sent one */
         retro_eventcount_notify(&remote->write_wake);
   }

   for (i = 0; i < s_pool_count;)
   {
      wiimote_real_t *const remote = s_pool[i].remote;
      if (!is_open(remote))
      {
         common_log(LOG_INFO, "Removing disconnected wiimote pool entry.");
         remove_from_pool(i);
      }
      else if (frame_clock_now() - s_pool[i].frame > POOL_FRAMES)
      {
         common_log(LOG_INFO, "Removing expired wiimote pool entry.");
         remove_from_pool(i);
      }
      else
      {
         send_leds(remote, pool_leds);
         i++;
      }
   }
}

static void manager_thread_func(void *data)
{
   uint64_t next_tick = frame_clock_now();
   uint8_t pool_leds  = 0xa; /* and 0x5, in turn */
   (void)data;

   common_set_current_thread_name("Wiimote Pool Thread");

   while (common_flag_is_set(&s_running))
   {
      run_asks();

      if (frame_clock_now() < next_tick)
      {
         const int key = frame_clock_prepare_wait();
         if (       retro_atomic_load_acquire_int(&s_asks) || !mpsc_stack_empty(&s_found)
               || !common_flag_is_set(&s_running) || frame_clock_now() >= next_tick)
            frame_clock_cancel_wait();
         else
            frame_clock_commit_wait(key);
         continue;
      }
      next_tick = frame_clock_now() + MANAGER_TICK_FRAMES;
      manager_tick(pool_leds);
      pool_leds ^= 0xf;
   }
}

/* The scanner */

void wiimote_real_found(wiimote_real_t *remote, bool is_balance_board)
{
   remote->is_balance_board = is_balance_board;
   edit_known_ids(remote->id, NULL);
   mpsc_stack_push(&s_found, &remote->link);
   frame_clock_wake_all();
}

static void set_scan_mode(int mode)
{
   retro_atomic_store_release_int(&s_scan_mode, mode);
   retro_atomic_store_release_int(&s_scan_requested, 1);
   frame_clock_wake_all();
}

static bool is_remote_wanted(void)
{
   unsigned i;
   /* The passthrough has the remotes itself, and a GameCube none */
   if (       config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED)
         || (!core_is_uninitialized(core_system_instance()) && !core_system_is_wii()))
      return false;
   for (i = 0; i < MAX_BBMOTES; i++)
   {
      if (is_slot_open(i))
         return true;
   }
   return false;
}

static void scan_thread_func(void *data)
{
   sthread_t *manager_thread = sthread_create(manager_thread_func, NULL);
   (void)data;

   common_set_current_thread_name("Wiimote Scanning Thread");
   common_log(LOG_NOTICE, "Wiimote scanning thread has started.");

   /* Started and stopped here: macOS's HID manager is to be opened and closed on one thread */
#ifdef _WIN32
   wiimote_win_start();
#endif
#ifdef HAVE_HIDAPI
   wiimote_hidapi_start();
#endif

   while (common_flag_is_set(&s_running))
   {
      const uint64_t next_scan = frame_clock_now() + SCAN_FRAMES;
      bool inquire;

      for (;;)
      {
         const int key = frame_clock_prepare_wait();
         if (       !common_flag_is_set(&s_running) || frame_clock_now() >= next_scan
               || retro_atomic_exchange_int(&s_scan_requested, 0))
         {
            frame_clock_cancel_wait();
            break;
         }
         frame_clock_commit_wait(key);
      }
      if (!common_flag_is_set(&s_running))
         break;
      if (!is_remote_wanted())
         continue;

      /* Remotes that are attached, a DolphinBar's among them, are looked for without a scan too */
      inquire = retro_atomic_cas_int(&s_scan_mode, SCAN_MODE_ONCE, SCAN_MODE_NONE)
         || retro_atomic_load_acquire_int(&s_scan_mode) != SCAN_MODE_NONE;
      (void)inquire;
#ifdef _WIN32
      wiimote_win_find(inquire);
#endif
#ifdef HAVE_HIDAPI
      wiimote_hidapi_find();
#endif
   }

#ifdef HAVE_HIDAPI
   wiimote_hidapi_stop();
#endif
#ifdef _WIN32
   wiimote_win_stop();
#endif
   common_join_thread(&manager_thread);
   common_log(LOG_NOTICE, "Wiimote scanning thread has stopped.");
}

void wiimote_real_init(void)
{
#ifndef SKIP_WIMOTESCANNER_THREAD
   if (!s_scan_thread)
   {
      common_flag_set(&s_running, true);
      s_scan_thread = sthread_create(scan_thread_func, NULL);
      common_log(LOG_NOTICE, "The real Wiimotes are started");
   }
#endif
   set_scan_mode(config_get_bool(&MAIN_WIIMOTE_CONTINUOUS_SCANNING) ? SCAN_MODE_CONTINUOUS
         : SCAN_MODE_NONE);
}

void wiimote_real_stop(void)
{
   ask_manager(ASK_STOP);
}

void wiimote_real_shutdown(void)
{
   mpsc_stack_node_t *node;
   unsigned i;

   common_flag_set(&s_running, false);
   frame_clock_wake_all();
   common_join_thread(&s_scan_thread);
   common_log(LOG_NOTICE, "The real Wiimotes are shut down");

   /* The manager has gone, and what it had is this thread's */
   for (i = 0; i < MAX_BBMOTES; i++)
      wiimote_real_free(swap_slot(i, NULL));
   while (s_pool_count)
      remove_from_pool(s_pool_count - 1);
   for (node = mpsc_stack_drain(&s_found); node;)
   {
      wiimote_real_t *const remote =
         (wiimote_real_t*)((char*)node - offsetof(wiimote_real_t, link));
      node = node->next;
      wiimote_real_free(remote);
   }
   retro_atomic_store_release_int(&s_asks, 0);
}

void wiimote_real_scan_once(void)
{
   if (!config_get_bool(&MAIN_WIIMOTE_CONTINUOUS_SCANNING))
      set_scan_mode(SCAN_MODE_ONCE);
}

void wiimote_real_populate_devices(void)
{
   ask_manager(ASK_POPULATE);
}

void wiimote_real_source_changed(unsigned index)
{
   ask_manager(ASK_SOURCE_CHANGE(index));
}

hid_source_t *wiimote_real_hid_source(unsigned index)
{
   wiimote_real_t *const remote = slot_remote(index);
   return remote ? &remote->source : NULL;
}
