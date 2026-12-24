/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_BBA_TAP_SERVER_CONNECTION_H
#define CORE_HW_EXI_BBA_TAP_SERVER_CONNECTION_H

/* A connection to a tapserver, which the broadband adapter and the modem can be on. The CPU thread
 * makes all of the calls. */

#include "Common/SocketContext.h" /* first, for Winsock's sake */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/CommonTypes.h"
#include "Common/Flag.h"

RETRO_BEGIN_DECLS

/* On the connection's thread, with each frame that comes: it is lent */
typedef void (*tap_server_receive_t)(void *user, const u8 *data, size_t size);

typedef struct tap_server
{
   common_socket_context_t socket_context;
   tap_server_receive_t receive;
   void *user;
   char *destination;   /* owned */
   u8 *frame;           /* owned: the one that comes */
   size_t max_frame_size;
   sthread_t *read_thread;
   common_flag_t is_stopping;
   /* Set by the thread when the server went, and it ended */
   retro_atomic_int_t is_gone;
   int fd;
   int waker;
} tap_server_t;

/* destination is a host and port with a colon between, or a Unix socket's path */
void tap_server_init(tap_server_t *server, const char *destination, size_t max_frame_size,
      tap_server_receive_t receive, void *user);
void tap_server_deinit(tap_server_t *server);

/* Connects, where it is not connected now; true where it is */
bool tap_server_activate(tap_server_t *server);
void tap_server_deactivate(tap_server_t *server);

bool tap_server_send(tap_server_t *server, const u8 *frame, u32 size);
/* Sends every whole HDLC frame in data. The bytes up to the end of the last one sent are done
 * with; how many that is, whether or not all could be sent. */
size_t tap_server_send_hdlc(tap_server_t *server, const u8 *data, size_t size);

RETRO_END_DECLS

#endif
