/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/LibusbDevice.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <libusb.h>

#include "Common/CallGate.h"
#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/USB/UsbLibrary.h"

/* libusb's descriptors begin as those a title has, and are lent as them */
typedef char config_descriptor_check[offsetof(struct libusb_config_descriptor, MaxPower)
      == offsetof(usb_config_descriptor_t, max_power) ? 1 : -1];
typedef char interface_descriptor_check[offsetof(struct libusb_interface_descriptor, iInterface)
      == offsetof(usb_interface_descriptor_t, name) ? 1 : -1];
typedef char endpoint_descriptor_check[offsetof(struct libusb_endpoint_descriptor, bRefresh)
      == offsetof(usb_endpoint_descriptor_t, padding) ? 1 : -1];
typedef char device_descriptor_check[sizeof(struct libusb_device_descriptor)
      == sizeof(usb_device_descriptor_t) ? 1 : -1];

/* The one that is used when nothing else is asked for */
#define DEFAULT_CONFIG 0

/* How many transfers can be under way */
#define MAX_IN_FLIGHT 256

/* One of them, with its data. The emulation thread starts and cancels them, and they end on
 * libusb's thread, which takes them out of their slots. */
typedef struct in_flight
{
   struct passthrough *device;
   struct libusb_transfer *work;
   uint32_t slot;
   usb_transfer_t transfer;
   uint8_t data[1]; /* of the size of the transfer */
} in_flight_t;

typedef struct passthrough
{
   usb_device_t base;
   struct libusb_device *device;
   struct libusb_device_handle *handle; /* NULL until it is attached */
   /* One of each configuration, NULL where it could not be read */
   struct libusb_config_descriptor **configs;
   uint8_t num_configs;
   bool wants_instrument_input;

   retro_atomic_ptr_t in_flight[MAX_IN_FLIGHT];
   /* What ends waits until those being cancelled are */
   call_gate_t cancelling;
   uint8_t used_endpoints[256 / 8]; /* those there ever was a transfer for, a bit each */
} passthrough_t;

static void log_error(const passthrough_t *device, const char *what, int error)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "[%04x:%04x] Failed to %s: %s (%s)", (unsigned)device->base.descriptor.vid,
         (unsigned)device->base.descriptor.pid, what, usb_library_error_text(error),
         usb_library_error_name(error));
}

/* Descriptors */

static const struct libusb_config_descriptor *config_at(const usb_device_t *base, uint32_t config)
{
   const passthrough_t *const device = (const passthrough_t*)base;
   return config < device->num_configs ? device->configs[config] : NULL;
}

static const usb_config_descriptor_t *passthrough_config(const usb_device_t *base,
      uint32_t index)
{
   const passthrough_t *const device = (const passthrough_t*)base;
   uint32_t i;
   for (i = 0; i < device->num_configs; i++)
   {
      if (device->configs[i] && index-- == 0)
         return (const usb_config_descriptor_t*)device->configs[i];
   }
   return NULL;
}

static const usb_interface_descriptor_t *passthrough_interface(const usb_device_t *base,
      uint32_t config, uint32_t index)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, config);
   uint32_t i;
   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      const struct libusb_interface *const settings = &descriptor->interface[i];
      const uint32_t count                          = (uint32_t)settings->num_altsetting;
      if (index < count)
         return (const usb_interface_descriptor_t*)&settings->altsetting[index];
      index -= count;
   }
   return NULL;
}

static const usb_endpoint_descriptor_t *passthrough_endpoint(const usb_device_t *base,
      uint32_t config, uint8_t interface_number, uint8_t alt_setting, uint32_t index)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, config);
   const struct libusb_interface *settings;

   if (!descriptor || interface_number >= descriptor->bNumInterfaces)
      return NULL;
   settings = &descriptor->interface[interface_number];
   if (alt_setting >= settings->num_altsetting
         || index >= settings->altsetting[alt_setting].bNumEndpoints)
      return NULL;
   return (const usb_endpoint_descriptor_t*)&settings->altsetting[alt_setting].endpoint[index];
}

