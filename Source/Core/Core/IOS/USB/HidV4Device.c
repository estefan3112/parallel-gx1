/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/HidV4Device.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/IOS/USB/UsbHost.h"

enum
{
   HID_GET_DEVICE_CHANGE = 0,
   HID_SET_SUSPEND = 1,
   HID_CONTROL = 2,
   HID_INTERRUPT_IN = 3,
   HID_INTERRUPT_OUT = 4,
   HID_GET_US_STRING = 5,
   HID_GET_VERSION = 6,
   HID_SHUTDOWN = 7,
   HID_CANCEL_INTERRUPT = 8
};

#define HID_VERSION 0x40001

/* What it is asked for a transfer:
 * https://wiibrew.org/w/index.php?title=/dev/usb/hid&oldid=96809 */
#define TRANSFER_SIZE 32
#define TRANSFER_DEVICE 16
#define TRANSFER_REQUEST_TYPE 20 /* of a control transfer, as are the next */
#define TRANSFER_REQUEST 21
#define TRANSFER_VALUE 22
#define TRANSFER_INDEX 24
#define TRANSFER_LENGTH 26
#define TRANSFER_ENDPOINT 20 /* of an interrupt transfer, as is the next */
#define TRANSFER_INTERRUPT_LENGTH 24
#define TRANSFER_STRING 20 /* the string's index */
#define TRANSFER_ADDRESS 28

#define DEVICE_CHANGE_SIZE 0x600
/* What is after the last device there is */
#define NO_MORE_DEVICES 0xffffffffu

/* The ID a title knows a device by: the lowest there is none for */
typedef struct hid_id
{
   int32_t number;
   uint64_t device_id;
} hid_id_t;

typedef struct hid_v4_device
{
   usb_host_t host;
   /* What GET_DEVICE_CHANGE is for: the next one is replied to at once */
   bool has_changes;
   bool is_shut_down;
   uint32_t change_request; /* the address of the one that waits for it, 0 for none */
   hid_id_t ids[USB_MAX_DEVICES]; /* sorted by the number */
   uint32_t num_ids;
} hid_v4_device_t;

/* The IDs */

static usb_device_t *find_device(const hid_v4_device_t *hid, int32_t number)
{
   uint32_t i;
   for (i = 0; i < hid->num_ids; i++)
   {
      if (hid->ids[i].number == number)
         return usb_device_list_find(&hid->host.devices, hid->ids[i].device_id);
   }
   return NULL;
}

/* Its place in the IDs, or how many there are */
static uint32_t find_id(const hid_v4_device_t *hid, uint64_t device_id)
{
   uint32_t i = 0;
   while (i < hid->num_ids && hid->ids[i].device_id != device_id)
      i++;
   return i;
}

/* False when it has one, as those of a state do */
static bool add_id(hid_v4_device_t *hid, uint64_t device_id)
{
   uint32_t i = 0;
   if (find_id(hid, device_id) < hid->num_ids)
      return false;
   if (hid->num_ids == USB_MAX_DEVICES)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Too many HID devices");
      return false;
   }
   while (i < hid->num_ids && hid->ids[i].number == (int32_t)i)
      i++;
   memmove(&hid->ids[i + 1], &hid->ids[i], (hid->num_ids - i) * sizeof(hid->ids[0]));
   hid->ids[i].number    = (int32_t)i;
   hid->ids[i].device_id = device_id;
   hid->num_ids++;
   return true;
}

static void remove_id(hid_v4_device_t *hid, uint64_t device_id)
{
   const uint32_t i = find_id(hid, device_id);
   if (i == hid->num_ids)
      return;
   hid->num_ids--;
   memmove(&hid->ids[i], &hid->ids[i + 1], (hid->num_ids - i) * sizeof(hid->ids[0]));
}

/* The devices there are */

typedef struct entry
{
   uint32_t size;
   uint8_t bytes[2048];
} entry_t;

