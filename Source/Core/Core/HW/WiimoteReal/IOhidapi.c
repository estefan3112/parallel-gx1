/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteReal/WiimoteRealIO.h"

#include <errno.h>
#include <string.h>

#include <hidapi.h>

#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"

/* The ms a read waits for a report */
#define READ_TIMEOUT 200

typedef struct hidapi_remote
{
   wiimote_real_t remote; /* first: its functions have this. Its id is the device's path. */
   hid_device *handle;
} hidapi_remote_t;

static hid_device *open_path(const char *path)
{
   hid_device *const handle = hid_open_path(path);
   if (!handle)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Could not connect to Wii Remote at \"%s\". Do you have permission to access the"
            " device? On Linux, Data/51-usb-device.rules gives it.", path);
   return handle;
}

static bool hidapi_open(wiimote_real_t *remote)
{
   hidapi_remote_t *const self = (hidapi_remote_t*)remote;
   self->handle = open_path(remote->id);
   return self->handle != NULL;
}

static void hidapi_close(wiimote_real_t *remote)
{
   hidapi_remote_t *const self = (hidapi_remote_t*)remote;
   hid_close(self->handle);
   self->handle = NULL;
}

static int hidapi_read(wiimote_real_t *remote, uint8_t *data)
{
   const int size = hid_read_timeout(((hidapi_remote_t*)remote)->handle, data + 1,
         WM_MAX_PAYLOAD - 1, READ_TIMEOUT);
   if (size < 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Failed to read from %s.", remote->id);
      return 0;
   }
   if (!size)
      return -1;
   data[0] = WIIMOTE_REAL_INPUT;
   return size + 1;
}

static int hidapi_write(wiimote_real_t *remote, const uint8_t *data, size_t size)
{
   if (hid_write(((hidapi_remote_t*)remote)->handle, data + 1, size - 1) < 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Failed to write to %s.", remote->id);
      return 0;
   }
   return 1;
}

static const wiimote_real_io_t s_io = {
   hidapi_open,
   hidapi_close,
   hidapi_read,
   hidapi_write,
   NULL,
   NULL
};

/* Some adapters, the DolphinBar, have the devices of four remotes whether they are connected or
 * not: a report tells */
static bool is_usable(const char *path)
{
   static const uint8_t report[] = { WM_OUTPUT_REQUEST_STATUS, 0 };
   hid_device *const handle      = open_path(path);
   int written;

   if (!handle)
      return false;
   written = hid_write(handle, report, sizeof(report));
   /* EPIPE is the DolphinBar's for no remote */
   if (written < 0 && errno != EPIPE)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Couldn't write to Wii Remote at \"%s\".", path);
   hid_close(handle);
   return written >= 0;
}

void wiimote_hidapi_start(void)
{
   if (hid_init())
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Couldn't initialise hidapi.");
}

void wiimote_hidapi_stop(void)
{
   if (hid_exit())
      common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
            "Failed to clean up hidapi.");
}

static void found_device(const struct hid_device_info *device)
{
   const wchar_t *const name = device->product_string;
   wiimote_real_t *remote;
   common_log_text_t text;
   bool is_balance_board;

   if (       !wiimote_real_is_remote_name(name) && !wiimote_real_is_balance_board_name(name)
         && !wiimote_real_is_known_device(device->vendor_id, device->product_id))
      return;
   if (!wiimote_real_is_new(device->path) || !is_usable(device->path))
      return;
   remote = wiimote_real_new(sizeof(hidapi_remote_t), &s_io, device->path);
   if (!remote)
      return;
   is_balance_board = wiimote_real_is_balance_board_name(name)
      || wiimote_real_ask_is_balance_board(remote);

   text = common_wchar_to_utf8_text(name ? name : L"");
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
         "Found %s at %s: %s (%04x:%04x)", is_balance_board ? "balance board" : "Wiimote",
         device->path, text.str, (unsigned)device->vendor_id, (unsigned)device->product_id);
   wiimote_real_found(remote, is_balance_board);
}

void wiimote_hidapi_find(void)
{
   struct hid_device_info *const devices = hid_enumerate(0, 0); /* 0 for all */
   const struct hid_device_info *device;
   for (device = devices; device; device = device->next)
      found_device(device);
   hid_free_enumeration(devices);
}
