/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* BBA implementation with UDP interface to XLink Kai PC/MAC/RaspberryPi client
 * For more information please see: https://www.teamxlink.co.uk/wiki/Emulator_Integration_Protocol
 * Still have questions? Please email crunchbite@teamxlink.co.uk
 * When editing this file please maintain proper capitalization of "XLink Kai" */

#include "Core/HW/EXI/BBA/BBA.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Thread.h"

#define XLINK_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__
#define XLINK_TELL COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__

#define XLINK_PORT 34523

/* An ethernet frame is e;e;raw_ethernet_frame_data. XLink supports jumbo frames but the BBA does
 * not: one can come, and is dropped. */
#define FRAME_HEADER_SIZE 4u
#define MAX_PACKET_SIZE 9004u

struct bba_xlink
{
   struct exi_ethernet *eth;
   sthread_t *read_thread;
   u32 ip; /* in network order */
   int fd;
   common_flag_t is_stopping;
   common_flag_t is_linked;
   /* Set by the thread when the client disconnected, and it ended */
   common_flag_t is_gone;
   bool show_chat;
   bool told_not_linked;
   char *identifier; /* owned, as address */
   char *address;
   u8 out[FRAME_HEADER_SIZE + COMMON_MAX_FRAME_SIZE];
   char in[MAX_PACKET_SIZE + 1]; /* with room to terminate a message */
};

static char *xlink_copy_text(const char *text)
{
   const size_t size = strlen(text) + 1;
   char *const copy  = (char*)malloc(size);
   if (!copy)
      abort();
   memcpy(copy, text, size);
   return copy;
}

struct bba_xlink *bba_xlink_new(struct exi_ethernet *eth, const char *address,
      const char *identifier, bool show_chat)
{
   struct bba_xlink *const xlink = (struct bba_xlink*)calloc(1, sizeof(*xlink));
   if (!xlink)
      abort();
   xlink->eth        = eth;
   xlink->fd         = -1;
   xlink->address    = xlink_copy_text(address);
   xlink->identifier = xlink_copy_text(identifier);
   xlink->show_chat  = show_chat;
   return xlink;
}

static void xlink_command(struct bba_xlink *xlink, const char *command)
{
   if (net_udp_sendto(xlink->fd, command, strlen(command), xlink->ip, XLINK_PORT) < 0)
      common_log(XLINK_LOG(COMMON_LOG_LERROR), "Failed to send to the XLink Kai client: %s",
            command);
}

static void xlink_deactivate(struct bba_xlink *xlink)
{
   if (xlink->fd < 0)
      return;

   if (!common_flag_is_set(&xlink->is_gone))
   {
      /* disconnect;optional_locally_unique_name;optional_padding */
      char command[255];
      snprintf(command, sizeof(command),
            "disconnect;%s;0000000000000000000000000000000000000000000", xlink->identifier);
      xlink_command(xlink, command);
      common_log(XLINK_LOG(COMMON_LOG_LNOTICE), "XLink Kai BBA deactivated");
   }

   if (xlink->read_thread)
   {
      /* An empty datagram to ourselves ends the reader's receive */
      common_flag_set(&xlink->is_stopping, true);
      net_udp_sendto(xlink->fd, "", 0, net_loopback_ipv4(), net_local_port(xlink->fd));
      common_join_thread(&xlink->read_thread);
   }
   common_flag_set(&xlink->is_linked, false);
   net_close(xlink->fd);
   xlink->fd = -1;
}

void bba_xlink_free(struct bba_xlink *xlink)
{
   xlink_deactivate(xlink);
   free(xlink->identifier);
   free(xlink->address);
   free(xlink);
}

/* Whether message is the control message name; *rest is what comes after its semicolon */
static bool xlink_is_message(const char *message, const char *name, const char **rest)
{
   const size_t length = strlen(name);
   if (strncmp(message, name, length) != 0)
      return false;
   *rest = message + length + (message[length] ? 1 : 0);
   return true;
}