/* A descriptor, which is padded to 4 bytes; false when it does not fit */
static bool add_descriptor(entry_t *entry, const void *descriptor, uint32_t size)
{
   const uint32_t padded = common_align_up_u32(size, 4);
   if (entry->size + padded > sizeof(entry->bytes))
      return false;
   memcpy(entry->bytes + entry->size, descriptor, size);
   memset(entry->bytes + entry->size + size, 0, padded - size);
   entry->size += padded;
   return true;
}

static bool add_interface(entry_t *entry, const usb_device_t *device, uint32_t config,
      const usb_interface_descriptor_t *descriptor)
{
   const usb_endpoint_descriptor_t *next;
   uint32_t i;

   if (!add_descriptor(entry, descriptor, sizeof(*descriptor)))
      return false;
   for (i = 0; (next = usb_device_endpoint(device, config, descriptor->number,
                      descriptor->alt_setting, i)) != NULL; i++)
   {
      usb_endpoint_descriptor_t endpoint = *next;
      usb_endpoint_descriptor_swap(&endpoint);
      if (!add_descriptor(entry, &endpoint, sizeof(endpoint)))
         return false;
   }
   return true;
}

/* Its size, that ID and all of its descriptors, the interfaces from the last one on; false when
 * these do not fit */
static bool make_entry(const hid_v4_device_t *hid, const usb_device_t *device, entry_t *entry)
{
   usb_device_descriptor_t descriptor = device->descriptor;
   const uint32_t id                  = find_id(hid, device->id);
   const usb_config_descriptor_t *next;
   uint32_t start[2];
   uint32_t c;

   entry->size = sizeof(start);
   usb_device_descriptor_swap(&descriptor);
   if (!add_descriptor(entry, &descriptor, sizeof(descriptor)))
      return false;
   for (c = 0; (next = usb_device_config(device, c)) != NULL; c++)
   {
      usb_config_descriptor_t config = *next;
      uint32_t i                     = 0;

      config.padding = 0;
      usb_config_descriptor_swap(&config);
      if (!add_descriptor(entry, &config, sizeof(config)))
         return false;
      while (usb_device_interface(device, c, i))
         i++;
      while (i-- > 0)
      {
         if (!add_interface(entry, device, c, usb_device_interface(device, c, i)))
            return false;
      }
   }
   start[0] = common_swap32(entry->size);
   start[1] = id < hid->num_ids ? common_swap32((uint32_t)hid->ids[id].number) : 0xffffffff;
   memcpy(entry->bytes, start, sizeof(start));
   return true;
}

static void reply_to_change(hid_v4_device_t *hid)
{
   ios_kernel_t *const kernel          = hid->host.base.kernel;
   const usb_device_list_t *const list = &hid->host.devices;
   ios_ioctl_request_t request;
   uint32_t offset = 0;
   uint32_t i;

   if (!hid->change_request)
   {
      hid->has_changes = true;
      return;
   }
   request = ios_ioctl_request_at(kernel->memory, hid->change_request);
   for (i = 0; i < list->count; i++)
   {
      entry_t entry;
      if (!make_entry(hid, list->devices[i], &entry)
            || offset + entry.size > request.buffer_out_size - 1)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "Too many devices connected, skipping");
         break;
      }
      mem_copy_to_emu(kernel->memory, request.buffer_out + offset, entry.bytes, entry.size);
      offset += entry.size;
   }
   mem_write_u32(kernel->memory, NO_MORE_DEVICES, request.buffer_out + offset);
   ios_kernel_reply_in(kernel, &request.base, IPC_SUCCESS, 0, CT_FROM_ANY);
   hid->change_request = 0;
}

static bool hid_accepts(const usb_device_t *device)
{
   return usb_device_has_class(device, USB_CLASS_HID);
}

static void hid_inserted(usb_host_t *host, usb_device_t *device)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)host;
   if (add_id(hid, device->id))
      reply_to_change(hid);
}

static void hid_removed(usb_host_t *host, usb_device_t *device)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)host;
   remove_id(hid, device->id);
   reply_to_change(hid);
}

