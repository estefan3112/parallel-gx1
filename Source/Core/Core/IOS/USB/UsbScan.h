/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_SCAN_H
#define CORE_IOS_USB_USB_SCAN_H

#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/Quiesce.h"
#include "Common/WaitableFlag.h"
#include "Core/IOS/USB/UsbDevice.h"
#include "Core/IOS/USB/UsbLibrary.h"

RETRO_BEGIN_DECLS

/* Looks for the USB devices there are, emulated ones and the host's that pass through, on a thread
 * of its own as long as anyone wants to know: the hosts (UsbHost.h), on the emulation thread. */
typedef struct usb_scan
{
   uint32_t num_hosts; /* the emulation thread's, as is the next */
   sthread_t *thread;
   common_flag_t is_running;
   common_waitable_flag_t is_done_once;

   /* The list, replaced whole by the thread, and what counts that */
   retro_atomic_ptr_t found;
   retro_atomic_int_t generation;
   quiesce_t readers;

   /* The thread's, open from the first time the settings have a device to pass through on */
   usb_library_t library;
   bool tried_library;
} usb_scan_t;

void usb_scan_init(usb_scan_t *scan);
/* When it has no hosts */
void usb_scan_deinit(usb_scan_t *scan);

/* Starts with the first host, and returns when there is a list */
void usb_scan_add_host(usb_scan_t *scan);
/* Stops with the last one, which is to have no devices left */
void usb_scan_remove_host(usb_scan_t *scan);

/* Changes with the list */
int usb_scan_generation(usb_scan_t *scan);
/* The list, lent until usb_scan_return; NULL when none was made */
const usb_device_list_t *usb_scan_lend(usb_scan_t *scan);
void usb_scan_return(usb_scan_t *scan);

RETRO_END_DECLS

#endif
