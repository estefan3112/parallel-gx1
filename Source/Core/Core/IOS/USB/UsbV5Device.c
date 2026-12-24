/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbV5Device.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/IOS/USB/UsbHost.h"

enum
{
   V5_GET_VERSION = 0,
   V5_GET_DEVICE_CHANGE = 1,
   V5_SHUTDOWN = 2,
   V5_GET_DEVICE_INFO = 3,
   V5_ATTACH_FINISH = 6,
   V5_SET_ALT_SETTING = 7, /* not of /dev/usb/hid */
   V5_SUSPEND_RESUME = 16,
   V5_CANCEL_ENDPOINT = 17,
   V5_CONTROL = 18,
   V5_INTERRUPT = 19,
   V5_ISOCHRONOUS = 20, /* not of /dev/usb/hid, as the next */
   V5_BULK = 21
};

#define V5_VERSION 0x50001

/* The sizes of what is passed */
#define DEVICE_REQUEST_SIZE 0x20 /* for one device, whose ID it starts with */
#define VERSION_SIZE 0x20
#define DEVICE_CHANGE_SIZE 0x180
#define VEN_INFO_SIZE 0xc0
#define HID_INFO_SIZE 0x60

/* An interface of a USB device: each is a device to a title. In savestates, with its padding. */
#define NUM_SLOTS 32
typedef struct v5_slot
{
   bool in_use;
   uint8_t interface_number;
   uint16_t number;
   uint64_t device_id;
} v5_slot_t;

typedef char v5_slot_size_check[sizeof(v5_slot_t) == 16 ? 1 : -1];

/* An entry of the list of them, in big endian */
typedef struct v5_entry
{
   /* The ID */
   uint8_t reserved;
   uint8_t slot;
   uint16_t id_number;

   uint16_t vid;
   uint16_t pid;
   uint16_t number;
   uint8_t interface_number;
   uint8_t num_alt_settings;
} v5_entry_t;

typedef char v5_entry_size_check[sizeof(v5_entry_t) == 12 ? 1 : -1];

typedef struct v5_device
{
   usb_host_t host;
   bool is_hid; /* and else it is /dev/usb/ven */
   bool has_new_slots; /* or fewer, since a title was last told */
   bool has_changes;   /* the next GET_DEVICE_CHANGE is replied to at once */
   uint32_t change_request; /* the address of the one that waits for that, 0 for none */
   v5_slot_t slots[NUM_SLOTS];
   uint16_t next_number; /* for the slots of the next change */
   /* The alternate setting a title last asked about, for /dev/usb/hid */
   uint8_t alt_settings[NUM_SLOTS];
} v5_device_t;

/* The devices there are */

static bool has_slot(const v5_device_t *v5, uint64_t device_id, uint8_t interface_number)
{
   uint32_t i;
   for (i = 0; i < NUM_SLOTS; i++)
   {
      if (v5->slots[i].in_use && v5->slots[i].device_id == device_id
            && v5->slots[i].interface_number == interface_number)
         return true;
   }
   return false;
}

static void v5_inserted(usb_host_t *host, usb_device_t *device)
{
   v5_device_t *const v5 = (v5_device_t*)host;
   const usb_interface_descriptor_t *descriptor;
   uint32_t i;

   for (i = 0; (descriptor = usb_device_interface(device, 0, i)) != NULL; i++)
   {
      int slot = NUM_SLOTS - 1;
      if (descriptor->alt_setting != 0 || has_slot(v5, device->id, descriptor->number))
         continue;
      /* From the last one on */
      while (slot >= 0 && v5->slots[slot].in_use)
         slot--;
      if (slot < 0)
         return;
      v5->slots[slot].in_use           = true;
      v5->slots[slot].interface_number = descriptor->number;
      v5->slots[slot].number           = v5->next_number;
      v5->slots[slot].device_id        = device->id;
      v5->alt_settings[slot]           = 0;
      v5->has_new_slots                = true;
   }
}

static void v5_removed(usb_host_t *host, usb_device_t *device)
{
   v5_device_t *const v5 = (v5_device_t*)host;
   uint32_t i;
   for (i = 0; i < NUM_SLOTS; i++)
   {
      if (v5->slots[i].in_use && v5->slots[i].device_id == device->id)
      {
         v5->slots[i].in_use = false;
         v5->has_new_slots   = true;
      }
   }
}

