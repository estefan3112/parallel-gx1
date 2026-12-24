/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI_DeviceGBA.h"

#include <stdlib.h>

#include <queues/mpsc_stack.h>

#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/NetSocket.h"
#include "Common/Thread.h"
#include "Core/CoreTiming.h"
#include "Core/HW/SystemTimers.h"

#define GBA_DATA_PORT 0xd6ba  /* "dolphin gba" */
#define GBA_CLOCK_PORT 0xc10c /* "clock" */
#define GBA_CLOCK_RATE 16777216u

#define GBA_WRITE_SIZE 5

/* The connections. A thread of their own accepts them, and the CPU thread takes them as its devices
 * have none. */

typedef struct gba_socket
{
   mpsc_stack_node_t link; /* first: the drained chain is cast back */
   int socket;
} gba_socket_t;

typedef struct gba_connections
{
   mpsc_stack_t accepted;   /* pushed by the thread */
   mpsc_stack_node_t *head; /* the CPU thread's, the oldest first */
   mpsc_stack_node_t *tail;
} gba_connections_t;

static gba_connections_t s_data;
static gba_connections_t s_clocks;
static sthread_t *s_thread;
static common_flag_t s_is_running;

static void accept_connection(gba_connections_t *connections, int listener)
{
   gba_socket_t *node;
   const int socket = net_tcp_accept(listener);
   if (socket < 0)
      return;
   node = (gba_socket_t*)calloc(1, sizeof(*node));
   if (!node)
      abort();
   node->socket = socket;
   mpsc_stack_push(&connections->accepted, &node->link);
}

/* The oldest of them, or -1 */
static int take_connection(gba_connections_t *connections)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&connections->accepted));
   int socket;

   if (node)
   {
      if (connections->head)
         connections->tail->next = node;
      else
         connections->head = node;
      while (node->next)
         node = node->next;
      connections->tail = node;
   }

   node = connections->head;
   if (!node)
      return -1;
   connections->head = node->next;
   socket            = ((gba_socket_t*)node)->socket;
   free(node);
   return socket;
}

static void accept_connections(void *data)
{
   const int listener       = net_tcp_listen(GBA_DATA_PORT);
   const int clock_listener = listener < 0 ? -1 : net_tcp_listen(GBA_CLOCK_PORT);
   (void)data;
   common_set_current_thread_name("GBA Connection Waiter");
   if (clock_listener >= 0)
   {
      while (common_flag_is_set(&s_is_running))
      {
         accept_connection(&s_data, listener);
         accept_connection(&s_clocks, clock_listener);
         /* Look for a connection once a frame. */
         frame_clock_wait_until(frame_clock_now() + 1, &s_is_running.val);
      }
      net_close(clock_listener);
   }
   if (listener >= 0)
      net_close(listener);
}

void si_gba_shutdown_connections(void)
{
   int socket;
   if (!s_thread)
      return;
   common_flag_set(&s_is_running, false);
   frame_clock_wake_all();
   common_join_thread(&s_thread);
   /* The ones no device took */
   while ((socket = take_connection(&s_data)) >= 0)
      net_close(socket);
   while ((socket = take_connection(&s_clocks)) >= 0)
      net_close(socket);
}

/* The device */

typedef enum gba_action
{
   GBA_SEND_COMMAND,
   GBA_WAIT_TRANSFER_TIME /* and then receive the response */
} gba_action_t;

typedef struct si_gba
{
   si_device_t base; /* first */
   gba_action_t next_action;
   u8 last_command;
   u64 sent_ticks;

   int socket; /* -1 where there is none, as the next */
   int clock_socket;
   u64 last_slice_ticks; /* of the last word on the clock, 0 before the first */
   bool is_booted;       /* it has answered */
} si_gba_t;

si_device_t *si_gba_new(const si_device_t *base)
{
   si_gba_t *const gba = (si_gba_t*)calloc(1, sizeof(*gba));
   if (!gba)
      abort();
   gba->base         = *base;
   gba->socket       = -1;
   gba->clock_socket = -1;
   if (!s_thread)
   {
      common_flag_set(&s_is_running, true);
      s_thread = sthread_create(accept_connections, NULL);
   }
   return &gba->base;
}

