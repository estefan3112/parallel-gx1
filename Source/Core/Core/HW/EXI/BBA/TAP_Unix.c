/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/BBA/BBA.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/if_tun.h>
#include <net/if.h>
#include <sys/ioctl.h>
#endif

#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Thread.h"

#define TAP_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__

#define MAX_INTERFACES 32

struct bba_tap
{
   struct exi_ethernet *eth;
   sthread_t *read_thread;
   common_flag_t is_stopping;
   int fd;
   int waker;
};

#if defined(__linux__)
/* A TAP device named "Dolphin" and a number is assumed to be there, for the bridge, NAT or
 * whatever the user wants it for */
static int tap_open(void)
{
   struct ifreq request;
   int i;
   const int fd = open("/dev/net/tun", O_RDWR);
   if (fd < 0)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Couldn't open /dev/net/tun, unable to init BBA");
      return -1;
   }

   memset(&request, 0, sizeof(request));
   request.ifr_flags = IFF_TAP | IFF_NO_PI | IFF_ONE_QUEUE;
   for (i = 0; i < MAX_INTERFACES; i++)
   {
      snprintf(request.ifr_name, IFNAMSIZ, "Dolphin%d", i);
      if (ioctl(fd, TUNSETIFF, (void*)&request) >= 0)
      {
         ioctl(fd, TUNSETNOCSUM, 1);
         common_log(TAP_LOG(COMMON_LOG_LINFO), "BBA initialized with associated tap %s",
               request.ifr_name);
         return fd;
      }
   }
   common_log(TAP_LOG(COMMON_LOG_LERROR), "TUNSETIFF failed: Interface=%s", request.ifr_name);
   close(fd);
   return -1;
}
#elif defined(__APPLE__)
/* TunTap OS X is assumed to be installed, and its first device not in use, and readable and
 * writable by the user */
static int tap_open(void)
{
   const int fd = open("/dev/tap0", O_RDWR);
   if (fd < 0)
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Couldn't open /dev/tap0, unable to init BBA");
   else
      common_log(TAP_LOG(COMMON_LOG_LINFO), "BBA initialized.");
   return fd;
}
#else
static int tap_open(void)
{
   common_log(TAP_LOG(COMMON_LOG_LNOTICE), "A TAP is not implemented for your UNIX");
   return -1;
}
#endif

static void tap_read_thread(void *user)
{
   struct bba_tap *const tap = (struct bba_tap*)user;
   while (!common_flag_is_set(&tap->is_stopping))
   {
      common_net_frame_t *frame;
      int size;
      if (!net_wait_readable_or_woken(tap->fd, tap->waker))
         continue;
      frame = exi_ethernet_frame(tap->eth);
      size  = (int)read(tap->fd, frame->bytes, sizeof(frame->bytes));
      if (size <= 0)
      {
         common_log(TAP_LOG(COMMON_LOG_LERROR), "Failed to read from the TAP, err=%d", size);
         break;
      }
      frame->size = (u16)size;
      exi_ethernet_push_frame(tap->eth);
   }
}

struct bba_tap *bba_tap_new(struct exi_ethernet *eth)
{
   struct bba_tap *const tap = (struct bba_tap*)calloc(1, sizeof(*tap));
   if (!tap)
      abort();
   tap->eth   = eth;
   tap->fd    = -1;
   tap->waker = -1;
   return tap;
}

static void tap_deactivate(struct bba_tap *tap)
{
   if (tap->read_thread)
   {
      common_flag_set(&tap->is_stopping, true);
      net_waker_wake(tap->waker);
      common_join_thread(&tap->read_thread);
   }
   net_close(tap->waker);
   if (tap->fd >= 0)
      close(tap->fd);
   tap->waker = -1;
   tap->fd    = -1;
}

void bba_tap_free(struct bba_tap *tap)
{
   tap_deactivate(tap);
   free(tap);
}

bool bba_tap_activate(struct bba_tap *tap)
{
   if (tap->fd >= 0)
      return true;
   tap->fd = tap_open();
   if (tap->fd < 0)
      return false;
   tap->waker = net_waker_open();
   common_flag_set(&tap->is_stopping, false);
   if (tap->waker >= 0)
      tap->read_thread = sthread_create(tap_read_thread, tap);
   if (!tap->read_thread)
      tap_deactivate(tap);
   return tap->fd >= 0;
}

bool bba_tap_send(struct bba_tap *tap, const u8 *frame, u32 size)
{
   if (tap->fd < 0 || (u32)write(tap->fd, frame, size) != size)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "A frame of %u bytes could not be sent", size);
      return false;
   }
   exi_ethernet_send_complete(tap->eth);
   return true;
}
