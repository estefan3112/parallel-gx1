/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Bluetooth/BluetoothAdapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libusb.h>

#include <queues/mpsc_stack.h>
#include <queues/retro_deque.h>
#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/USB/Bluetooth/RealtekFirmware.h"
#include "Core/IOS/USB/Bluetooth/hci.h"
#include "Core/IOS/USB/UsbLibrary.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define INTERFACE_NUMBER 0

/* What an input transfer holds at most */
#define INPUT_SIZE 1024
/* What each input ring holds: what comes in while it is full is dropped */
#define INPUT_RING_SIZE (64 * 1024)
/* A packet in a ring is behind its size */
typedef uint16_t packet_size_t;

/* After this much emulated time without an answer a command is given up */
#define COMMAND_TIMEOUT_MS 1000

/* A command that was sent and not answered yet */
typedef struct sent_command
{
   uint64_t ticks; /* when it was sent, in emulated time */
   uint16_t opcode;
} sent_command_t;

RETRO_DEQUE_DEFINE(sent_commands, sent_command_t);
RETRO_DEQUE_DEFINE(waiting_transfers, struct libusb_transfer*);

/* In front of the data of each transfer, in one block with it. Any thread puts a transfer that is
 * done on the list of those to be freed. */
typedef struct transfer_node
{
   mpsc_stack_node_t done; /* first */
   struct libusb_transfer *transfer;
   struct transfer_node *prev;
   struct transfer_node *next;
} transfer_node_t;

#define NODE_SIZE ((sizeof(transfer_node_t) + 15) & ~(size_t)15)

/* The packets of one kind, from libusb's thread */
typedef struct input_queue
{
   retro_spsc_t ring;
   size_t lent; /* bytes of the ring that are lent */
   /* For a packet that is split at the end of a ring without a mirror */
   uint8_t split[sizeof(packet_size_t) + INPUT_SIZE];
} input_queue_t;

struct bluetooth_adapter
{
   core_system_t *system;
   usb_library_t library;
   struct libusb_device_handle *handle; /* NULL when there is none to be used */
   uint16_t vid;
   uint16_t pid;

   input_queue_t events;
   input_queue_t packets;
   /* The input transfers go on as long as this is set */
   retro_atomic_int_t is_reading;
   /* Set when one of them does not, as when the adapter is gone */
   retro_atomic_int_t has_failed;

   /* All there are, which the user of the adapter alone links and frees */
   transfer_node_t *transfers;
   mpsc_stack_t done;
   /* Told of when one is done and when something came in */
   retro_eventcount_t change;

   /* How many commands the controller takes now. Those it does not take wait. */
   uint8_t num_commands;
   waiting_transfers_t waiting;
   sent_commands_t sent;

   /* On libusb's thread: that it was already told of */
   bool told_of_error;
   bool told_of_full_queue;
};

static void log_error(const char *what, int error)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__, "%s: %s (%d: %s)",
         what, usb_library_error_text(error), error, usb_library_error_name(error));
}

bool bluetooth_adapter_is_wii(const bluetooth_adapter_t *adapter)
{
   return adapter->vid == 0x57e && adapter->pid == 0x305;
}

/* ---- The transfers */

/* One with room for size bytes; NULL when out of memory */
static struct libusb_transfer *new_transfer(bluetooth_adapter_t *adapter, size_t size)
{
   transfer_node_t *const node            = (transfer_node_t*)malloc(NODE_SIZE + size);
   struct libusb_transfer *const transfer = node ? libusb_alloc_transfer(0) : NULL;

   if (!transfer)
   {
      free(node);
      return NULL;
   }
   node->transfer = transfer;
   node->prev     = NULL;
   node->next     = adapter->transfers;
   if (node->next)
      node->next->prev = node;
   adapter->transfers = node;
   transfer->buffer   = (uint8_t*)node + NODE_SIZE;
   return transfer;
}

static void free_transfer(bluetooth_adapter_t *adapter, transfer_node_t *node)
{
   if (node->prev)
      node->prev->next = node->next;
   else
      adapter->transfers = node->next;
   if (node->next)
      node->next->prev = node->prev;
   libusb_free_transfer(node->transfer);
   free(node);
}

/* From any thread */
static void transfer_is_done(bluetooth_adapter_t *adapter, struct libusb_transfer *transfer)
{
   transfer_node_t *const node = (transfer_node_t*)(transfer->buffer - NODE_SIZE);
   mpsc_stack_push(&adapter->done, &node->done);
   retro_eventcount_notify(&adapter->change);
}