static void reply_to_change(v5_device_t *v5)
{
   ios_kernel_t *const kernel = v5->host.base.kernel;
   ios_ioctl_request_t request;
   int32_t count = 0;
   int i;

   if (!v5->change_request)
   {
      v5->has_changes = true;
      return;
   }
   request = ios_ioctl_request_at(kernel->memory, v5->change_request);
   for (i = NUM_SLOTS - 1; i >= 0; i--)
   {
      const v5_slot_t *const slot = &v5->slots[i];
      const usb_device_t *const device =
            slot->in_use ? usb_device_list_find(&v5->host.devices, slot->device_id) : NULL;
      v5_entry_t entry;

      if (!device)
         continue;
      /* For /dev/usb/ven the second byte of the address of a request within IOS, most often this
       * one on hardware */
      entry.reserved         = v5->is_hid ? slot->interface_number : 0xe7;
      entry.slot             = (uint8_t)i;
      entry.id_number        = common_swap16(slot->number);
      entry.vid              = common_swap16(device->descriptor.vid);
      entry.pid              = common_swap16(device->descriptor.pid);
      entry.number           = common_swap16(slot->number);
      entry.interface_number = slot->interface_number;
      entry.num_alt_settings = usb_device_num_alt_settings(device, slot->interface_number);
      mem_copy_to_emu(kernel->memory, request.buffer_out + (uint32_t)count * sizeof(entry), &entry,
            sizeof(entry));
      count++;
   }
   ios_kernel_reply_in(kernel, &request.base, count, 0, CT_FROM_ANY);
   v5->change_request = 0;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "%d USBv5 device(s), including interfaces", (int)count);
}

static void v5_changed(usb_host_t *host)
{
   v5_device_t *const v5 = (v5_device_t*)host;
   /* It has none for the devices of a state that are there */
   if (!v5->has_new_slots)
      return;
   v5->has_new_slots = false;
   reply_to_change(v5);
   v5->next_number++;
}

static void v5_loaded(usb_host_t *host)
{
   v5_device_t *const v5 = (v5_device_t*)host;
   uint32_t i;

   for (i = 0; i < NUM_SLOTS; i++)
   {
      v5_slot_t *const slot = &v5->slots[i];
      if (!slot->in_use)
         continue;
      if (!usb_device_list_find(&host->devices, slot->device_id))
      {
         slot->in_use      = false;
         v5->has_new_slots = true;
      }
      else if (slot->number >= v5->next_number)
      {
         v5->next_number = (uint16_t)(slot->number + 1);
      }
   }
   v5_changed(host);
}

static bool hid_accepts(const usb_device_t *device)
{
   return usb_device_has_class(device, USB_CLASS_HID);
}

/* The slot of the ID at address; NULL when there is none, and when its device is not there */
static v5_slot_t *find_slot(v5_device_t *v5, uint32_t address, usb_device_t **device)
{
   const memory_manager_t *const memory = v5->host.base.kernel->memory;
   const uint8_t index                  = mem_read_u8(memory, address + 1);
   v5_slot_t *slot;

   if (index >= NUM_SLOTS)
      return NULL;
   slot = &v5->slots[index];
   if (!slot->in_use || slot->number != mem_read_u16(memory, address + 2))
      return NULL;
   *device = usb_device_list_find(&v5->host.devices, slot->device_id);
   return *device ? slot : NULL;
}

/* Requests */