static uint8_t passthrough_num_alt_settings(const usb_device_t *base, uint8_t interface_number)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, DEFAULT_CONFIG);
   if (!descriptor || interface_number >= descriptor->bNumInterfaces)
      return 0;
   return (uint8_t)descriptor->interface[interface_number].num_altsetting;
}

/* The device */

static int claim_interface(const passthrough_t *device, int number)
{
   /* On macOS this fails without root or an entitlement. Those who have GCAdapterDriver have
    * nothing to detach. */
#ifndef __APPLE__
   const int error = libusb_detach_kernel_driver(device->handle, number);
   if (error < LIBUSB_SUCCESS && error != LIBUSB_ERROR_NOT_FOUND
         && error != LIBUSB_ERROR_NOT_SUPPORTED)
   {
      log_error(device, "detach the kernel driver", error);
      return error;
   }
#endif
   return libusb_claim_interface(device->handle, number);
}

static int claim_all(const passthrough_t *device, uint32_t config)
{
   const struct libusb_config_descriptor *const descriptor = config_at(&device->base, config);
   int error = LIBUSB_ERROR_NOT_FOUND;
   int i;

   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      error = claim_interface(device, i);
      if (error < LIBUSB_SUCCESS)
         break;
   }
   if (error < LIBUSB_SUCCESS)
      log_error(device, "claim all interfaces", error);
   return error;
}

/* The index of the configuration it is in, or how many there are when that is none of them */
static uint32_t current_config(const passthrough_t *device)
{
   uint32_t i = 0;
   int value;

   if (libusb_get_configuration(device->handle, &value) < LIBUSB_SUCCESS)
      return device->num_configs;
   while (i < device->num_configs
         && (!device->configs[i] || device->configs[i]->bConfigurationValue != value))
      i++;
   return i;
}

static void release_all(const passthrough_t *device)
{
   const struct libusb_config_descriptor *const descriptor =
         config_at(&device->base, current_config(device));
   int i;

   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      const int error = libusb_release_interface(device->handle, i);
      if (error >= LIBUSB_SUCCESS)
         continue;
      if (error != LIBUSB_ERROR_NO_DEVICE && error != LIBUSB_ERROR_NOT_FOUND)
         log_error(device, "release all interfaces", error);
      return;
   }
}

static bool passthrough_attach(usb_device_t *base)
{
   passthrough_t *const device = (passthrough_t*)base;

   if (!device->handle)
   {
      const int error = libusb_open(device->device, &device->handle);
      if (error != LIBUSB_SUCCESS)
      {
         log_error(device, "open", error);
         device->handle = NULL;
         return false;
      }
   }
   return claim_all(device, DEFAULT_CONFIG) >= LIBUSB_SUCCESS;
}

static int passthrough_set_alt_setting(usb_device_t *base, uint8_t alt_setting)
{
   const passthrough_t *const device = (const passthrough_t*)base;
   if (!base->is_attached)
      return LIBUSB_ERROR_NOT_FOUND;
   return libusb_set_interface_alt_setting(device->handle, base->interface_number, alt_setting);
}

/* Transfers */

static int passthrough_cancel(usb_device_t *base, uint8_t endpoint)
{
   passthrough_t *const device = (passthrough_t*)base;
   call_gate_frame_t frame;
   uint32_t i;

   if (!(device->used_endpoints[endpoint / 8] & 1 << endpoint % 8))
      return IPC_ENOENT;
   call_gate_enter(&device->cancelling, &frame);
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      const in_flight_t *const item =
            (const in_flight_t*)retro_atomic_load_acquire_ptr(&device->in_flight[i]);
      if (item && item->transfer.endpoint == endpoint)
         libusb_cancel_transfer(item->work);
   }
   call_gate_exit(&device->cancelling, &frame);
   return IPC_SUCCESS;
}