static void free_done_transfers(bluetooth_adapter_t *adapter)
{
   mpsc_stack_node_t *node = mpsc_stack_drain(&adapter->done);
   while (node)
   {
      mpsc_stack_node_t *const next = node->next;
      free_transfer(adapter, (transfer_node_t*)node);
      node = next;
   }
}

/* On one that fails there is no callback */
static void submit(bluetooth_adapter_t *adapter, struct libusb_transfer *transfer)
{
   const int error = libusb_submit_transfer(transfer);
   if (error == LIBUSB_SUCCESS)
      return;
   log_error("libusb_submit_transfer", error);
   transfer_is_done(adapter, transfer);
}

/* libusb's thread */
static void check_status(bluetooth_adapter_t *adapter, const struct libusb_transfer *transfer)
{
   if (transfer->status == LIBUSB_TRANSFER_COMPLETED
         || transfer->status == LIBUSB_TRANSFER_CANCELLED)
   {
      adapter->told_of_error = false;
      return;
   }
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "A transfer to the Bluetooth adapter failed with status %d", (int)transfer->status);
   if (!adapter->told_of_error)
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Failed to send a command to the Bluetooth adapter. "
            "It may not be compatible with passthrough mode.");
   adapter->told_of_error = true;
}

/* libusb's thread */
static void LIBUSB_CALL output_is_done(struct libusb_transfer *transfer)
{
   bluetooth_adapter_t *const adapter = (bluetooth_adapter_t*)transfer->user_data;
   check_status(adapter, transfer);
   transfer_is_done(adapter, transfer);
}

/* libusb's thread */
static void LIBUSB_CALL input_is_done(struct libusb_transfer *transfer)
{
   bluetooth_adapter_t *const adapter = (bluetooth_adapter_t*)transfer->user_data;

   if (transfer->status == LIBUSB_TRANSFER_COMPLETED && transfer->actual_length > 0)
   {
      const bool is_event      = transfer->endpoint == BLUETOOTH_EVENTS_IN;
      const packet_size_t size = (packet_size_t)transfer->actual_length;
      if (retro_spsc_write_pair(is_event ? &adapter->events.ring : &adapter->packets.ring, &size,
               sizeof(size), transfer->buffer, size))
         adapter->told_of_full_queue = false;
      else if (!adapter->told_of_full_queue)
      {
         /* as when the emulation is paused */
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "%s queue is too long. Packets will be dropped.", is_event ? "HCI" : "ACL");
         adapter->told_of_full_queue = true;
      }
   }
   check_status(adapter, transfer);

   if (retro_atomic_load_acquire_int(&adapter->is_reading))
   {
      const int error = libusb_submit_transfer(transfer);
      if (error == LIBUSB_SUCCESS)
      {
         /* The flag is cleared before the transfers are cancelled. When that was since it was
          * looked at, this one may have come too late to be. */
         retro_atomic_thread_fence_seq_cst();
         if (!retro_atomic_load_acquire_int(&adapter->is_reading))
            libusb_cancel_transfer(transfer);
         retro_eventcount_notify(&adapter->change);
         return;
      }
      log_error("libusb_submit_transfer", error);
   }

   retro_atomic_store_release_int(&adapter->has_failed, 1);
   transfer_is_done(adapter, transfer);
}

static bool start_input(bluetooth_adapter_t *adapter)
{
   struct libusb_transfer *const events  = new_transfer(adapter, INPUT_SIZE);
   struct libusb_transfer *const packets = new_transfer(adapter, INPUT_SIZE);

   if (events)
   {
      libusb_fill_interrupt_transfer(events, adapter->handle, BLUETOOTH_EVENTS_IN,
            events->buffer, INPUT_SIZE, input_is_done, adapter, 0);
      submit(adapter, events);
   }
   if (packets)
   {
      libusb_fill_bulk_transfer(packets, adapter->handle, BLUETOOTH_PACKETS_IN, packets->buffer,
            INPUT_SIZE, input_is_done, adapter, 0);
      submit(adapter, packets);
   }
   return events && packets;
}

/* ---- The commands. The controller says how many it takes at a time, and each is answered by one
 * of two events. */

static bool can_send(const bluetooth_adapter_t *adapter)
{
   return adapter->num_commands > sent_commands_count(&adapter->sent);
}

