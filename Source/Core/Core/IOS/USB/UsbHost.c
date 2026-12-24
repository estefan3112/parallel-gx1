/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbHost.h"

#include <stddef.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/IOS/USB/UsbScan.h"

static usb_scan_t *scan_of(const usb_host_t *host)
{
   return core_system_usb_scan(host->base.kernel->system);
}

static void log_change(const usb_host_t *host, const char *what, const usb_device_t *device)
{
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_USB, __FILE__, __LINE__, "%s - %s: %04x:%04x",
         host->base.name, what, (unsigned)device->descriptor.vid,
         (unsigned)device->descriptor.pid);
}

static bool remove_missing(usb_host_t *host, const usb_device_list_t *there)
{
   bool is_changed = false;
   uint32_t i      = 0;

   while (i < host->devices.count)
   {
      usb_device_t *device;
      if (there && usb_device_list_find(there, host->devices.ids[i]))
      {
         i++;
         continue;
      }
      device = usb_device_list_take(&host->devices, i);
      log_change(host, "Removed device", device);
      if (host->host_ops->removed)
         host->host_ops->removed(host, device);
      usb_device_release(device);
      is_changed = true;
   }
   return is_changed;
}

static bool insert_new(usb_host_t *host, const usb_device_list_t *there)
{
   bool is_changed = false;
   uint32_t i;

   for (i = 0; there && i < there->count; i++)
   {
      usb_device_t *const device = there->devices[i];
      if (usb_device_list_find(&host->devices, there->ids[i])
            || (host->host_ops->accepts && !host->host_ops->accepts(device)))
         continue;
      log_change(host, "New device", device);
      usb_device_add_reference(device);
      usb_device_list_add(&host->devices, device);
      if (host->host_ops->inserted)
         host->host_ops->inserted(host, device);
      is_changed = true;
   }
   return is_changed;
}

static void take_scan(usb_host_t *host)
{
   usb_scan_t *const scan = scan_of(host);
   const usb_device_list_t *there;
   bool is_changed;

   host->generation = usb_scan_generation(scan);
   there            = usb_scan_lend(scan);
   is_changed       = remove_missing(host, there);
   is_changed      |= insert_new(host, there);
   usb_scan_return(scan);
   if (is_changed && host->host_ops->changed)
      host->host_ops->changed(host);
}

void usb_host_init(usb_host_t *host, const ios_device_ops_t *ops, const usb_host_ops_t *host_ops,
      ios_kernel_t *kernel, const char *name)
{
   ios_device_init(&host->base, ops, kernel, name, IOS_DEVICE_STATIC);
   host->host_ops      = host_ops;
   host->devices.count = 0;
   host->is_scanning   = false;
   host->generation    = 0;
}

void usb_host_deinit(usb_host_t *host)
{
   usb_device_list_clear(&host->devices);
   if (host->is_scanning)
      usb_scan_remove_host(scan_of(host));
}

/* It waits for a list, as some games, Your Shape for one, only care about the devices of the first
 * reply */
static void start_scanning(usb_host_t *host)
{
   if (!host->is_scanning)
      usb_scan_add_host(scan_of(host));
   host->is_scanning = true;
}

ios_reply_t usb_host_open(ios_device_t *device, const ios_open_request_t *request)
{
   usb_host_t *const host = (usb_host_t*)device;

   (void)request;
   if (!host->is_scanning)
   {
      start_scanning(host);
      take_scan(host);
   }
   return ios_device_open(device);
}

void usb_host_update(ios_device_t *device)
{
   usb_host_t *const host = (usb_host_t*)device;
   if (host->is_scanning && host->generation != usb_scan_generation(scan_of(host)))
      take_scan(host);
}

void usb_host_do_state(usb_host_t *host, pointer_wrap_t *p)
{
   ios_device_do_state(&host->base, p);
   if (!pointer_wrap_is_read(p) || !(host->base.is_active || host->is_scanning))
      return;
   /* The title of the state can wait to be told of devices that are already there */
   start_scanning(host);
   usb_device_list_clear(&host->devices);
   take_scan(host);
   if (host->host_ops->loaded)
      host->host_ops->loaded(host);
}

ios_reply_t usb_host_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   const int error = usb_device_submit(device, transfer);

   if (error == 0)
      return ios_reply_none();
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "[%04x:%04x] Failed to submit transfer of kind %d: %s (%d)",
         (unsigned)device->descriptor.vid, (unsigned)device->descriptor.pid, (int)transfer->kind,
         usb_device_error_name(device, error), error);
   return ios_reply(error < 0 ? error : IPC_EINVAL);
}