static void hid_loaded(usb_host_t *host)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)host;
   bool is_changed            = false;
   uint32_t i                 = 0;

   while (i < hid->num_ids)
   {
      const uint64_t id = hid->ids[i].device_id;
      /* Older states can have one more than once */
      if (usb_device_list_find(&host->devices, id) && find_id(hid, id) == i)
      {
         i++;
         continue;
      }
      hid->num_ids--;
      memmove(&hid->ids[i], &hid->ids[i + 1], (hid->num_ids - i) * sizeof(hid->ids[0]));
      is_changed = true;
   }
   if (is_changed)
      reply_to_change(hid);
}

/* Requests */

static ios_reply_t get_device_change(hid_v4_device_t *hid, const ios_ioctl_request_t *request)
{
   if (!request->buffer_out || request->buffer_out_size != DEVICE_CHANGE_SIZE)
      return ios_reply(IPC_EINVAL);
   hid->change_request = request->base.address;
   if (hid->has_changes || hid->is_shut_down)
   {
      reply_to_change(hid);
      hid->has_changes  = false;
      hid->is_shut_down = false;
   }
   return ios_reply_none();
}

static ios_reply_t shut_down(hid_v4_device_t *hid)
{
   ios_kernel_t *const kernel = hid->host.base.kernel;
   if (hid->change_request)
   {
      const ios_ioctl_request_t request =
            ios_ioctl_request_at(kernel->memory, hid->change_request);
      mem_write_u32(kernel->memory, NO_MORE_DEVICES, request.buffer_out);
      ios_kernel_reply(kernel, &request.base, -1);
      hid->change_request = 0;
      hid->is_shut_down   = true;
   }
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t cancel_interrupt(hid_v4_device_t *hid, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = hid->host.base.kernel->memory;
   usb_device_t *device;

   if (!request->buffer_in || request->buffer_in_size != 8)
      return ios_reply(IPC_EINVAL);
   device = find_device(hid, (int32_t)mem_read_u32(memory, request->buffer_in));
   if (!device)
      return ios_reply(IPC_ENOENT);
   usb_device_cancel(device, mem_read_u8(memory, request->buffer_in + 4));
   return ios_reply(IPC_SUCCESS);
}

static void make_transfer(usb_transfer_t *transfer, ios_kernel_t *kernel,
      const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = kernel->memory;
   const uint32_t in                    = request->buffer_in;

   memset(transfer, 0, sizeof(*transfer));
   transfer->kernel  = kernel;
   transfer->request = request->base;
   transfer->address = mem_read_u32(memory, in + TRANSFER_ADDRESS);
   switch (request->request)
   {
      case HID_CONTROL:
         transfer->kind         = USB_CONTROL_TRANSFER;
         transfer->request_type = mem_read_u8(memory, in + TRANSFER_REQUEST_TYPE);
         transfer->request_code = mem_read_u8(memory, in + TRANSFER_REQUEST);
         transfer->value        = mem_read_u16(memory, in + TRANSFER_VALUE);
         transfer->index        = mem_read_u16(memory, in + TRANSFER_INDEX);
         transfer->length       = mem_read_u16(memory, in + TRANSFER_LENGTH);
         break;
      case HID_GET_US_STRING:
         /* A control transfer as well, for the string in the English of the US */
         transfer->kind         = USB_CONTROL_TRANSFER;
         transfer->request_type = USB_ENDPOINT_IN;
         transfer->request_code = USB_GET_DESCRIPTOR;
         transfer->value     = (uint16_t)(0x03 << 8 | mem_read_u8(memory, in + TRANSFER_STRING));
         transfer->index     = 0x0409;
         transfer->length    = 255;
         transfer->is_string = true;
         break;
      default:
         transfer->kind     = USB_INTERRUPT_TRANSFER;
         transfer->endpoint = (uint8_t)mem_read_u32(memory, in + TRANSFER_ENDPOINT);
         transfer->length   = mem_read_u32(memory, in + TRANSFER_INTERRUPT_LENGTH);
         break;
   }
}

static ios_reply_t submit(hid_v4_device_t *hid, const ios_ioctl_request_t *request)
{
   ios_kernel_t *const kernel = hid->host.base.kernel;
   usb_transfer_t transfer;
   usb_device_t *device;

   if (!request->buffer_in || request->buffer_in_size != TRANSFER_SIZE)
      return ios_reply(IPC_EINVAL);
   device = find_device(hid,
         (int32_t)mem_read_u32(kernel->memory, request->buffer_in + TRANSFER_DEVICE));
   if (!device)
      return ios_reply(IPC_ENOENT);
   if (!usb_device_attach(device))
      return ios_reply(IPC_EINVAL);
   make_transfer(&transfer, kernel, request);
   return usb_host_submit(device, &transfer);
}

static ios_reply_t hid_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)device;

   ios_ioctl_log(request, device->name, COMMON_LOG_IOS_USB, COMMON_LOG_LDEBUG);
   switch (request->request)
   {
      case HID_GET_VERSION:
         return ios_reply(HID_VERSION);
      case HID_GET_DEVICE_CHANGE:
         return get_device_change(hid, request);
      case HID_SHUTDOWN:
         return shut_down(hid);
      case HID_CANCEL_INTERRUPT:
         return cancel_interrupt(hid, request);
      case HID_GET_US_STRING:
      case HID_CONTROL:
      case HID_INTERRUPT_IN:
      case HID_INTERRUPT_OUT:
         return submit(hid, request);
      case HID_SET_SUSPEND: /* IOS does nothing for it either */
         return ios_reply(IPC_SUCCESS);
      default:
         ios_ioctl_dump_unknown(request, device->kernel->memory, device->name, COMMON_LOG_IOS_USB,
               COMMON_LOG_LERROR);
         return ios_reply(IPC_SUCCESS);
   }
}