static void send_now(bluetooth_adapter_t *adapter, struct libusb_transfer *transfer)
{
   sent_command_t command;
   hci_cmd_hdr_t header;

   memcpy(&header, libusb_control_transfer_get_data(transfer), sizeof(header));
   command.opcode = header.opcode;
   command.ticks  = ct_ticks(core_system_timing(adapter->system));
   sent_commands_push_back_growing(&adapter->sent, &command);
   adapter->num_commands--;
   submit(adapter, transfer);
}

/* A control transfer with size bytes of data for the caller to write; NULL when it is dropped */
static struct libusb_transfer *new_control(bluetooth_adapter_t *adapter, uint8_t type,
      uint8_t request, uint16_t value, uint16_t index, size_t size)
{
   struct libusb_transfer *const transfer = !adapter->handle || size < sizeof(hci_cmd_hdr_t) ?
         NULL : new_transfer(adapter, LIBUSB_CONTROL_SETUP_SIZE + size);
   if (transfer)
   {
      libusb_fill_control_setup(transfer->buffer, type, request, value, index, (uint16_t)size);
      libusb_fill_control_transfer(transfer, adapter->handle, transfer->buffer, output_is_done,
            adapter, 0);
   }
   return transfer;
}

static void send_or_wait(bluetooth_adapter_t *adapter, struct libusb_transfer *transfer)
{
   if (can_send(adapter))
      send_now(adapter, transfer);
   else if (!waiting_transfers_push_back_growing(&adapter->waiting, &transfer))
      free_transfer(adapter, (transfer_node_t*)(transfer->buffer - NODE_SIZE));
}

void bluetooth_adapter_send_control(bluetooth_adapter_t *adapter, uint8_t type, uint8_t request,
      uint16_t value, uint16_t index, const void *data, size_t size)
{
   struct libusb_transfer *const transfer = new_control(adapter, type, request, value, index,
         size);
   if (transfer)
   {
      memcpy(libusb_control_transfer_get_data(transfer), data, size);
      send_or_wait(adapter, transfer);
   }
}

void bluetooth_adapter_send_command(bluetooth_adapter_t *adapter, uint16_t opcode,
      const void *params, size_t size)
{
   struct libusb_transfer *const transfer = new_control(adapter, (uint8_t)LIBUSB_ENDPOINT_OUT
         | (uint8_t)LIBUSB_REQUEST_TYPE_CLASS | (uint8_t)LIBUSB_RECIPIENT_DEVICE, 0, 0, 0,
         sizeof(hci_cmd_hdr_t) + size);
   if (transfer)
   {
      uint8_t *const data = libusb_control_transfer_get_data(transfer);
      hci_cmd_hdr_t header;
      header.opcode = opcode;
      header.length = (uint8_t)size;
      memcpy(data, &header, sizeof(header));
      if (size)
         memcpy(data + sizeof(header), params, size);
      send_or_wait(adapter, transfer);
   }
}

void bluetooth_adapter_send_packet(bluetooth_adapter_t *adapter, uint8_t endpoint,
      const void *data, size_t size)
{
   struct libusb_transfer *const transfer = adapter->handle ? new_transfer(adapter, size) : NULL;
   if (transfer)
   {
      libusb_fill_bulk_transfer(transfer, adapter->handle, endpoint, transfer->buffer, (int)size,
            output_is_done, adapter, 0);
      memcpy(transfer->buffer, data, size);
      submit(adapter, transfer);
   }
}

/* The event answers a command, or has nothing to do with them */
static void take_answer(bluetooth_adapter_t *adapter, const uint8_t *event, size_t size)
{
   const size_t count = sent_commands_count(&adapter->sent);
   uint8_t num_commands;
   uint16_t opcode;
   size_t i;

   if (event[0] == HCI_EVENT_COMMAND_COMPL)
   {
      hci_command_compl_ep complete;
      if (size < sizeof(hci_event_hdr_t) + sizeof(complete))
         return;
      memcpy(&complete, event + sizeof(hci_event_hdr_t), sizeof(complete));
      num_commands = complete.num_cmd_pkts;
      opcode       = complete.opcode;
   }
   else if (event[0] == HCI_EVENT_COMMAND_STATUS)
   {
      hci_command_status_ep status;
      if (size < sizeof(hci_event_hdr_t) + sizeof(status))
         return;
      memcpy(&status, event + sizeof(hci_event_hdr_t), sizeof(status));
      num_commands = status.num_cmd_pkts;
      opcode       = status.opcode;
   }
   else
      return;

   for (i = 0; i < count && sent_commands_at(&adapter->sent, i)->opcode != opcode; i++)
   {
   }
   if (i < count)
      sent_commands_erase(&adapter->sent, i);
   else if (opcode)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Unexpected opcode acknowledgement: 0x%04x", (unsigned)opcode);
   adapter->num_commands = num_commands;
}

