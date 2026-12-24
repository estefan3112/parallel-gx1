/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbScan.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __LIBUSB__
#include <libusb.h>
#endif

#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/Thread.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/USB/Emulated/InfinityDevice.h"
#include "Core/IOS/USB/Emulated/LogitechMicDevice.h"
#include "Core/IOS/USB/Emulated/SkylanderDevice.h"
#include "Core/IOS/USB/Emulated/WiiSpeakDevice.h"
#ifdef __LIBUSB__
#include "Core/IOS/USB/LibusbDevice.h"
#endif

/* The bus the emulated devices are on */
#define EMULATED_BUS 9

typedef struct found_list
{
   quiesce_node_t node; /* the first, for free_list */
   usb_device_list_t list;
} found_list_t;

/* A device that is there and how it is made, for when it was not there before */
typedef struct candidate
{
   uint64_t id;
   usb_device_t *(*make)(uint64_t id);
   struct libusb_device *device; /* what it is made of in place of that */
} candidate_t;

typedef struct candidates
{
   uint32_t count;
   candidate_t items[USB_MAX_DEVICES];
} candidates_t;

static void free_list(quiesce_node_t *node)
{
   found_list_t *const found = (found_list_t*)node;
   usb_device_list_clear(&found->list);
   free(found);
}

void usb_scan_init(usb_scan_t *scan)
{
   memset(scan, 0, sizeof(*scan));
   common_flag_init(&scan->is_running, false);
   common_waitable_flag_init(&scan->is_done_once);
   retro_atomic_int_init(&scan->generation, 0);
   quiesce_init(&scan->readers);
}

void usb_scan_deinit(usb_scan_t *scan)
{
   quiesce_deinit(&scan->readers);
   common_waitable_flag_free(&scan->is_done_once);
}

int usb_scan_generation(usb_scan_t *scan)
{
   return retro_atomic_load_acquire_int(&scan->generation);
}

const usb_device_list_t *usb_scan_lend(usb_scan_t *scan)
{
   const found_list_t *found;
   quiesce_enter(&scan->readers);
   found = (const found_list_t*)retro_atomic_load_acquire_ptr(&scan->found);
   return found ? &found->list : NULL;
}

void usb_scan_return(usb_scan_t *scan)
{
   quiesce_exit(&scan->readers);
}

/* The thread */

/* Takes the list, NULL for none */
static void publish(usb_scan_t *scan, found_list_t *found)
{
   found_list_t *const old = (found_list_t*)retro_atomic_exchange_ptr(&scan->found, found);
   retro_atomic_fetch_add_int(&scan->generation, 1);
   if (old)
      quiesce_retire(&scan->readers, &old->node, free_list);
}

/* In the order of their IDs, in place of one with the same */
static void add_candidate(candidates_t *candidates, const candidate_t *item)
{
   candidate_t *const items = candidates->items;
   uint32_t i               = candidates->count;

   while (i > 0 && items[i - 1].id >= item->id)
      i--;
   if (i < candidates->count && items[i].id == item->id)
   {
      items[i] = *item;
      return;
   }
   if (candidates->count == USB_MAX_DEVICES)
      return;
   memmove(&items[i + 1], &items[i], (candidates->count - i) * sizeof(items[0]));
   items[i] = *item;
   candidates->count++;
}

static void add_emulated(candidates_t *candidates, const usb_descriptors_t *tables,
      uint8_t address, usb_device_t *(*make)(uint64_t id))
{
   candidate_t item;
   item.id     = usb_device_make_id(tables->device.vid, tables->device.pid, EMULATED_BUS, address);
   item.make   = make;
   item.device = NULL;
   add_candidate(candidates, &item);
}

static void find_emulated(candidates_t *candidates)
{
   uint8_t i;

   if (config_get_bool(&MAIN_EMULATE_SKYLANDER_PORTAL))
      add_emulated(candidates, &skylander_device_tables, 1, skylander_device_new);
   if (config_get_bool(&MAIN_EMULATE_INFINITY_BASE))
      add_emulated(candidates, &infinity_device_tables, 1, infinity_device_new);
   if (config_get_bool(&MAIN_EMULATE_WII_SPEAK))
      add_emulated(candidates, &wii_speak_device_tables, 1, wii_speak_device_new);
   for (i = 0; i < EMULATED_LOGITECH_MIC_COUNT; i++)
   {
      if (config_get_bool(&MAIN_EMULATE_LOGITECH_MIC[i]))
         add_emulated(candidates, &logitech_mic_device_tables, (uint8_t)(i + 1),
               logitech_mic_device_new);
   }
}

#ifdef __LIBUSB__
/* Santroller devices emulate instruments for several consoles, and tell which one they are on by
 * how it talks to them. Here that is the host's system, so this one is told it is a Wii. */
static void wake_santroller(libusb_device *device)
{
   libusb_device_handle *handle;

   if (libusb_open(device, &handle) != LIBUSB_SUCCESS)
      return;
#ifdef __linux__
   libusb_set_auto_detach_kernel_driver(handle, true);
   libusb_claim_interface(handle, 2);
#endif
   libusb_control_transfer(handle,
         LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_RECIPIENT_INTERFACE, 0x01, 0x03f2,
         2, NULL, 0x11, 5000);
   libusb_close(handle);
}

