/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_DEVICE_H
#define CORE_IOS_USB_USB_DEVICE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Core/IOS/USB/UsbTransfer.h"

RETRO_BEGIN_DECLS

/* What a device says of itself, as in USB but for the byte order, which is the host's, and the
 * padding. These are also the starts of what libusb has them in. */

typedef struct usb_device_descriptor
{
   uint8_t length;
   uint8_t type;
   uint16_t usb_version;
   uint8_t device_class;
   uint8_t subclass;
   uint8_t protocol;
   uint8_t max_packet_size;
   uint16_t vid;
   uint16_t pid;
   uint16_t version;
   uint8_t manufacturer;
   uint8_t product;
   uint8_t serial_number;
   uint8_t num_configurations;
} usb_device_descriptor_t;

typedef struct usb_config_descriptor
{
   uint8_t length;
   uint8_t type;
   uint16_t total_length;
   uint8_t num_interfaces;
   uint8_t value;
   uint8_t name;
   uint8_t attributes;
   uint8_t max_power;
   uint8_t padding;
} usb_config_descriptor_t;

typedef struct usb_interface_descriptor
{
   uint8_t length;
   uint8_t type;
   uint8_t number;
   uint8_t alt_setting;
   uint8_t num_endpoints;
   uint8_t interface_class;
   uint8_t subclass;
   uint8_t protocol;
   uint8_t name;
} usb_interface_descriptor_t;

typedef struct usb_endpoint_descriptor
{
   uint8_t length;
   uint8_t type;
   uint8_t address;
   uint8_t attributes;
   uint16_t max_packet_size;
   uint8_t interval;
   uint8_t padding;
} usb_endpoint_descriptor_t;

/* Those a title is given */
void usb_device_descriptor_swap(usb_device_descriptor_t *descriptor);
void usb_config_descriptor_swap(usb_config_descriptor_t *descriptor);
void usb_endpoint_descriptor_swap(usb_endpoint_descriptor_t *descriptor);

#define USB_CLASS_HID 0x03

typedef struct usb_device usb_device_t;

/* What there is of a device. NULL is one of the emulated ones, which has the descriptors of its
 * tables and nothing to do. */
typedef struct usb_device_ops
{
   void (*destroy)(usb_device_t *device);
   /* The one at index, lent; NULL past the last */
   const usb_config_descriptor_t *(*config)(const usb_device_t *device, uint32_t index);
   const usb_interface_descriptor_t *(*interface_at)(const usb_device_t *device, uint32_t config,
         uint32_t index);
   const usb_endpoint_descriptor_t *(*endpoint)(const usb_device_t *device, uint32_t config,
         uint8_t interface_number, uint8_t alt_setting, uint32_t index);
   uint8_t (*num_alt_settings)(const usb_device_t *device, uint8_t interface_number);
   /* Makes it ready the first time; false when it cannot be */
   bool (*attach)(usb_device_t *device);
   /* 0 on success, and so it is for the others */
   int (*set_alt_setting)(usb_device_t *device, uint8_t alt_setting);
   int (*cancel)(usb_device_t *device, uint8_t endpoint);
   /* It replies to the transfer, then or later, or returns an error, which a caller does */
   int (*submit)(usb_device_t *device, const usb_transfer_t *transfer);
   const char *(*error_name)(int error);
} usb_device_ops_t;

/* The tables of an emulated device, which has one configuration */
typedef struct usb_descriptors
{
   usb_device_descriptor_t device;
   usb_config_descriptor_t config;
   const usb_interface_descriptor_t *interfaces;
   uint32_t num_interfaces;
   const usb_endpoint_descriptor_t *endpoints;
   uint32_t num_endpoints;
} usb_descriptors_t;

/* The start of each device's own struct. It is shared by the lists it is in, on more than one
 * thread, but for the counting it is the emulation thread's. */
struct usb_device
{
   const usb_device_ops_t *ops;
   const usb_descriptors_t *tables;
   retro_atomic_int_t references;
   /* Its model and the port it is on */
   uint64_t id;
   usb_device_descriptor_t descriptor;
   uint8_t interface_number; /* the active one */
   bool is_attached;
};

uint64_t usb_device_make_id(uint16_t vid, uint16_t pid, uint8_t bus, uint8_t address);
/* With one reference. The tables are NULL when ops has what they are for. */
void usb_device_init(usb_device_t *device, const usb_device_ops_t *ops,
      const usb_descriptors_t *tables, uint64_t id);
void usb_device_add_reference(usb_device_t *device);
/* The last one destroys it */
void usb_device_release(usb_device_t *device);

const usb_config_descriptor_t *usb_device_config(const usb_device_t *device, uint32_t index);
const usb_interface_descriptor_t *usb_device_interface(const usb_device_t *device,
      uint32_t config, uint32_t index);
const usb_endpoint_descriptor_t *usb_device_endpoint(const usb_device_t *device, uint32_t config,
      uint8_t interface_number, uint8_t alt_setting, uint32_t index);
uint8_t usb_device_num_alt_settings(const usb_device_t *device, uint8_t interface_number);
/* Whether it or an interface of it is of the class */
bool usb_device_has_class(const usb_device_t *device, uint8_t device_class);

bool usb_device_attach(usb_device_t *device);
/* The interface changes as well, which can reset its alternate setting: usb_device_attach is for
 * what needs none, as control transfers */
bool usb_device_attach_interface(usb_device_t *device, uint8_t interface_number);
int usb_device_set_alt_setting(usb_device_t *device, uint8_t alt_setting);
int usb_device_cancel(usb_device_t *device, uint8_t endpoint);
int usb_device_submit(usb_device_t *device, const usb_transfer_t *transfer);
const char *usb_device_error_name(const usb_device_t *device, int error);
/* What an emulated device does with USB_SET_INTERFACE */
int usb_device_select_interface(usb_device_t *device, const usb_transfer_t *transfer);

/* Devices sorted by their ID, each with a reference of the list's */
#define USB_MAX_DEVICES 64
typedef struct usb_device_list
{
   uint32_t count;
   uint64_t ids[USB_MAX_DEVICES];
   usb_device_t *devices[USB_MAX_DEVICES];
} usb_device_list_t;

void usb_device_list_clear(usb_device_list_t *list);
/* Lent; NULL when it is not there */
usb_device_t *usb_device_list_find(const usb_device_list_t *list, uint64_t id);
/* Takes a reference of the caller's, in place of a device with that ID */
void usb_device_list_add(usb_device_list_t *list, usb_device_t *device);
/* Gives the list's reference to the caller */
usb_device_t *usb_device_list_take(usb_device_list_t *list, uint32_t index);

RETRO_END_DECLS

#endif