/* Gives up commands without an answer, sends those that waited, and frees what is done. Emulated
 * time stands still in bluetooth_adapter_run_command, which waits for the answer itself. */
static void update(bluetooth_adapter_t *adapter)
{
   const uint64_t now     = ct_ticks(core_system_timing(adapter->system));
   const uint64_t timeout = (uint64_t)st_ticks_per_second(core_system_timers(adapter->system))
         * COMMAND_TIMEOUT_MS / 1000;

   while (!sent_commands_empty(&adapter->sent)
         && now - sent_commands_front(&adapter->sent)->ticks > timeout)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "HCI command 0x%04x timed out.",
            (unsigned)sent_commands_front(&adapter->sent)->opcode);
      sent_commands_pop_front(&adapter->sent);
   }
   if (sent_commands_empty(&adapter->sent))
      adapter->num_commands = 1;

   if (!waiting_transfers_empty(&adapter->waiting) && can_send(adapter))
   {
      struct libusb_transfer *const transfer = *waiting_transfers_front(&adapter->waiting);
      waiting_transfers_pop_front(&adapter->waiting);
      send_now(adapter, transfer);
   }

   free_done_transfers(adapter);
}

/* ---- What comes in */

static packet_size_t next_size(const input_queue_t *queue)
{
   packet_size_t size;
   if (retro_spsc_read_avail(&queue->ring) < sizeof(size))
      return 0;
   retro_spsc_peek(&queue->ring, &size, sizeof(size));
   return size;
}

static uint8_t *lend_next(input_queue_t *queue, size_t *size)
{
   const void *data;

   *size = next_size(queue);
   if (!*size)
      return NULL;
   queue->lent = sizeof(packet_size_t) + *size;
   if (retro_spsc_read_begin(&queue->ring, &data) >= queue->lent)
      return (uint8_t*)data + sizeof(packet_size_t);
   retro_spsc_peek(&queue->ring, queue->split, queue->lent);
   return queue->split + sizeof(packet_size_t);
}

static void release_lent(input_queue_t *queue)
{
   retro_spsc_skip(&queue->ring, queue->lent);
   queue->lent = 0;
}

uint8_t *bluetooth_adapter_lend_event(bluetooth_adapter_t *adapter, size_t *size)
{
   uint8_t *const event = lend_next(&adapter->events, size);
   if (event)
      take_answer(adapter, event, *size);
   update(adapter);
   return event;
}

void bluetooth_adapter_release_event(bluetooth_adapter_t *adapter)
{
   release_lent(&adapter->events);
}

const uint8_t *bluetooth_adapter_lend_packet(bluetooth_adapter_t *adapter, size_t *size)
{
   return lend_next(&adapter->packets, size);
}

void bluetooth_adapter_release_packet(bluetooth_adapter_t *adapter)
{
   release_lent(&adapter->packets);
}

/* Until an event comes in or none can any more, when it returns false */
static bool wait_for_event(bluetooth_adapter_t *adapter)
{
   for (;;)
   {
      const int key = retro_eventcount_prepare_wait(&adapter->change);
      if (next_size(&adapter->events))
      {
         retro_eventcount_cancel_wait(&adapter->change);
         return true;
      }
      if (retro_atomic_load_acquire_int(&adapter->has_failed))
      {
         retro_eventcount_cancel_wait(&adapter->change);
         return next_size(&adapter->events) != 0;
      }
      retro_eventcount_commit_wait(&adapter->change, key);
   }
}

