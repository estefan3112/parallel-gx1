/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbDevice.h"

#include <stddef.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"

/* As a title reads them */
typedef char device_descriptor_check[sizeof(usb_device_descriptor_t) == 18 ? 1 : -1];
typedef char config_descriptor_check[sizeof(usb_config_descriptor_t) == 10 ? 1 : -1];
typedef char interface_descriptor_check[sizeof(usb_interface_descriptor_t) == 9 ? 1 : -1];
typedef char endpoint_descriptor_check[sizeof(usb_endpoint_descriptor_t) == 8 ? 1 : -1];

void usb_device_descriptor_swap(usb_device_descriptor_t *descriptor)
{
   descriptor->usb_version = common_swap16(descriptor->usb_version);
   descriptor->vid         = common_swap16(descriptor->vid);
   descriptor->pid         = common_swap16(descriptor->pid);
   descriptor->version     = common_swap16(descriptor->version);
}

void usb_config_descriptor_swap(usb_config_descriptor_t *descriptor)
{
   descriptor->total_length = common_swap16(descriptor->total_length);
}

void usb_endpoint_descriptor_swap(usb_endpoint_descriptor_t *descriptor)
{
   descriptor->max_packet_size = common_swap16(descriptor->max_packet_size);
}

uint64_t usb_device_make_id(uint16_t vid, uint16_t pid, uint8_t bus, uint8_t address)
{
   return (uint64_t)vid << 32 | (uint64_t)pid << 16 | (uint64_t)bus << 8 | address;
}

void usb_device_init(usb_device_t *device, const usb_device_ops_t *ops,
      const usb_descriptors_t *tables, uint64_t id)
{
   device->ops    = ops;
   device->tables = tables;
   device->id     = id;
   if (tables)
      device->descriptor = tables->device;
   device->interface_number = 0;
   device->is_attached      = false;
   retro_atomic_int_init(&device->references, 1);
}

void usb_device_add_reference(usb_device_t *device)
{
   retro_atomic_fetch_add_int(&device->references, 1);
}

void usb_device_release(usb_device_t *device)
{
   if (retro_atomic_fetch_sub_int(&device->references, 1) == 1)
      device->ops->destroy(device);
}

const usb_config_descriptor_t *usb_device_config(const usb_device_t *device, uint32_t index)
{
   if (device->ops->config)
      return device->ops->config(device, index);
   return index == 0 ? &device->tables->config : NULL;
}

const usb_interface_descriptor_t *usb_device_interface(const usb_device_t *device,
      uint32_t config, uint32_t index)
{
   if (device->ops->interface_at)
      return device->ops->interface_at(device, config, index);
   return index < device->tables->num_interfaces ? &device->tables->interfaces[index] : NULL;
}

const usb_endpoint_descriptor_t *usb_device_endpoint(const usb_device_t *device, uint32_t config,
      uint8_t interface_number, uint8_t alt_setting, uint32_t index)
{
   if (device->ops->endpoint)
      return device->ops->endpoint(device, config, interface_number, alt_setting, index);
   return index < device->tables->num_endpoints ? &device->tables->endpoints[index] : NULL;
}

uint8_t usb_device_num_alt_settings(const usb_device_t *device, uint8_t interface_number)
{
   return device->ops->num_alt_settings ? device->ops->num_alt_settings(device, interface_number)
                                        : 0;
}

bool usb_device_has_class(const usb_device_t *device, uint8_t device_class)
{
   const usb_interface_descriptor_t *descriptor;
   uint32_t i;

   if (device->descriptor.device_class == device_class)
      return true;
   for (i = 0; (descriptor = usb_device_interface(device, 0, i)) != NULL; i++)
   {
      if (descriptor->interface_class == device_class)
         return true;
   }
   return false;
}

bool usb_device_attach(usb_device_t *device)
{
   if (!device->is_attached)
      device->is_attached = !device->ops->attach || device->ops->attach(device);
   return device->is_attached;
}

bool usb_device_attach_interface(usb_device_t *device, uint8_t interface_number)
{
   if (!usb_device_attach(device))
      return false;
   device->interface_number = interface_number;
   return true;
}

int usb_device_set_alt_setting(usb_device_t *device, uint8_t alt_setting)
{
   return device->ops->set_alt_setting ? device->ops->set_alt_setting(device, alt_setting) : 0;
}

int usb_device_cancel(usb_device_t *device, uint8_t endpoint)
{
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "[%04x:%04x %u] Cancelling transfers (endpoint %#x)", (unsigned)device->descriptor.vid,
         (unsigned)device->descriptor.pid, (unsigned)device->interface_number, (unsigned)endpoint);
   return device->ops->cancel ? device->ops->cancel(device, endpoint) : 0;
}

int usb_device_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   if (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "[%04x:%04x %u] Transfer of kind %d: request=%04x value=%04x index=%04x length=%04x "
            "endpoint=%02x num_packets=%u",
            (unsigned)device->descriptor.vid, (unsigned)device->descriptor.pid,
            (unsigned)device->interface_number, (int)transfer->kind,
            (unsigned)usb_transfer_request(transfer), (unsigned)transfer->value,
            (unsigned)transfer->index, (unsigned)transfer->length, (unsigned)transfer->endpoint,
            (unsigned)transfer->num_packets);
   return device->ops->submit(device, transfer);
}

const char *usb_device_error_name(const usb_device_t *device, int error)
{
   return device->ops->error_name ? device->ops->error_name(error) : "unknown error";
}

int usb_device_select_interface(usb_device_t *device, const usb_transfer_t *transfer)
{
   device->interface_number = (uint8_t)transfer->index;
   usb_transfer_reply(transfer, (int32_t)transfer->length);
   return 0;
}

void usb_device_list_clear(usb_device_list_t *list)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
      usb_device_release(list->devices[i]);
   list->count = 0;
}

/* Where the ID is or would go */
static uint32_t lower_bound(const usb_device_list_t *list, uint64_t id)
{
   uint32_t first = 0;
   uint32_t last  = list->count;
   while (first < last)
   {
      const uint32_t middle = first + (last - first) / 2;
      if (list->ids[middle] < id)
         first = middle + 1;
      else
         last = middle;
   }
   return first;
}

usb_device_t *usb_device_list_find(const usb_device_list_t *list, uint64_t id)
{
   const uint32_t i = lower_bound(list, id);
   return i < list->count && list->ids[i] == id ? list->devices[i] : NULL;
}

void usb_device_list_add(usb_device_list_t *list, usb_device_t *device)
{
   const uint32_t i = lower_bound(list, device->id);

   if (i < list->count && list->ids[i] == device->id)
   {
      usb_device_release(list->devices[i]);
      list->devices[i] = device;
      return;
   }
   if (list->count == USB_MAX_DEVICES)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Too many USB devices");
      usb_device_release(device);
      return;
   }
   memmove(&list->ids[i + 1], &list->ids[i], (list->count - i) * sizeof(list->ids[0]));
   memmove(&list->devices[i + 1], &list->devices[i],
         (list->count - i) * sizeof(list->devices[0]));
   list->ids[i]     = device->id;
   list->devices[i] = device;
   list->count++;
}

usb_device_t *usb_device_list_take(usb_device_list_t *list, uint32_t index)
{
   usb_device_t *const device = list->devices[index];
   const uint32_t after       = --list->count - index;

   memmove(&list->ids[index], &list->ids[index + 1], after * sizeof(list->ids[0]));
   memmove(&list->devices[index], &list->devices[index + 1], after * sizeof(list->devices[0]));
   return device;
}