/* What the device sent goes to the title: the reply */
static int32_t finish_transfer(const in_flight_t *item)
{
   const struct libusb_transfer *const work = item->work;
   const usb_transfer_t *const transfer     = &item->transfer;
   uint32_t offset                          = 0;
   uint32_t i;

   switch (transfer->kind)
   {
      case USB_CONTROL_TRANSFER:
         if (transfer->request_type & USB_ENDPOINT_IN)
            usb_transfer_fill(transfer, item->data + LIBUSB_CONTROL_SETUP_SIZE,
                  (size_t)work->actual_length);
         /* All of it, with the setup packet */
         return work->length;
      case USB_ISOCHRONOUS_TRANSFER:
         for (i = 0; i < transfer->num_packets; i++)
         {
            const struct libusb_iso_packet_descriptor *const packet = &work->iso_packet_desc[i];
            if (transfer->endpoint & USB_ENDPOINT_IN)
               mem_copy_to_emu(transfer->kernel->memory, transfer->address + offset,
                     item->data + offset, packet->actual_length);
            offset += packet->length;
            usb_transfer_set_packet_size(transfer, i, (uint16_t)packet->actual_length);
         }
         /* Never how much it was, which is taken for an error */
         return IPC_SUCCESS;
      default:
         if (transfer->endpoint & USB_ENDPOINT_IN)
            usb_transfer_fill(transfer, item->data, (size_t)work->actual_length);
         return work->actual_length;
   }
}

/* On libusb's thread, which frees its part afterwards */
static void LIBUSB_CALL transfer_ended(struct libusb_transfer *work)
{
   in_flight_t *const item     = (in_flight_t*)work->user_data;
   passthrough_t *const device = item->device;
   int32_t result;

   retro_atomic_store_release_ptr(&device->in_flight[item->slot], NULL);
   call_gate_drain(&device->cancelling);

   if (work->status == LIBUSB_TRANSFER_COMPLETED)
   {
      result = finish_transfer(item);
   }
   else if (work->status == LIBUSB_TRANSFER_NO_DEVICE)
   {
      result = IPC_ENOENT;
   }
   else
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "[%04x:%04x] Transfer (endpoint %#04x) failed with status %d",
            (unsigned)device->base.descriptor.vid, (unsigned)device->base.descriptor.pid,
            (unsigned)work->endpoint, (int)work->status);
      result = work->status == LIBUSB_TRANSFER_STALL ? -7004 : -5;
   }
   usb_transfer_complete(&item->transfer, result);
   free(item);
}

/* In a free slot; false when there is none */
static bool enter_flight(passthrough_t *device, in_flight_t *item)
{
   uint32_t i;
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      if (retro_atomic_load_acquire_ptr(&device->in_flight[i]))
         continue;
      item->slot = i;
      retro_atomic_store_release_ptr(&device->in_flight[i], item);
      return true;
   }
   return false;
}

/* Whether the data has all that its packets are to have */
static bool has_packets(const usb_transfer_t *transfer)
{
   uint32_t size = 0;
   uint32_t i;
   for (i = 0; i < transfer->num_packets; i++)
      size += usb_transfer_packet_size(transfer, i);
   return size <= transfer->length;
}