bool bluetooth_adapter_run_command(bluetooth_adapter_t *adapter, uint16_t opcode,
      const void *params, size_t size, void *result, size_t result_size)
{
   const size_t before = sizeof(hci_event_hdr_t) + sizeof(hci_command_compl_ep);

   bluetooth_adapter_send_command(adapter, opcode, params, size);
   while (!sent_commands_empty(&adapter->sent) || !waiting_transfers_empty(&adapter->waiting))
   {
      const uint8_t *event;
      size_t event_size;
      bool is_answer = false;
      bool is_whole  = false;

      if (!wait_for_event(adapter))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Bluetooth adapter stopped answering HCI commands.");
         return false;
      }
      event = bluetooth_adapter_lend_event(adapter, &event_size);
      if (event[0] == HCI_EVENT_COMMAND_COMPL && event_size >= before)
      {
         hci_command_compl_ep complete;
         memcpy(&complete, event + sizeof(hci_event_hdr_t), sizeof(complete));
         is_answer = complete.opcode == opcode;
         is_whole  = event_size >= before + result_size;
         if (is_answer && is_whole)
            memcpy(result, event + before, result_size);
      }
      bluetooth_adapter_release_event(adapter);
      if (is_answer)
      {
         if (!is_whole)
            common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
                  "The result of HCI command 0x%04x is too short", (unsigned)opcode);
         return is_whole;
      }
   }
   return false;
}

/* ---- Which one it is */

static bool is_bluetooth(const struct libusb_device_descriptor *descriptor, int vid, int pid)
{
   /* some do not say so, for which there are the settings */
   if (vid != -1 && pid != -1)
      return descriptor->idVendor == vid && descriptor->idProduct == pid;
   return (descriptor->bDeviceClass == LIBUSB_CLASS_WIRELESS && descriptor->bDeviceSubClass == 1
         && descriptor->bDeviceProtocol == 1)
      || realtek_is_known_adapter(descriptor->idVendor, descriptor->idProduct);
}

/* With what went wrong in text when it does not */
static bool open_device(bluetooth_adapter_t *adapter, struct libusb_device *device, char *text,
      size_t text_size)
{
   const char *what = "open it";
   int error        = libusb_open(device, &adapter->handle);

   if (error != LIBUSB_SUCCESS)
      adapter->handle = NULL;
#ifndef __FreeBSD__
   /* which there always fails for a regular user
    * (https://lists.freebsd.org/pipermail/freebsd-usb/2016-March/014161.html) */
   if (error == LIBUSB_SUCCESS
         && libusb_set_auto_detach_kernel_driver(adapter->handle, 1) != LIBUSB_SUCCESS)
   {
      what  = "detach the kernel driver";
      error = libusb_detach_kernel_driver(adapter->handle, INTERFACE_NUMBER);
      if (error == LIBUSB_ERROR_NOT_FOUND || error == LIBUSB_ERROR_NOT_SUPPORTED)
         error = LIBUSB_SUCCESS;
   }
#endif
   if (error == LIBUSB_SUCCESS)
   {
      what  = "claim its interface";
      error = libusb_claim_interface(adapter->handle, INTERFACE_NUMBER);
   }
   if (error == LIBUSB_SUCCESS)
      return true;

   snprintf(text, text_size, "\nThe following error occurred when Dolphin tried to use an "
         "adapter:\nFailed to %s: %s (%d: %s)", what, usb_library_error_text(error), error,
         usb_library_error_name(error));
   if (adapter->handle)
      libusb_close(adapter->handle);
   adapter->handle = NULL;
   return false;
}

static void log_device(const bluetooth_adapter_t *adapter,
      const struct libusb_device_descriptor *descriptor)
{
   char manufacturer[USB_LIBRARY_STRING_SIZE] = "?";
   char product[USB_LIBRARY_STRING_SIZE]      = "?";
   char serial_number[USB_LIBRARY_STRING_SIZE] = "?";

   usb_library_get_string(adapter->handle, descriptor->iManufacturer, manufacturer,
         sizeof(manufacturer));
   usb_library_get_string(adapter->handle, descriptor->iProduct, product, sizeof(product));
   usb_library_get_string(adapter->handle, descriptor->iSerialNumber, serial_number,
         sizeof(serial_number));
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Using device %04x:%04x (rev %x) for Bluetooth: %s %s %s",
         (unsigned)descriptor->idVendor, (unsigned)descriptor->idProduct,
         (unsigned)descriptor->bcdDevice, manufacturer, product, serial_number);
}