static ios_reply_t get_version(const v5_device_t *v5, const ios_ioctl_request_t *request)
{
   if (request->buffer_in || request->buffer_in_size || !request->buffer_out
         || request->buffer_out_size != VERSION_SIZE)
      return ios_reply(IPC_EINVAL);
   mem_write_u32(v5->host.base.kernel->memory, V5_VERSION, request->buffer_out);
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t get_device_change(v5_device_t *v5, const ios_ioctl_request_t *request)
{
   if (request->buffer_out_size != DEVICE_CHANGE_SIZE || v5->change_request)
      return ios_reply(IPC_EINVAL);
   v5->change_request = request->base.address;
   if (v5->has_changes)
   {
      reply_to_change(v5);
      v5->has_changes = false;
   }
   return ios_reply_none();
}

static ios_reply_t shut_down(v5_device_t *v5, const ios_ioctl_request_t *request)
{
   if (request->buffer_in || request->buffer_in_size || request->buffer_out
         || request->buffer_out_size)
      return ios_reply(IPC_EINVAL);
   if (v5->change_request)
   {
      ios_kernel_reply_at(v5->host.base.kernel, v5->change_request, IPC_SUCCESS, CT_FROM_CPU);
      v5->change_request = 0;
   }
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t set_alt_setting(const v5_slot_t *slot, usb_device_t *device,
      uint8_t alt_setting)
{
   if (!usb_device_attach_interface(device, slot->interface_number))
      return ios_reply(-1);
   return ios_reply(usb_device_set_alt_setting(device, alt_setting) == 0 ? IPC_SUCCESS
                                                                         : IPC_EINVAL);
}

/* The address of a slot's endpoint for interrupt transfers to the device or from it, 0 for none */
static uint8_t interrupt_endpoint(const v5_device_t *v5, const v5_slot_t *slot,
      const usb_device_t *device, bool is_out)
{
   const uint8_t alt_setting = v5->alt_settings[slot - v5->slots];
   const usb_endpoint_descriptor_t *endpoint;
   uint8_t address = 0;
   uint32_t i;

   for (i = 0; (endpoint = usb_device_endpoint(device, 0, slot->interface_number, alt_setting, i))
         != NULL; i++)
   {
      if (endpoint->attributes == USB_INTERRUPT_ENDPOINT
            && !(endpoint->address & USB_ENDPOINT_IN) == is_out)
         address = endpoint->address;
   }
   return address;
}

static ios_reply_t cancel_endpoint(const v5_device_t *v5, const v5_slot_t *slot,
      usb_device_t *device, uint8_t value)
{
   if (!v5->is_hid)
      return ios_reply(usb_device_cancel(device, value) < 0 ? IPC_EINVAL : IPC_SUCCESS);
   /* TODO: What is cancelled is to end with -7022 */
   if (value == 1 || value == 2)
      value = interrupt_endpoint(v5, slot, device, value == 2);
   else
      value = 0;
   usb_device_cancel(device, value);
   return ios_reply(IPC_SUCCESS);
}

static const usb_interface_descriptor_t *find_interface(const usb_device_t *device,
      uint8_t number, uint8_t alt_setting)
{
   const usb_interface_descriptor_t *descriptor;
   uint32_t i;
   for (i = 0; (descriptor = usb_device_interface(device, 0, i)) != NULL; i++)
   {
      if (descriptor->number == number && descriptor->alt_setting == alt_setting)
         break;
   }
   return descriptor;
}

/* The descriptors of the first configuration, the only one IOS looks at */
static ios_reply_t get_device_info(v5_device_t *v5, const v5_slot_t *slot,
      const usb_device_t *device, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory     = v5->host.base.kernel->memory;
   const uint32_t out                 = request->buffer_out;
   const uint32_t descriptors         = out + (v5->is_hid ? 36 : 20);
   const uint8_t alt_setting          = mem_read_u8(memory, request->buffer_in + 8);
   usb_device_descriptor_t descriptor = device->descriptor;
   const usb_config_descriptor_t *lent_config;
   const usb_interface_descriptor_t *interface_descriptor;
   const usb_endpoint_descriptor_t *next;
   usb_config_descriptor_t config;
   uint32_t i;

   if (!out || request->buffer_out_size != (v5->is_hid ? HID_INFO_SIZE : VEN_INFO_SIZE))
      return ios_reply(IPC_EINVAL);
   mem_memset(memory, out, 0, request->buffer_out_size);
   mem_write_u32(memory, mem_read_u32(memory, request->buffer_in), out);
   mem_write_u32(memory, 1, out + 4);
   usb_device_descriptor_swap(&descriptor);
   mem_copy_to_emu(memory, descriptors, &descriptor, sizeof(descriptor));

   lent_config = usb_device_config(device, 0);
   if (!lent_config)
      return ios_reply(IPC_EINVAL);
   config         = *lent_config;
   config.padding = 0;
   usb_config_descriptor_swap(&config);
   mem_copy_to_emu(memory, descriptors + 20, &config, sizeof(config));

   interface_descriptor = find_interface(device, slot->interface_number, alt_setting);
   if (!interface_descriptor)
      return ios_reply(IPC_EINVAL);
   v5->alt_settings[slot - v5->slots] = alt_setting;
   mem_copy_to_emu(memory, descriptors + 32, interface_descriptor, sizeof(*interface_descriptor));

   for (i = 0; (next = usb_device_endpoint(device, 0, slot->interface_number, alt_setting, i))
         != NULL; i++)
   {
      usb_endpoint_descriptor_t endpoint = *next;
      uint32_t place                     = i;

      if (v5->is_hid)
      {
         /* The interrupt ones alone, the one to the host first */
         if (endpoint.attributes != USB_INTERRUPT_ENDPOINT)
            continue;
         place = endpoint.address & USB_ENDPOINT_IN ? 0 : 1;
      }
      else if (i == (VEN_INFO_SIZE - 64) / sizeof(endpoint))
      {
         break;
      }
      usb_endpoint_descriptor_swap(&endpoint);
      mem_copy_to_emu(memory, descriptors + 44 + place * (uint32_t)sizeof(endpoint), &endpoint,
            sizeof(endpoint));
   }
   return ios_reply(IPC_SUCCESS);
}

/* Those for one device */
static ios_reply_t device_ioctl(v5_device_t *v5, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = v5->host.base.kernel->memory;
   usb_device_t *device;
   const v5_slot_t *slot;

   if (!request->buffer_in || request->buffer_in_size != DEVICE_REQUEST_SIZE)
      return ios_reply(IPC_EINVAL);
   slot = find_slot(v5, request->buffer_in, &device);
   if (!slot)
      return ios_reply(IPC_EINVAL);
   switch (request->request)
   {
      case V5_GET_DEVICE_INFO:
         return get_device_info(v5, slot, device, request);
      case V5_SET_ALT_SETTING:
         return set_alt_setting(slot, device, mem_read_u8(memory, request->buffer_in + 8));
      case V5_CANCEL_ENDPOINT:
         return cancel_endpoint(v5, slot, device, mem_read_u8(memory, request->buffer_in + 8));
      default:
         /* Not done, as libusb has no power management */
         common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "[%04x:%04x %u] Received %s command", (unsigned)device->descriptor.vid,
               (unsigned)device->descriptor.pid, (unsigned)slot->interface_number,
               mem_read_u32(memory, request->buffer_in + 8) ? "resume" : "suspend");
         return ios_reply(IPC_SUCCESS);
   }
}

static ios_reply_t v5_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   v5_device_t *const v5 = (v5_device_t*)device;

   ios_ioctl_log(request, device->name, COMMON_LOG_IOS_USB, COMMON_LOG_LINFO);
   switch (request->request)
   {
      case V5_GET_VERSION:
         return get_version(v5, request);
      case V5_GET_DEVICE_CHANGE:
         return get_device_change(v5, request);
      case V5_SHUTDOWN:
         return shut_down(v5, request);
      case V5_ATTACH_FINISH:
         return ios_reply(IPC_SUCCESS);
      case V5_SET_ALT_SETTING:
         if (v5->is_hid)
            break;
         return device_ioctl(v5, request);
      case V5_GET_DEVICE_INFO:
      case V5_SUSPEND_RESUME:
      case V5_CANCEL_ENDPOINT:
         return device_ioctl(v5, request);
      default:
         break;
   }
   ios_ioctl_dump_unknown(request, device->kernel->memory, device->name, COMMON_LOG_IOS_USB,
         COMMON_LOG_LERROR);
   return ios_reply(IPC_SUCCESS);
}