static int start_transfer(passthrough_t *device, const usb_transfer_t *transfer)
{
   const bool is_control = transfer->kind == USB_CONTROL_TRANSFER;
   const size_t header   = is_control ? LIBUSB_CONTROL_SETUP_SIZE : 0;
   const size_t size     = header + transfer->length;
   in_flight_t *const item =
         (in_flight_t*)malloc(offsetof(in_flight_t, data) + (size ? size : 1));
   struct libusb_transfer *const work = libusb_alloc_transfer(transfer->num_packets);
   int error                          = LIBUSB_ERROR_NO_MEM;

   if (!has_packets(transfer))
   {
      error = LIBUSB_ERROR_INVALID_PARAM;
   }
   else if (item && work)
   {
      item->device     = device;
      item->work       = work;
      item->transfer   = *transfer;
      work->flags      = LIBUSB_TRANSFER_FREE_TRANSFER;
      work->dev_handle = device->handle;
      work->endpoint   = transfer->endpoint;
      work->buffer     = item->data;
      work->length     = (int)size;
      work->callback   = transfer_ended;
      work->user_data  = item;
      if (is_control)
      {
         work->type = LIBUSB_TRANSFER_TYPE_CONTROL;
         libusb_fill_control_setup(item->data, transfer->request_type, transfer->request_code,
               transfer->value, transfer->index, (uint16_t)transfer->length);
      }
      else if (transfer->kind == USB_ISOCHRONOUS_TRANSFER)
      {
         uint32_t i;
         work->type            = LIBUSB_TRANSFER_TYPE_ISOCHRONOUS;
         work->num_iso_packets = transfer->num_packets;
         for (i = 0; i < transfer->num_packets; i++)
            work->iso_packet_desc[i].length = usb_transfer_packet_size(transfer, i);
      }
      else
      {
         work->type = transfer->kind == USB_BULK_TRANSFER ? LIBUSB_TRANSFER_TYPE_BULK
                                                          : LIBUSB_TRANSFER_TYPE_INTERRUPT;
      }
      if (!((is_control ? transfer->request_type : transfer->endpoint) & USB_ENDPOINT_IN))
         mem_copy_from_emu(transfer->kernel->memory, item->data + header, transfer->address,
               transfer->length);
      device->used_endpoints[transfer->endpoint / 8] |= 1 << transfer->endpoint % 8;
      if (enter_flight(device, item))
      {
         error = libusb_submit_transfer(work);
         if (error == LIBUSB_SUCCESS)
            return error;
         retro_atomic_store_release_ptr(&device->in_flight[item->slot], NULL);
      }
   }
   free(item);
   libusb_free_transfer(work);
   return error;
}

/* The PS3 versions of Rock Band 3's keyboards and pro guitars send no keys, frets or strings until
 * they are told to, which that game does for the PS3 and not for the Wii, whose always send them */
static void enable_instrument_input(const passthrough_t *device)
{
   static const uint8_t data[40] = {
      0xe9, 0x00, 0x89, 0x1b, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x89, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xe9, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
   };
   uint8_t *const buffer = (uint8_t*)malloc(LIBUSB_CONTROL_SETUP_SIZE + sizeof(data));
   struct libusb_transfer *const work = libusb_alloc_transfer(0);

   if (buffer && work)
   {
      libusb_fill_control_setup(buffer, 0x21, 0x09, 0x0300, 0x00, sizeof(data));
      memcpy(buffer + LIBUSB_CONTROL_SETUP_SIZE, data, sizeof(data));
      libusb_fill_control_transfer(work, device->handle, buffer, NULL, NULL, 0);
      /* Its end frees both */
      work->flags = LIBUSB_TRANSFER_FREE_TRANSFER | LIBUSB_TRANSFER_FREE_BUFFER;
      if (libusb_submit_transfer(work) == LIBUSB_SUCCESS)
         return;
      work->flags = 0;
   }
   free(buffer);
   libusb_free_transfer(work);
}

static int set_configuration(const passthrough_t *device, const usb_transfer_t *transfer)
{
   int error;
   release_all(device);
   error = libusb_set_configuration(device->handle, transfer->value);
   /* Of the one before when it was refused */
   claim_all(device, current_config(device));
   if (error == LIBUSB_SUCCESS)
      usb_transfer_reply(transfer, (int32_t)transfer->length);
   return error;
}

static int passthrough_submit(usb_device_t *base, const usb_transfer_t *transfer)
{
   passthrough_t *const device = (passthrough_t*)base;
   int error;

   if (!base->is_attached)
      return LIBUSB_ERROR_NOT_FOUND;
   if (transfer->kind == USB_CONTROL_TRANSFER)
   {
      /* libusb is to know of these, so they do not go to the device as they are */
      switch (usb_transfer_request(transfer))
      {
         case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_INTERFACE, USB_SET_INTERFACE):
            base->interface_number = (uint8_t)transfer->index;
            error = passthrough_set_alt_setting(base, (uint8_t)transfer->value);
            if (error == LIBUSB_SUCCESS)
               usb_transfer_reply(transfer, (int32_t)transfer->length);
            return error;
         case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_DEVICE, USB_SET_CONFIGURATION):
            return set_configuration(device, transfer);
         default:
            break;
      }
   }
   error = start_transfer(device, transfer);
   /* Along with the one that sets the player's LEDs */
   if (device->wants_instrument_input && transfer->kind == USB_CONTROL_TRANSFER
         && transfer->request_type == 0x21 && transfer->request_code == 0x09
         && transfer->length == 8)
      enable_instrument_input(device);
   return error;
}

