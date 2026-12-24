/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef _WIN32
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#ifndef __SWITCH__
#include <sys/un.h>
#endif
#endif

#include "Core/HW/EXI/BBA/TAPServerConnection.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Network.h"
#include "Common/Thread.h"

#define TAP_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__

#define HDLC_FLAG 0x7e

void tap_server_init(tap_server_t *server, const char *destination, size_t max_frame_size,
      tap_server_receive_t receive, void *user)
{
   const size_t length = strlen(destination) + 1;
   memset(server, 0, sizeof(*server));
   server->receive        = receive;
   server->user           = user;
   server->max_frame_size = max_frame_size;
   server->fd             = -1;
   server->waker          = -1;
   server->destination    = (char*)malloc(length);
   server->frame          = (u8*)malloc(max_frame_size);
   if (!server->destination || !server->frame)
      abort();
   memcpy(server->destination, destination, length);
   common_socket_context_init(&server->socket_context);
}

void tap_server_deinit(tap_server_t *server)
{
   tap_server_deactivate(server);
   free(server->frame);
   free(server->destination);
   common_socket_context_free(&server->socket_context);
}

static int tap_server_connect_to(int domain, const struct sockaddr *address, size_t address_size)
{
   const int fd = (int)socket(domain, SOCK_STREAM, domain == AF_INET ? IPPROTO_TCP : 0);
   if (fd < 0)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR),
            "Couldn't create socket; unable to create tapserver connection");
      return -1;
   }

   common_net_set_platform_socket_options(fd);

   if (connect(fd, address, (int)address_size) != 0)
   {
      common_log(TAP_LOG(COMMON_LOG_LINFO),
            "Couldn't connect socket (%s), unable to create tapserver connection",
            common_net_str_error());
      net_close(fd);
      return -1;
   }
   return fd;
}

static int tap_server_connect_ip(const char *destination)
{
   const char *const colon = strchr(destination, ':');
   struct sockaddr_in address;
   uint32_t ip;
   char host[256];
   size_t host_length;
   int port;

   if (!colon)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination IP address does not include port");
      return -1;
   }
   host_length = (size_t)(colon - destination);
   if (host_length < sizeof(host))
   {
      memcpy(host, destination, host_length);
      host[host_length] = '\0';
   }
   if (host_length >= sizeof(host) || !net_resolve_ipv4(host, &ip))
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination IP address is not valid");
      return -1;
   }
   port = atoi(colon + 1);
   if (port < 1 || port > 65535)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination port is not valid");
      return -1;
   }

   memset(&address, 0, sizeof(address));
   address.sin_family      = AF_INET;
   address.sin_addr.s_addr = ip;
   address.sin_port        = htons((uint16_t)port);
   return tap_server_connect_to(AF_INET, (const struct sockaddr*)&address, sizeof(address));
}

static int tap_server_connect(const char *destination)
{
   if (!destination[0])
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Cannot connect: destination is empty");
      return -1;
   }
   if (destination[0] != '/')
      return tap_server_connect_ip(destination);

#if defined(_WIN32) || defined(__SWITCH__)
   common_log(TAP_LOG(COMMON_LOG_LERROR), "UNIX sockets are not supported here");
   return -1;
#else
   {
      struct sockaddr_un address;
      memset(&address, 0, sizeof(address));
      if (strlen(destination) >= sizeof(address.sun_path))
      {
         common_log(TAP_LOG(COMMON_LOG_LERROR),
               "Socket path is too long; unable to create tapserver connection");
         return -1;
      }
      address.sun_family = AF_UNIX;
      strcpy(address.sun_path, destination);
      return tap_server_connect_to(AF_UNIX, (const struct sockaddr*)&address, sizeof(address));
   }
#endif
}

/* Exactly size bytes; false where the thread is to end first */
static bool tap_server_read(tap_server_t *server, u8 *data, size_t size)
{
   while (size)
   {
      int got;
      if (!net_wait_readable_or_woken(server->fd, server->waker))
      {
         if (common_flag_is_set(&server->is_stopping))
            return false;
         continue;
      }
      got = net_tcp_recv(server->fd, data, size);
      if (got < 0)
      {
         common_log(TAP_LOG(COMMON_LOG_LERROR), "The tapserver closed the connection");
         return false;
      }
      data += got;
      size -= (size_t)got;
   }
   return true;
}

/* The protocol is very simple: the size of a frame, 16 bits of little-endian, and that many bytes
 * of it */
static void tap_server_read_thread(void *user)
{
   tap_server_t *const server = (tap_server_t*)user;
   u8 size_bytes[2];

   while (tap_server_read(server, size_bytes, sizeof(size_bytes)))
   {
      size_t size       = size_bytes[0] | ((size_t)size_bytes[1] << 8);
      const bool is_fit = size <= server->max_frame_size;

      if (!is_fit)
         common_log(TAP_LOG(COMMON_LOG_LERROR), "Packet is too large (%u bytes); dropping it",
               (unsigned)size);

      if (is_fit)
      {
         if (!tap_server_read(server, server->frame, size))
            break;
         server->receive(server->user, server->frame, size);
      }
      else
      {
         /* It has to be read all the same, or the other end would have to wait */
         while (size)
         {
            const size_t run = size < server->max_frame_size ? size : server->max_frame_size;
            if (!tap_server_read(server, server->frame, run))
               break;
            size -= run;
         }
         if (size)
            break;
      }
   }
   retro_atomic_store_release_int(&server->is_gone, 1);
}

bool tap_server_activate(tap_server_t *server)
{
   if (server->fd >= 0)
   {
      if (!retro_atomic_load_acquire_int(&server->is_gone))
         return true;
      tap_server_deactivate(server);
   }

   server->fd = tap_server_connect(server->destination);
   if (server->fd < 0)
      return false;
   server->waker = net_waker_open();
   retro_atomic_store_release_int(&server->is_gone, 0);
   common_flag_set(&server->is_stopping, false);
   if (server->waker >= 0)
      server->read_thread = sthread_create(tap_server_read_thread, server);
   if (!server->read_thread)
   {
      tap_server_deactivate(server);
      return false;
   }
   return true;
}

void tap_server_deactivate(tap_server_t *server)
{
   if (server->read_thread)
   {
      common_flag_set(&server->is_stopping, true);
      net_waker_wake(server->waker);
      common_join_thread(&server->read_thread);
   }
   net_close(server->waker);
   net_close(server->fd);
   server->waker = -1;
   server->fd    = -1;
}

bool tap_server_send(tap_server_t *server, const u8 *frame, u32 size)
{
   u8 size_bytes[2];
   size_bytes[0] = (u8)size;
   size_bytes[1] = (u8)(size >> 8);

   if (server->fd < 0)
      return false;
   if (send(server->fd, (const char*)size_bytes, 2, COMMON_SEND_FLAGS) != 2
         || (u32)send(server->fd, (const char*)frame, (int)size, COMMON_SEND_FLAGS) != size)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "A frame of %u bytes could not be sent: %s", size,
            common_net_str_error());
      return false;
   }
   return true;
}

size_t tap_server_send_hdlc(tap_server_t *server, const u8 *data, size_t size)
{
   size_t sent = 0;
   for (;;)
   {
      const u8 *const start = (const u8*)memchr(data + sent, HDLC_FLAG, size - sent);
      const u8 *end;
      if (!start)
         break;
      end = (const u8*)memchr(start + 1, HDLC_FLAG, (size_t)(data + size - start) - 1);
      if (!end || !tap_server_send(server, start, (u32)(end + 1 - start)))
         break;
      sent = (size_t)(end + 1 - data);
   }
   return sent;
}