/* False where it was the last */
static bool xlink_control(struct bba_xlink *xlink, const char *message)
{
   const char *rest;

   common_log(XLINK_LOG(COMMON_LOG_LINFO), "Received XLink Kai control data: %s", message);

   if (xlink_is_message(message, "connected", &rest))
   {
      common_log(XLINK_TELL, "XLink Kai BBA connected");
      common_flag_set(&xlink->is_linked, true);
      /* TODO (in EXI_DeviceEthernet.c) bring the BBA link up here */
      if (xlink->show_chat)
         xlink_command(xlink, "setting;chat;true;");
   }
   else if (xlink_is_message(message, "disconnected", &rest))
   {
      common_log(XLINK_TELL, "XLink Kai BBA disconnected");
      /* TODO (TODO in EXI_DeviceEthernet.c) bring the BBA link down here */
      common_flag_set(&xlink->is_linked, false);
      return false;
   }
   else if (xlink_is_message(message, "keepalive", &rest))
      xlink_command(xlink, "keepalive;");
   else if (xlink_is_message(message, "message", &rest))
      common_log(XLINK_TELL, "XLink Kai message: %s", rest);
   else if (xlink_is_message(message, "chat", &rest))
      common_log(XLINK_TELL, "XLink Kai chat: %s", rest);
   else if (xlink_is_message(message, "directmessage", &rest))
      common_log(XLINK_TELL, "XLink Kai direct message: %s", rest);
   /* else junk/unsupported control message */
   return true;
}

static void xlink_read_thread(void *user)
{
   struct bba_xlink *const xlink = (struct bba_xlink*)user;
   for (;;)
   {
      const int size = net_udp_recvfrom(xlink->fd, xlink->in, MAX_PACKET_SIZE, NULL, NULL);
      if (common_flag_is_set(&xlink->is_stopping))
         return;
      if (size <= 0)
         continue;

      if (size >= (int)FRAME_HEADER_SIZE && xlink->in[2] == 'e' && xlink->in[3] == ';')
      {
         const u32 frame_size = (u32)size - FRAME_HEADER_SIZE;
         if (frame_size && frame_size < BBA_RECV_SIZE)
         {
            common_net_frame_t *const frame = exi_ethernet_frame(xlink->eth);
            memcpy(frame->bytes, xlink->in + FRAME_HEADER_SIZE, frame_size);
            frame->size = (u16)frame_size;
            exi_ethernet_push_frame(xlink->eth);
         }
         continue;
      }

      xlink->in[size] = '\0';
      if (!xlink_control(xlink, xlink->in))
         break;
   }
   common_flag_set(&xlink->is_gone, true);
}

bool bba_xlink_activate(struct bba_xlink *xlink)
{
   char command[255];

   if (xlink->fd >= 0)
   {
      if (!common_flag_is_set(&xlink->is_gone))
         return true;
      xlink_deactivate(xlink);
   }

   xlink->fd = net_udp_open(0);
   if (xlink->fd < 0)
   {
      common_log(XLINK_LOG(COMMON_LOG_LERROR),
            "Couldn't open XLink Kai UDP socket, unable to initialize BBA");
      return false;
   }
   if (!net_resolve_ipv4(xlink->address, &xlink->ip))
      xlink->ip = 0;

   /* connect;locally_unique_name;emulator_name;optional_padding */
   snprintf(command, sizeof(command),
         "connect;%s;dolphin;000000000000000000000000000000000000000000", xlink->identifier);
   xlink_command(xlink, command);
   common_log(XLINK_LOG(COMMON_LOG_LINFO), "BBA initialized.");

   common_flag_set(&xlink->is_gone, false);
   common_flag_set(&xlink->is_stopping, false);
   xlink->read_thread = sthread_create(xlink_read_thread, xlink);
   if (!xlink->read_thread)
      xlink_deactivate(xlink);
   return xlink->fd >= 0;
}

bool bba_xlink_send(struct bba_xlink *xlink, const u8 *frame, u32 size)
{
   if (!common_flag_is_set(&xlink->is_linked))
   {
      if (!xlink->told_not_linked)
      {
         common_log(XLINK_TELL, "XLink Kai BBA not connected");
         xlink->told_not_linked = true;
      }
      /* This isn't an error the adapter needs to handle */
      return true;
   }

   if (size > COMMON_MAX_FRAME_SIZE)
      return false;
   memcpy(xlink->out, "e;e;", FRAME_HEADER_SIZE);
   memcpy(xlink->out + FRAME_HEADER_SIZE, frame, size);
   if (net_udp_sendto(xlink->fd, xlink->out, FRAME_HEADER_SIZE + size, xlink->ip, XLINK_PORT) < 0)
   {
      common_log(XLINK_LOG(COMMON_LOG_LERROR), "A frame of %u bytes could not be sent", size);
      return false;
   }
   exi_ethernet_send_complete(xlink->eth);
   return true;
}
