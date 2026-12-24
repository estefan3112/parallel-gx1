/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_HOST_H
#define CORE_IOS_USB_USB_HOST_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/UsbDevice.h"

RETRO_BEGIN_DECLS

/* What the IOS devices that USB devices are reached through have in common */

struct pointer_wrap;

typedef struct usb_host usb_host_t;

/* NULL is nothing to do, and all devices */
typedef struct usb_host_ops
{
   bool (*accepts)(const usb_device_t *device);
   void (*inserted)(usb_host_t *host, usb_device_t *device);
   void (*removed)(usb_host_t *host, usb_device_t *device);
   /* After any number of these at once */
   void (*changed)(usb_host_t *host);
   /* After a state is loaded: lets go of the devices it has that are not there. The others were
    * inserted again, though the title knows them. */
   void (*loaded)(usb_host_t *host);
} usb_host_ops_t;

/* The start of each one's own struct */
struct usb_host
{
   ios_device_t base;
   const usb_host_ops_t *host_ops;
   usb_device_list_t devices;
   bool is_scanning; /* from the first time it is opened */
   int generation;   /* of the scan's list the devices are from */
};

void usb_host_init(usb_host_t *host, const ios_device_ops_t *ops, const usb_host_ops_t *host_ops,
      ios_kernel_t *kernel, const char *name);
void usb_host_deinit(usb_host_t *host);
/* These are for the device's own functions. It is always updated: a title keeps what it opened of a
 * device's when it closes the host, and is told of what comes and goes. */
ios_reply_t usb_host_open(ios_device_t *device, const ios_open_request_t *request);
void usb_host_update(ios_device_t *device);
void usb_host_do_state(usb_host_t *host, struct pointer_wrap *p);

/* Submits a transfer to a device of the host's: the reply when it fails, or none for now */
ios_reply_t usb_host_submit(usb_device_t *device, const usb_transfer_t *transfer);

RETRO_END_DECLS

#endif