static bool do_id_count(pointer_wrap_t *p, uint32_t *count)
{
   POINTER_WRAP_DO(p, *count);
   if (*count <= USB_MAX_DEVICES)
      return true;
   p->mode = POINTER_WRAP_MEASURE;
   return false;
}

/* The IDs are there twice: by the number and by the device */
static void do_ids(hid_v4_device_t *hid, pointer_wrap_t *p)
{
   uint8_t order[USB_MAX_DEVICES];
   uint32_t count = hid->num_ids;
   uint32_t i;

   if (!do_id_count(p, &count))
      return;
   hid->num_ids = count;
   for (i = 0; i < count; i++)
   {
      POINTER_WRAP_DO(p, hid->ids[i].number);
      POINTER_WRAP_DO(p, hid->ids[i].device_id);
   }
   for (i = 0; i < count; i++)
   {
      uint32_t j = i;
      for (; j > 0 && hid->ids[order[j - 1]].device_id > hid->ids[i].device_id; j--)
         order[j] = order[j - 1];
      order[j] = (uint8_t)i;
   }
   if (!do_id_count(p, &count))
      return;
   for (i = 0; i < count; i++)
   {
      hid_id_t id = hid->ids[i < hid->num_ids ? order[i] : 0];
      POINTER_WRAP_DO(p, id.device_id);
      POINTER_WRAP_DO(p, id.number);
   }
}

static void hid_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)device;
   pointer_wrap_do_bool(p, &hid->has_changes);
   POINTER_WRAP_DO(p, hid->change_request);
   do_ids(hid, p);
   usb_host_do_state(&hid->host, p);
}

static void hid_destroy(ios_device_t *device)
{
   hid_v4_device_t *const hid = (hid_v4_device_t*)device;
   usb_host_deinit(&hid->host);
   free(hid);
}

ios_device_t *ios_hid_v4_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      hid_destroy, hid_do_state, usb_host_open, NULL, NULL, NULL, NULL, hid_ioctl, NULL,
      usb_host_update, true
   };
   static const usb_host_ops_t host_ops = {
      hid_accepts, hid_inserted, hid_removed, NULL, hid_loaded
   };
   hid_v4_device_t *const hid           = (hid_v4_device_t*)calloc(1, sizeof(*hid));

   if (!hid)
      return NULL;
   usb_host_init(&hid->host, &ops, &host_ops, kernel, "/dev/usb/hid");
   hid->has_changes = true;
   return &hid->host.base;
}
