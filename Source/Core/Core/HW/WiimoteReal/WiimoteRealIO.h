/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEREAL_WIIMOTEREAL_IO_H
#define CORE_HW_WIIMOTEREAL_WIIMOTEREAL_IO_H

/* What the hosts' ways to a real Wii Remote (IOWin.c, IOhidapi.c) and WiimoteReal.c have in
 * common */

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/Event.h"
#include "Common/Flag.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"

RETRO_BEGIN_DECLS

/* The 4 most significant bits of a report's first byte are 0x50 where it is sent on the control
 * channel, as on Windows, and 0xA0 where on the interrupt channel */
#ifdef _WIN32
#define WIIMOTE_REAL_SET_REPORT 0x50
#else
#define WIIMOTE_REAL_SET_REPORT 0xA0
#endif
#define WIIMOTE_REAL_INPUT  (WIIMOTE_REAL_SET_REPORT | HID_PARAM_INPUT)
#define WIIMOTE_REAL_OUTPUT (WIIMOTE_REAL_SET_REPORT | HID_PARAM_OUTPUT)

typedef struct wiimote_real wiimote_real_t;

/* A host's way to a remote. Every report has its HID header first. */
typedef struct wiimote_real_io
{
   bool (*open)(wiimote_real_t *remote);
   void (*close)(wiimote_real_t *remote);
   /* Up to WM_MAX_PAYLOAD bytes into data, waiting a while for them: how many, 0 for an error,
    * -1 where none came */
   int (*read)(wiimote_real_t *remote, uint8_t *data);
   /* 0 for an error */
   int (*write)(wiimote_real_t *remote, const uint8_t *data, size_t size);
   /* Has a read return right away; NULL where none waits long */
   void (*wake)(wiimote_real_t *remote);
   /* Frees what the host's own struct has, the remote closed; NULL for nothing */
   void (*release)(wiimote_real_t *remote);
} wiimote_real_io_t;

/* The start of the host's own struct */
struct wiimote_real
{
   hid_source_t source;
   mpsc_stack_node_t link; /* among those found, on the way to the manager */
   const wiimote_real_io_t *io;
   char *id; /* what tells it from the others the host has */

   sthread_t *write_thread;
   common_event_t ready;    /* the write thread has opened it, or could not */
   common_flag_t run;       /* the read and the write thread */
   retro_atomic_int_t open; /* the host has it open */
   retro_atomic_int_t index;
   retro_atomic_int_t linked; /* what it sends is taken */
   retro_spsc_t read_reports;
   retro_spsc_t write_reports;
   retro_eventcount_t write_wake;

   /* The settings, which a callback of theirs changes */
   size_t config_callback_id;
   retro_atomic_int_t speaker_allowed;
   retro_atomic_int_t dump_port;
   /* The sockets the Balance Board's reports are sent to the dump port with, -1 for none: the read
    * thread's and the write thread's */
   int read_dump_socket;
   int write_dump_socket;

   /* The thread that has the remote: the manager, or the CPU thread while it is in a slot */
   uint8_t last_report[WM_MAX_PAYLOAD];
   uint8_t last_report_size;
   /* Of what was sent, to drop rumble reports that change nothing, and speaker data nobody hears */
   bool speaker_enabled;
   bool speaker_muted;
   bool rumble;

   bool is_balance_board;
};

/* A remote of the host's, size bytes with its own struct, which starts with it; NULL for none.
 * wiimote_real_free frees it. */
wiimote_real_t *wiimote_real_new(size_t size, const wiimote_real_io_t *io, const char *id);
void wiimote_real_free(wiimote_real_t *remote);
/* Whether it is open, opened now if it was not */
bool wiimote_real_open(wiimote_real_t *remote);
/* Asks the remote itself; on the scanner's thread */
bool wiimote_real_ask_is_balance_board(wiimote_real_t *remote);

/* The scanner's thread: whether there is no remote of that id, and one that was found, which the
 * manager takes */
bool wiimote_real_is_new(const char *id);
void wiimote_real_found(wiimote_real_t *remote, bool is_balance_board);

/* By a device's name, or its USB id, NULL for no name */
bool wiimote_real_is_remote_name(const wchar_t *name);
bool wiimote_real_is_balance_board_name(const wchar_t *name);
bool wiimote_real_is_known_device(uint16_t vid, uint16_t pid);

/* The hosts' scanners, on the scanner's thread. find looks for the remotes that are attached, and
 * with inquire for new ones too, where the host can. */
#ifdef _WIN32
void wiimote_win_start(void);
void wiimote_win_stop(void);
void wiimote_win_find(bool inquire);
/* Pairs remotes in discoverable mode for good, and forgets every one paired */
void wiimote_win_pair(void);
void wiimote_win_forget(void);
#endif
#ifdef HAVE_HIDAPI
void wiimote_hidapi_start(void);
void wiimote_hidapi_stop(void);
void wiimote_hidapi_find(void);
#endif

RETRO_END_DECLS

#endif