/* The first vector has the device's ID and what is asked of it, and the last one the data */
static void make_transfer(usb_transfer_t *transfer, ios_kernel_t *kernel,
      const ios_ioctlv_request_t *request)
{
   const memory_manager_t *const memory = kernel->memory;
   const uint32_t in                    = request->in_vectors[0].address;
   const mem_buffer_t *data             = ios_any_vector(request, 1);

   memset(transfer, 0, sizeof(*transfer));
   transfer->kernel  = kernel;
   transfer->request = request->base;
   switch (request->request)
   {
      case V5_CONTROL:
         transfer->kind         = USB_CONTROL_TRANSFER;
         transfer->request_type = mem_read_u8(memory, in + 8);
         transfer->request_code = mem_read_u8(memory, in + 9);
         transfer->value        = mem_read_u16(memory, in + 10);
         transfer->index        = mem_read_u16(memory, in + 12);
         break;
      case V5_INTERRUPT:
         transfer->kind     = USB_INTERRUPT_TRANSFER;
         transfer->endpoint = mem_read_u8(memory, in + 14);
         break;
      case V5_BULK:
         transfer->kind     = USB_BULK_TRANSFER;
         transfer->endpoint = mem_read_u8(memory, in + 18);
         break;
      default:
         transfer->kind         = USB_ISOCHRONOUS_TRANSFER;
         transfer->num_packets  = mem_read_u8(memory, in + 16);
         transfer->endpoint     = mem_read_u8(memory, in + 17);
         transfer->packet_sizes = data->address;
         data                   = ios_any_vector(request, 2);
         break;
   }
   transfer->address = data->address;
   transfer->length  = request->request == V5_CONTROL ? (uint16_t)data->size : data->size;
}

