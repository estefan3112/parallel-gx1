/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceGecko.h"

#include <stdint.h>
#include <stdlib.h>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Thread.h"

#define GECKO_LOG(level, type) level, COMMON_LOG_##type, __FILE__, __LINE__

#define GECKO_IDENT 0x04700000u
#define GECKO_OK 0x04000000u
#define GECKO_RECEIVED 0x08000000u

/* The commands, in the top 4 bits */
#define GECKO_LED_OFF 0x7
#define GECKO_LED_ON 0x8
#define GECKO_INIT 0x9
#define GECKO_RECV 0xa
#define GECKO_SEND 0xb
#define GECKO_CHECK_SEND 0xc
#define GECKO_CHECK_RECV 0xd

#define GECKO_FIRST_PORT 0xd6ec /* "dolphin gecko" */
#define GECKO_NUM_PORTS 11

/* Bytes held each way; the Gecko moves one at a time, so this is ample */
#define GECKO_FIFO_SIZE (64 * 1024)
/* The most moved at once between them and the socket */
#define GECKO_CHUNK_SIZE 1024

typedef struct exi_gecko
{
   exi_device_t base;
   /* The bytes between the CPU thread and the client's, one ring each way */
   retro_spsc_t send_fifo;
   retro_spsc_t recv_fifo;
   sthread_t *client_thread;
   common_flag_t client_running;
   /* Set by the client's thread when the peer went and it closed the socket */
   retro_atomic_int_t client_gone;
   /* The connection, -1 for none; the CPU thread replaces it */
   int client;
} exi_gecko_t;

/* A connection no Gecko has taken */
typedef struct gecko_socket
{
   mpsc_stack_node_t link; /* first: it is cast back */
   int fd;
} gecko_socket_t;

/* The one server all of them have, there while there is a Gecko */
static u32 s_num_geckos;
static sthread_t *s_server_thread;
static common_flag_t s_server_running;
/* From the server's thread to the CPU thread, then the CPU thread's own queue, oldest first */
static mpsc_stack_t s_accepted;
static mpsc_stack_node_t *s_waiting;
static mpsc_stack_node_t *s_waiting_last;

static void gecko_server_thread(void *user)
{
   int server = -1;
   u16 port   = GECKO_FIRST_PORT;
   (void)user;

   common_set_current_thread_name("Gecko Connection Waiter");

   for (; port < GECKO_FIRST_PORT + GECKO_NUM_PORTS; port++)
   {
      server = net_tcp_listen(port);
      if (server >= 0)
         break;
   }
   if (server < 0)
      return;

   common_log(GECKO_LOG(COMMON_LOG_LNOTICE, CORE), "USBGecko: Listening on TCP port %u",
         (unsigned)port);

   while (common_flag_is_set(&s_server_running))
   {
      const int fd = net_tcp_accept(server);
      if (fd >= 0)
      {
         gecko_socket_t *const accepted = (gecko_socket_t*)malloc(sizeof(*accepted));
         if (accepted)
         {
            accepted->fd = fd;
            mpsc_stack_push(&s_accepted, &accepted->link);
         }
         else
            net_close(fd);
      }

      /* Look for a connection once a frame */
      frame_clock_wait_until(frame_clock_now() + 1, &s_server_running.val);
   }
   net_close(server);
}

/* The connection that waits the longest, or -1 */
static int gecko_take_connection(void)
{
   gecko_socket_t *taken;
   int fd;
   /* The stack gives the newest first: they go oldest first behind those taken before */
   mpsc_stack_node_t *const drained = mpsc_stack_reverse(mpsc_stack_drain(&s_accepted));

   if (drained)
   {
      if (s_waiting_last)
         s_waiting_last->next = drained;
      else
         s_waiting = drained;
      for (s_waiting_last = drained; s_waiting_last->next;)
         s_waiting_last = s_waiting_last->next;
   }

   if (!s_waiting)
      return -1;
   taken     = (gecko_socket_t*)s_waiting;
   s_waiting = s_waiting->next;
   if (!s_waiting)
      s_waiting_last = NULL;
   fd = taken->fd;
   free(taken);
   return fd;
}

