/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <net/net_compat.h>
#include <net/net_socket.h>

#include "Core/HW/EXI/BBA/BBA.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/Logging/LogC.h"
#include "Common/Thread.h"

#define IPC_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__

/* The ports the instances on one machine take, one each */
#define IPC_FIRST_PORT 47960
#define IPC_NUM_PORTS 8

/* A UDP socket on the loopback, on one port of a small range; every frame goes to the other ports
 * of the range, so the instances on one machine share a segment */
struct bba_ipc
{
   struct exi_ethernet *eth;
   sthread_t *read_thread;
   retro_atomic_int_t is_stopping;
   int fd;
   int port;
};

static void ipc_address(struct sockaddr_in *address, int port)
{
   memset(address, 0, sizeof(*address));
   address->sin_family      = AF_INET;
   address->sin_port        = htons((uint16_t)port);
   address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

struct bba_ipc *bba_ipc_new(struct exi_ethernet *eth)
{
   struct bba_ipc *const ipc = (struct bba_ipc*)calloc(1, sizeof(*ipc));
   if (!ipc)
      abort();
   ipc->eth = eth;
   ipc->fd  = -1;
   return ipc;
}

static void ipc_close(struct bba_ipc *ipc)
{
   socket_close(ipc->fd);
   ipc->fd   = -1;
   ipc->port = 0;
}

void bba_ipc_free(struct bba_ipc *ipc)
{
   if (ipc->read_thread)
   {
      /* An empty datagram to ourselves ends the reader's receive */
      struct sockaddr_in self;
      ipc_address(&self, ipc->port);
      retro_atomic_store_release_int(&ipc->is_stopping, 1);
      sendto(ipc->fd, "", 0, 0, (const struct sockaddr*)&self, sizeof(self));
      common_join_thread(&ipc->read_thread);
   }
   if (ipc->fd >= 0)
      ipc_close(ipc);
   free(ipc);
}

static void ipc_read_thread(void *user)
{
   struct bba_ipc *const ipc = (struct bba_ipc*)user;
   for (;;)
   {
      common_net_frame_t *const frame = exi_ethernet_frame(ipc->eth);
      const int size = (int)recv(ipc->fd, (char*)frame->bytes, sizeof(frame->bytes), 0);
      if (retro_atomic_load_acquire_int(&ipc->is_stopping))
         break;
      if (size <= 0)
         continue;
      frame->size = (u16)size;
      exi_ethernet_push_frame(ipc->eth);
   }
}

bool bba_ipc_activate(struct bba_ipc *ipc)
{
   int port;

   if (ipc->fd >= 0)
      return true;
   if (!network_init())
      return false;
   ipc->fd = socket_create("bba_ipc", SOCKET_DOMAIN_INET, SOCKET_TYPE_DATAGRAM,
         SOCKET_PROTOCOL_UDP);
   if (ipc->fd < 0)
      return false;

#ifdef _WIN32
   {
      /* An unreachable peer's ICMP reply would otherwise fail the next receive */
      BOOL report    = FALSE;
      DWORD returned = 0;
      WSAIoctl(ipc->fd, _WSAIOW(IOC_VENDOR, 12), &report, sizeof(report), NULL, 0, &returned,
            NULL, NULL);
   }
#endif

   for (port = IPC_FIRST_PORT; port < IPC_FIRST_PORT + IPC_NUM_PORTS; port++)
   {
      struct sockaddr_in address;
      ipc_address(&address, port);
      if (bind(ipc->fd, (const struct sockaddr*)&address, sizeof(address)) == 0)
      {
         ipc->port = port;
         break;
      }
   }
   if (!ipc->port)
   {
      common_log(IPC_LOG(COMMON_LOG_LERROR), "BBA IPC: every port from %d to %d is taken",
            IPC_FIRST_PORT, IPC_FIRST_PORT + IPC_NUM_PORTS - 1);
      ipc_close(ipc);
      return false;
   }
   common_log(IPC_LOG(COMMON_LOG_LINFO), "BBA IPC: on port %d", ipc->port);

   ipc->read_thread = sthread_create(ipc_read_thread, ipc);
   if (!ipc->read_thread)
      ipc_close(ipc);
   return ipc->fd >= 0;
}

bool bba_ipc_send(struct bba_ipc *ipc, const u8 *frame, u32 size)
{
   int port;

   if (ipc->fd < 0)
      return false;
   for (port = IPC_FIRST_PORT; port < IPC_FIRST_PORT + IPC_NUM_PORTS; port++)
   {
      struct sockaddr_in peer;
      if (port == ipc->port)
         continue;
      ipc_address(&peer, port);
      /* A port nobody holds drops the frame, as a segment with no one on it would */
      sendto(ipc->fd, (const char*)frame, (int)size, 0, (const struct sockaddr*)&peer,
            sizeof(peer));
   }

   exi_ethernet_send_complete(ipc->eth);
   return true;
}