static void find_device(bluetooth_adapter_t *adapter)
{
   const int vid                  = config_get_int(&MAIN_BLUETOOTH_PASSTHROUGH_VID);
   const int pid                  = config_get_int(&MAIN_BLUETOOTH_PASSTHROUGH_PID);
   struct libusb_device **devices = NULL;
   char text[512]                 = "";
   ssize_t count, i;

   if (!usb_library_open(&adapter->library))
      return;
   count = libusb_get_device_list(adapter->library.context, &devices);
   if (count < 0)
      snprintf(text, sizeof(text), "\nThe devices could not be listed: %s",
            usb_library_error_text((int)count));
   for (i = 0; i < count && !adapter->handle; i++)
   {
      struct libusb_device_descriptor descriptor;
      if (libusb_get_device_descriptor(devices[i], &descriptor) == LIBUSB_SUCCESS
            && is_bluetooth(&descriptor, vid, pid)
            && open_device(adapter, devices[i], text, sizeof(text)))
      {
         adapter->vid = descriptor.idVendor;
         adapter->pid = descriptor.idProduct;
         log_device(adapter, &descriptor);
      }
   }
   if (devices)
      libusb_free_device_list(devices, 1);
   if (adapter->handle)
      return;

   common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Could not find any usable Bluetooth USB adapter for Bluetooth Passthrough.%s\n\n"
         "The emulated console will now stop.", text);
   libretro_request_shutdown();
}

bluetooth_adapter_t *bluetooth_adapter_open(core_system_t *system)
{
   bluetooth_adapter_t *const adapter = (bluetooth_adapter_t*)calloc(1, sizeof(*adapter));

   if (!adapter)
      return NULL;
   adapter->system       = system;
   adapter->num_commands = 1;
   retro_atomic_int_init(&adapter->is_reading, 1);
   retro_atomic_int_init(&adapter->has_failed, 0);
   mpsc_stack_init(&adapter->done);
   retro_eventcount_init(&adapter->change);
   if (!retro_spsc_init_mirrored(&adapter->events.ring, INPUT_RING_SIZE)
         || !retro_spsc_init_mirrored(&adapter->packets.ring, INPUT_RING_SIZE)
         || !waiting_transfers_init(&adapter->waiting, 16)
         || !sent_commands_init(&adapter->sent, 16))
   {
      bluetooth_adapter_close(adapter);
      return NULL;
   }

   find_device(adapter);
   if (!adapter->handle)
      return adapter;
   if (!start_input(adapter))
   {
      bluetooth_adapter_close(adapter);
      return NULL;
   }
   if (realtek_is_adapter(adapter->vid, adapter->pid) && !realtek_load_firmware(adapter))
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Failed to initialize Realtek Bluetooth device.\n\n"
            "Bluetooth passthrough will probably not work.");
   return adapter;
}

/* Frees those that never were sent, and cancels all others until each had its callback. One that an
 * input callback submits again after it was cancelled is cancelled once more. */
static void end_transfers(bluetooth_adapter_t *adapter)
{
   while (!waiting_transfers_empty(&adapter->waiting))
   {
      struct libusb_transfer *const transfer = *waiting_transfers_front(&adapter->waiting);
      waiting_transfers_pop_front(&adapter->waiting);
      free_transfer(adapter, (transfer_node_t*)(transfer->buffer - NODE_SIZE));
   }

   retro_atomic_exchange_int(&adapter->is_reading, 0);
   retro_atomic_thread_fence_seq_cst();
   while (adapter->transfers)
   {
      transfer_node_t *node;
      int key;
      for (node = adapter->transfers; node; node = node->next)
         libusb_cancel_transfer(node->transfer);
      key = retro_eventcount_prepare_wait(&adapter->change);
      if (mpsc_stack_empty(&adapter->done))
         retro_eventcount_commit_wait(&adapter->change, key);
      else
         retro_eventcount_cancel_wait(&adapter->change);
      free_done_transfers(adapter);
   }
}

void bluetooth_adapter_close(bluetooth_adapter_t *adapter)
{
   if (!adapter)
      return;
   if (adapter->handle)
   {
      int error;
      end_transfers(adapter);
      error = libusb_release_interface(adapter->handle, INTERFACE_NUMBER);
      if (error != LIBUSB_SUCCESS)
         log_error("libusb_release_interface", error);
      libusb_close(adapter->handle);
   }
   /* joins libusb's thread, which may still be in the end of a callback */
   usb_library_close(&adapter->library);
   retro_spsc_free(&adapter->events.ring);
   retro_spsc_free(&adapter->packets.ring);
   waiting_transfers_free(&adapter->waiting);
   sent_commands_free(&adapter->sent);
   retro_eventcount_free(&adapter->change);
   free(adapter);
}
