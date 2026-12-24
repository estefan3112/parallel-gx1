/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_TRANSFER_H
#define CORE_IOS_USB_USB_TRANSFER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* The requests of the early USB interfaces: /dev/usb/oh1 and, but for IOS57 to 59, /dev/usb/oh0 */
enum
{
   USB_V0_CONTROL = 0,
   USB_V0_BULK = 1,
   USB_V0_INTERRUPT = 2,
   USB_V0_SUSPEND_DEVICE = 5,
   USB_V0_RESUME_DEVICE = 6,
   USB_V0_ISOCHRONOUS = 9,
   USB_V0_LONG_BULK = 10,
   USB_V0_GET_DEVICE_LIST = 12,
   USB_V0_GET_RH_DESCRIPTOR = 15,
   USB_V0_GET_RH_PORT_STATUS = 20,
   USB_V0_SET_RH_PORT_STATUS = 25,
   USB_V0_REMOVAL_HOOK = 26,
   USB_V0_INSERTION_HOOK = 27,
   USB_V0_CLASS_CHANGE_HOOK = 28,
   USB_V0_RESET_DEVICE = 29,
   USB_V0_INSERTION_HOOK_WITH_ID = 30,
   USB_V0_CANCEL_INSERTION_HOOK = 31,
   USB_V0_UNKNOWN_32 = 32
};

/* A control transfer's request type and request in one number */
#define USB_TO_DEVICE 0
#define USB_TO_HOST 1
#define USB_STANDARD 0
#define USB_CLASS 1
#define USB_VENDOR 2
#define USB_FOR_DEVICE 0
#define USB_FOR_INTERFACE 1
#define USB_FOR_ENDPOINT 2
#define USB_REQUEST(direction, type, recipient, request) \
   (((direction) << 7 | (type) << 5 | (recipient)) << 8 | (request))

/* Of the standard type */
#define USB_GET_DESCRIPTOR 6
#define USB_SET_CONFIGURATION 9
#define USB_GET_INTERFACE 10
#define USB_SET_INTERFACE 11

/* In an endpoint's address when its data goes to the host */
#define USB_ENDPOINT_IN 0x80
/* The attributes of one for interrupt transfers */
#define USB_INTERRUPT_ENDPOINT 0x03

typedef enum usb_transfer_kind
{
   USB_CONTROL_TRANSFER,
   USB_BULK_TRANSFER,
   USB_INTERRUPT_TRANSFER,
   USB_ISOCHRONOUS_TRANSFER
} usb_transfer_kind_t;

/* A transfer a title asks for. What takes one longer than its call keeps a copy, for its request is
 * replied to when it is done. */
typedef struct usb_transfer
{
   ios_kernel_t *kernel;
   ios_request_t request;
   uint32_t address; /* of its data */
   uint32_t length;
   usb_transfer_kind_t kind;
   /* For a control transfer */
   uint8_t request_type;
   uint8_t request_code;
   uint16_t value;
   uint16_t index;
   bool is_string; /* its reply has a '?' for all that is not ASCII */
   /* And for the others */
   uint8_t endpoint;
   uint8_t num_packets;   /* of an isochronous one */
   uint32_t packet_sizes; /* the address of these, which are what was transferred afterwards */
} usb_transfer_t;

/* From one of the early interfaces, by its request, which has the vectors for that */
void usb_transfer_init_v0(usb_transfer_t *transfer, ios_kernel_t *kernel,
      const ios_ioctlv_request_t *request);

/* Its request as a number of USB_REQUEST's */
uint16_t usb_transfer_request(const usb_transfer_t *transfer);
/* A packet's size, for one below num_packets */
uint16_t usb_transfer_packet_size(const usb_transfer_t *transfer, uint32_t packet);
void usb_transfer_set_packet_size(const usb_transfer_t *transfer, uint32_t packet, uint16_t size);
/* Shares size bytes out to the packets, as many as fit in each, and returns how many do not */
uint16_t usb_transfer_fill_packets(const usb_transfer_t *transfer, uint16_t size);
/* Puts data where the title wants it */
void usb_transfer_fill(const usb_transfer_t *transfer, const void *data, size_t size);

/* The reply to its request, on the emulation thread: now, or in that many microseconds */
void usb_transfer_reply(const usb_transfer_t *transfer, int32_t value);
void usb_transfer_reply_after(const usb_transfer_t *transfer, int32_t value, uint32_t us);
/* The same from another thread */
void usb_transfer_complete(const usb_transfer_t *transfer, int32_t value);

RETRO_END_DECLS

#endif
