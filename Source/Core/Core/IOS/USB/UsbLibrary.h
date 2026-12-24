/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_LIBRARY_H
#define CORE_IOS_USB_USB_LIBRARY_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <rthreads/rthreads.h>

#include "Common/Flag.h"

RETRO_BEGIN_DECLS

/* libusb, for the cores that have it (__LIBUSB__): a context of it and the thread the ends of its
 * transfers come from */

struct libusb_context;
struct libusb_device_handle;

/* Zeroed it is closed */
typedef struct usb_library
{
   struct libusb_context *context; /* NULL when it is closed */
   sthread_t *thread;
   common_flag_t is_running;
} usb_library_t;

bool usb_library_open(usb_library_t *library);
/* After all that is of its devices is; it can be opened again */
void usb_library_close(usb_library_t *library);

/* What it calls an error, and the text for it */
const char *usb_library_error_name(int error);
const char *usb_library_error_text(int error);

/* Room for any string of a device's, in UTF-8 and with its terminator */
#define USB_LIBRARY_STRING_SIZE (127 * 3 + 1)
/* A string of a device's; false, and out untouched, when it cannot be read */
bool usb_library_get_string(struct libusb_device_handle *handle, uint8_t index, char *out,
      size_t size);

RETRO_END_DECLS

#endif