static void passthrough_destroy(usb_device_t *base)
{
   passthrough_t *const device = (passthrough_t*)base;
   uint8_t i;

   if (device->handle)
   {
      release_all(device);
      /* What is still in flight does not end, and the host's system may go on with its data, so
       * that is left to it */
      libusb_close(device->handle);
   }
   libusb_unref_device(device->device);
   for (i = 0; i < device->num_configs; i++)
   {
      if (device->configs[i])
         libusb_free_config_descriptor(device->configs[i]);
   }
   free(device->configs);
   free(device);
}

/* Rock Band's instruments for the PS3 are nearly those for the Wii but for their models, so with
 * those the Wii's games have them. The microphones are the same ones. */
static void disguise(passthrough_t *device)
{
   static const struct
   {
      uint16_t pid;
      uint16_t wii_pid;
      bool wants_input;
   } models[] = {
      /* The PS3 has one model of guitar and of drums for Rock Band 1 and 2. They pass for the
       * second game's, which do more: calibrate the latency and have cymbals. */
      { 0x0200, 0x3010, false }, /* guitar */
      { 0x0210, 0x3110, false }, /* drums */
      { 0x0218, 0x3138, false }, /* MIDI Pro Adapter with drums, as all of these Rock Band 3's */
      { 0x2330, 0x3330, true },  /* keyboard */
      { 0x2338, 0x3338, true },  /* MIDI Pro Adapter with a keyboard */
      { 0x2430, 0x3430, true },  /* Mustang pro guitar */
      { 0x2438, 0x3438, true },  /* MIDI Pro Adapter with it */
      { 0x2530, 0x3530, true },  /* Squier pro guitar, which was never made */
      { 0x2538, 0x3538, true }   /* MIDI Pro Adapter with it */
   };
   usb_device_descriptor_t *const descriptor = &device->base.descriptor;
   size_t i;

   if (descriptor->vid != 0x12ba)
      return;
   for (i = 0; i < sizeof(models) / sizeof(models[0]); i++)
   {
      if (descriptor->pid != models[i].pid)
         continue;
      descriptor->vid                = 0x1bad;
      descriptor->pid                = models[i].wii_pid;
      device->wants_instrument_input = models[i].wants_input;
      return;
   }
}

usb_device_t *passthrough_device_new(struct libusb_device *source, uint64_t id)
{
   static const usb_device_ops_t ops = {
      passthrough_destroy, passthrough_config, passthrough_interface, passthrough_endpoint,
      passthrough_num_alt_settings, passthrough_attach, passthrough_set_alt_setting,
      passthrough_cancel, passthrough_submit, usb_library_error_name
   };
   passthrough_t *const device = (passthrough_t*)calloc(1, sizeof(*device));
   struct libusb_device_descriptor descriptor;
   uint8_t i;

   if (!device)
      return NULL;
   usb_device_init(&device->base, &ops, NULL, id);
   libusb_get_device_descriptor(source, &descriptor);
   memcpy(&device->base.descriptor, &descriptor, sizeof(descriptor));
   device->device  = libusb_ref_device(source);
   device->configs = (struct libusb_config_descriptor**)calloc(
         descriptor.bNumConfigurations + 1u, sizeof(device->configs[0]));
   device->num_configs = device->configs ? descriptor.bNumConfigurations : 0;
   for (i = 0; i < device->num_configs; i++)
   {
      const int error = libusb_get_config_descriptor(source, i, &device->configs[i]);
      if (error == LIBUSB_SUCCESS)
         continue;
      log_error(device, "read a configuration", error);
      device->configs[i] = NULL;
   }
   if (config_get_bool(&MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII))
      disguise(device);
   return &device->base;
}