static ios_reply_t v5_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   v5_device_t *const v5 = (v5_device_t*)device;
   uint32_t num_vectors  = 2;
   usb_transfer_t transfer;
   usb_device_t *found;
   const v5_slot_t *slot;

   switch (request->request)
   {
      case V5_ISOCHRONOUS:
         num_vectors = 4;
         break;
      case V5_BULK:
      case V5_CONTROL:
      case V5_INTERRUPT:
         break;
      default:
         num_vectors = 0;
         break;
   }
   if (!num_vectors
         || (v5->is_hid && request->request != V5_CONTROL && request->request != V5_INTERRUPT))
   {
      ios_ioctlv_dump_unknown(request, device->kernel->memory, device->name, COMMON_LOG_IOS_USB,
            COMMON_LOG_LERROR);
      return ios_reply(IPC_EINVAL);
   }
   if (request->num_in + request->num_io != num_vectors)
      return ios_reply(IPC_EINVAL);
   slot = find_slot(v5, request->in_vectors[0].address, &found);
   if (!slot)
      return ios_reply(IPC_EINVAL);
   if (request->request == V5_CONTROL)
      usb_device_attach(found);
   else
      usb_device_attach_interface(found, slot->interface_number);

   /* TODO: /dev/usb/hid seems to queue some by their length, which /dev/usb/ven does not */
   make_transfer(&transfer, device->kernel, request);
   if (v5->is_hid && transfer.kind == USB_INTERRUPT_TRANSFER)
   {
      /* Which way it goes is asked for in place of the endpoint */
      const bool is_out =
            mem_read_u32(device->kernel->memory, request->in_vectors[0].address + 8) != 0;
      transfer.endpoint = interrupt_endpoint(v5, slot, found, is_out);
   }
   return usb_host_submit(found, &transfer);
}

static void v5_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   v5_device_t *const v5 = (v5_device_t*)device;
   pointer_wrap_do_bool(p, &v5->has_changes);
   POINTER_WRAP_DO(p, v5->change_request);
   POINTER_WRAP_DO(p, v5->slots);
   usb_host_do_state(&v5->host, p);
}

static void v5_destroy(ios_device_t *device)
{
   v5_device_t *const v5 = (v5_device_t*)device;
   usb_host_deinit(&v5->host);
   free(v5);
}

static ios_device_t *v5_new(ios_kernel_t *kernel, const char *name, bool is_hid)
{
   static const ios_device_ops_t ops = {
      v5_destroy, v5_do_state, usb_host_open, NULL, NULL, NULL, NULL, v5_ioctl, v5_ioctlv,
      usb_host_update, true
   };
   static const usb_host_ops_t ven_ops = {
      NULL, v5_inserted, v5_removed, v5_changed, v5_loaded
   };
   static const usb_host_ops_t hid_ops = {
      hid_accepts, v5_inserted, v5_removed, v5_changed, v5_loaded
   };
   v5_device_t *const v5               = (v5_device_t*)calloc(1, sizeof(*v5));

   if (!v5)
      return NULL;
   usb_host_init(&v5->host, &ops, is_hid ? &hid_ops : &ven_ops, kernel, name);
   v5->is_hid      = is_hid;
   v5->has_changes = true;
   v5->next_number = 0x21;
   return &v5->host.base;
}

ios_device_t *ios_usb_ven_device_new(ios_kernel_t *kernel)
{
   return v5_new(kernel, "/dev/usb/ven", false);
}

ios_device_t *ios_hid_v5_device_new(ios_kernel_t *kernel)
{
   return v5_new(kernel, "/dev/usb/hid", true);
}