static void close_clock(si_gba_t *gba)
{
   if (gba->clock_socket >= 0)
      net_close(gba->clock_socket);
   gba->clock_socket = -1;
}

static void disconnect(si_gba_t *gba)
{
   if (gba->socket >= 0)
      net_close(gba->socket);
   gba->socket           = -1;
   gba->last_slice_ticks = 0;
   gba->is_booted        = false;
   close_clock(gba);
}

void si_gba_deinit(si_device_t *device)
{
   disconnect((si_gba_t*)device);
}

/* The emulator is told how far to run: up to now */
static void sync_clock(si_gba_t *gba)
{
   const u64 now              = ct_ticks(core_system_timing(gba->base.system));
   const u32 ticks_per_second = st_ticks_per_second(core_system_timers(gba->base.system));
   u32 slice;
   u8 bytes[4];

   if (gba->clock_socket < 0 && (gba->clock_socket = take_connection(&s_clocks)) < 0)
      return;

   slice = gba->last_slice_ticks == 0
      ? ticks_per_second / 60 : (u32)(now - gba->last_slice_ticks);
   slice = (u32)((u64)slice * GBA_CLOCK_RATE / ticks_per_second);
   gba->last_slice_ticks = now;

   bytes[0] = (u8)(slice >> 24);
   bytes[1] = (u8)(slice >> 16);
   bytes[2] = (u8)(slice >> 8);
   bytes[3] = (u8)slice;
   if (net_tcp_send(gba->clock_socket, bytes, sizeof(bytes)) < 0)
      close_clock(gba);
}

static bool connect_gba(si_gba_t *gba)
{
   if (gba->socket < 0)
   {
      gba->socket = take_connection(&s_data);
      if (gba->socket >= 0)
         net_set_blocking(gba->socket, false);
   }
   return gba->socket >= 0;
}

static void send_command(si_gba_t *gba, const u8 *buffer)
{
   u8 byte;
   /* Clear out any replies we might have timed out waiting for */
   while (net_tcp_recv(gba->socket, &byte, 1) > 0)
      ;
   if (net_tcp_send(gba->socket, buffer, buffer[0] == SI_COMMAND_WRITE_GBA ? GBA_WRITE_SIZE : 1)
         < 0)
      disconnect(gba);
}

/* Right into the buffer; 0 where there is no response */
static int receive_response(si_gba_t *gba, u8 *buffer)
{
   size_t size = 1;
   int received;

   if (gba->last_command == SI_COMMAND_RESET || gba->last_command == SI_COMMAND_STATUS)
      size = 3;
   else if (gba->last_command == SI_COMMAND_READ_GBA)
      size = 5;

   if (gba->socket < 0)
      return 0;
   if (gba->is_booted)
      net_wait_readable(gba->socket, 1000);
   received = net_tcp_recv(gba->socket, buffer, size);
   if (received < 0)
   {
      disconnect(gba);
      return 0;
   }
   gba->is_booted = received > 0;
   return received;
}

int si_gba_transfer_interval(si_device_t *device)
{
   return si_gba_transfer_time(core_system_timers(device->system),
         ((si_gba_t*)device)->last_command);
}

int si_gba_run_buffer(si_device_t *device, u8 *buffer)
{
   si_gba_t *const gba = (si_gba_t*)device;
   const u64 now       = ct_ticks(core_system_timing(device->system));
   int received;

   if (gba->next_action == GBA_SEND_COMMAND)
   {
      sync_clock(gba);
      if (!connect_gba(gba))
         return -1;
      gba->last_command = buffer[0];
      gba->sent_ticks   = now;
      gba->next_action  = GBA_WAIT_TRANSFER_TIME;
      send_command(gba, buffer);
      return 0;
   }

   /* It is asked again after the interval */
   if (gba->next_action == GBA_WAIT_TRANSFER_TIME
         && si_gba_transfer_interval(device) > (int)(now - gba->sent_ticks))
      return 0;

   gba->next_action = GBA_SEND_COMMAND;
   received         = receive_response(gba, buffer);
   return received ? received : -1;
}