/* Those of the host the settings have. The devices are libusb's list's, which is returned, NULL
 * for none. */
static libusb_device **find_passed_through(usb_scan_t *scan, candidates_t *candidates)
{
   char *const wanted     = config_get_string(&MAIN_USB_PASSTHROUGH_DEVICES);
   libusb_device **there  = NULL;
   ssize_t count          = 0;
   ssize_t i;

   if (wanted && main_usb_device_list_has(wanted, NULL))
   {
      if (!scan->tried_library)
         usb_library_open(&scan->library);
      scan->tried_library = true;
      if (scan->library.context)
         count = libusb_get_device_list(scan->library.context, &there);
      if (count < 0)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "libusb_get_device_list failed: %s (%s)", usb_library_error_text((int)count),
               usb_library_error_name((int)count));
         there = NULL;
      }
   }
   for (i = 0; i < count; i++)
   {
      struct libusb_device_descriptor descriptor;
      usb_device_id_t model;
      candidate_t item;

      libusb_get_device_descriptor(there[i], &descriptor);
      model.vid = descriptor.idVendor;
      model.pid = descriptor.idProduct;
      if (model.vid == 0x1209 && model.pid == 0x2882)
         wake_santroller(there[i]);
      if (!main_usb_device_list_has(wanted, &model))
         continue;
      item.id     = usb_device_make_id(model.vid, model.pid, libusb_get_bus_number(there[i]),
            libusb_get_device_address(there[i]));
      item.make   = NULL;
      item.device = there[i];
      add_candidate(candidates, &item);
   }
   free(wanted);
   return there;
}
#endif

static bool is_same(const usb_device_list_t *list, const candidates_t *candidates)
{
   uint32_t i;
   if (candidates->count != (list ? list->count : 0))
      return false;
   for (i = 0; i < candidates->count; i++)
   {
      if (candidates->items[i].id != list->ids[i])
         return false;
   }
   return true;
}

/* Those that were there before stay the same devices */
static found_list_t *make_list(const usb_device_list_t *before, const candidates_t *candidates)
{
   found_list_t *const found = (found_list_t*)calloc(1, sizeof(*found));
   uint32_t i;

   if (!found)
      return NULL;
   for (i = 0; i < candidates->count; i++)
   {
      const candidate_t *const item = &candidates->items[i];
      usb_device_t *device          = before ? usb_device_list_find(before, item->id) : NULL;

      if (device)
         usb_device_add_reference(device);
      else if (item->make)
         device = item->make(item->id);
#ifdef __LIBUSB__
      else
         device = passthrough_device_new(item->device, item->id);
#endif
      if (device)
         usb_device_list_add(&found->list, device);
   }
   return found;
}

static void look_once(usb_scan_t *scan)
{
   /* Only this thread replaces it, so it stays */
   const found_list_t *const current =
         (const found_list_t*)retro_atomic_load_acquire_ptr(&scan->found);
   const usb_device_list_t *const list = current ? &current->list : NULL;
#ifdef __LIBUSB__
   libusb_device **there;
#endif
   candidates_t candidates;

   candidates.count = 0;
   find_emulated(&candidates);
#ifdef __LIBUSB__
   there = find_passed_through(scan, &candidates);
#endif
   if (!is_same(list, &candidates))
   {
      found_list_t *const found = make_list(list, &candidates);
      if (found)
         publish(scan, found);
   }
#ifdef __LIBUSB__
   if (there)
      libusb_free_device_list(there, 1);
#endif
}

static void run_scan(void *user)
{
   usb_scan_t *const scan = (usb_scan_t*)user;

   common_set_current_thread_name("USB Scan Thread");
   while (common_flag_is_set(&scan->is_running))
   {
      look_once(scan);
      common_waitable_flag_set(&scan->is_done_once, true);
      /* About 50 ms */
      frame_clock_wait_until(frame_clock_now() + 3, &scan->is_running.val);
   }
   publish(scan, NULL);
   common_waitable_flag_set(&scan->is_done_once, false);
}

/* The hosts' */

void usb_scan_add_host(usb_scan_t *scan)
{
   if (scan->num_hosts++ == 0)
   {
      common_flag_set(&scan->is_running, true);
      scan->thread = sthread_create(run_scan, scan);
      if (!scan->thread)
         common_flag_set(&scan->is_running, false);
   }
   if (scan->thread)
      common_waitable_flag_wait(&scan->is_done_once, true);
}

void usb_scan_remove_host(usb_scan_t *scan)
{
   if (--scan->num_hosts > 0 || !scan->thread)
      return;
   common_flag_set(&scan->is_running, false);
   frame_clock_wake_all();
   common_join_thread(&scan->thread);
#ifdef __LIBUSB__
   usb_library_close(&scan->library);
   scan->tried_library = false;
#endif
}