static void gecko_client_thread(void *user)
{
   exi_gecko_t *const gecko = (exi_gecko_t*)user;
   bool is_connected        = net_set_blocking(gecko->client, false);

   common_set_current_thread_name("Gecko Client");

   while (is_connected && common_flag_is_set(&gecko->client_running))
   {
      bool did_nothing = true;
      const void *sent;
      void *room;
      /* Each right from or into its ring. While that is full the peer's bytes stay with it. */
      size_t size = retro_spsc_write_begin(&gecko->recv_fifo, &room);
      if (size)
      {
         const int got = net_tcp_recv(gecko->client, room,
               size < GECKO_CHUNK_SIZE ? size : GECKO_CHUNK_SIZE);
         retro_spsc_write_end(&gecko->recv_fifo, got > 0 ? (size_t)got : 0);
         if (got < 0)
            is_connected = false;
         else if (got > 0)
            did_nothing = false;
      }

      size = retro_spsc_read_begin(&gecko->send_fifo, &sent);
      if (size)
      {
         const int done = net_tcp_send(gecko->client, sent,
               size < GECKO_CHUNK_SIZE ? size : GECKO_CHUNK_SIZE);
         retro_spsc_read_end(&gecko->send_fifo, done > 0 ? (size_t)done : 0);
         if (done < 0)
            is_connected = false;
         else if (done > 0)
            did_nothing = false;
      }

      /* Idle: look again next frame */
      if (did_nothing && is_connected)
         frame_clock_wait_until(frame_clock_now() + 1, &gecko->client_running.val);
   }

   net_close(gecko->client);
   retro_atomic_store_release_int(&gecko->client_gone, 1);
}

static void gecko_stop_client(exi_gecko_t *gecko)
{
   if (!gecko->client_thread)
      return;
   common_flag_set(&gecko->client_running, false);
   frame_clock_wake_all();
   common_join_thread(&gecko->client_thread);
   gecko->client = -1;
}

static void gecko_connect(exi_gecko_t *gecko)
{
   const int fd = gecko_take_connection();
   if (fd < 0)
      return;

   gecko_stop_client(gecko);
   /* Both ends are quiet now */
   retro_spsc_clear(&gecko->recv_fifo);
   retro_spsc_clear(&gecko->send_fifo);

   gecko->client = fd;
   retro_atomic_store_release_int(&gecko->client_gone, 0);
   common_flag_set(&gecko->client_running, true);
   gecko->client_thread = sthread_create(gecko_client_thread, gecko);
   if (!gecko->client_thread)
   {
      net_close(fd);
      gecko->client = -1;
   }
}

exi_device_t *exi_gecko_new(void)
{
   exi_gecko_t *const gecko = (exi_gecko_t*)calloc(1, sizeof(*gecko));
   if (!gecko || !retro_spsc_init(&gecko->send_fifo, GECKO_FIFO_SIZE)
         || !retro_spsc_init(&gecko->recv_fifo, GECKO_FIFO_SIZE))
      abort();
   gecko->base.device_class = EXI_CLASS_GECKO;
   gecko->client            = -1;

   if (s_num_geckos++ == 0)
   {
      common_flag_set(&s_server_running, true);
      s_server_thread = sthread_create(gecko_server_thread, NULL);
   }
   return &gecko->base;
}

void exi_gecko_free(exi_device_t *device)
{
   exi_gecko_t *const gecko = (exi_gecko_t*)device;

   gecko_stop_client(gecko);

   if (--s_num_geckos == 0)
   {
      int fd;
      common_flag_set(&s_server_running, false);
      frame_clock_wake_all();
      if (s_server_thread)
         common_join_thread(&s_server_thread);
      while ((fd = gecko_take_connection()) >= 0)
         net_close(fd);
   }

   retro_spsc_free(&gecko->send_fifo);
   retro_spsc_free(&gecko->recv_fifo);
   free(gecko);
}

void exi_gecko_imm_read_write(exi_device_t *device, u32 *data)
{
   exi_gecko_t *const gecko = (exi_gecko_t*)device;

   if (gecko->client < 0 || retro_atomic_load_acquire_int(&gecko->client_gone))
      gecko_connect(gecko);

   switch (*data >> 28)
   {
      case GECKO_LED_OFF:
         common_log(GECKO_LOG(COMMON_LOG_LNOTICE, CORE), "USBGecko: No LEDs for you!");
         break;
      case GECKO_LED_ON:
         common_log(GECKO_LOG(COMMON_LOG_LNOTICE, CORE),
               "USBGecko: A piercing blue light is now shining in your general direction");
         break;
      case GECKO_INIT:
         *data = GECKO_IDENT;
         break;
      case GECKO_RECV:
      {
         u8 byte;
         if (retro_spsc_read(&gecko->recv_fifo, &byte, 1) == 1)
            *data = GECKO_RECEIVED | ((u32)byte << 16);
         break;
      }
      case GECKO_SEND:
      {
         const u8 byte = (u8)(*data >> 20);
         retro_spsc_write(&gecko->send_fifo, &byte, 1);
         *data = GECKO_OK;
         break;
      }
      case GECKO_CHECK_SEND: /* there is always room */
         *data = GECKO_OK;
         break;
      case GECKO_CHECK_RECV:
         *data = retro_spsc_read_avail(&gecko->recv_fifo) ? GECKO_OK : 0;
         break;
      default:
         common_log(GECKO_LOG(COMMON_LOG_LERROR, EXPANSIONINTERFACE),
               "Unknown USBGecko command %x", *data);
         break;
   }
}
