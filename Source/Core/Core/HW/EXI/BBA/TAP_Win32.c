/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The TAP driver's own definitions here are under this:
 *  TAP-Win32 -- A kernel driver to provide virtual tap device functionality
 *               on Windows.  Originally derived from the CIPE-Win32
 *               project by Damion K. Wilson, with extensive modifications by
 *               James Yonan.
 *
 *  All source code which derives from the CIPE-Win32 project is
 *  Copyright (C) Damion K. Wilson, 2003, and is released under the
 *  GPL version 2 (see below).
 *
 *  All other source code is Copyright (C) 2002-2005 OpenVPN Solutions LLC,
 *  and is released under the GPL version 2 (see below).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2
 *  as published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program (see the file COPYING included with this
 *  distribution); if not, write to the Free Software Foundation, Inc.,
 *  59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <winsock2.h>
#include <windows.h>
#include <winioctl.h>

#include "Core/HW/EXI/BBA/BBA.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

#define TAP_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__
#define TAP_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* Not part of the callers' frames, for the room it takes */
#if defined(_MSC_VER)
#define TAP_NOINLINE __declspec(noinline)
#else
#define TAP_NOINLINE __attribute__((noinline))
#endif

#define TAP_MIN_MAJOR 9

/* The driver's calls */
#define TAP_CONTROL_CODE(request) \
   CTL_CODE(FILE_DEVICE_UNKNOWN, request, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define TAP_IOCTL_GET_VERSION TAP_CONTROL_CODE(2)
#define TAP_IOCTL_SET_MEDIA_STATUS TAP_CONTROL_CODE(6)

/* Where the adapters are in the registry, and in the filesystem */
#define ADAPTER_KEY \
   L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4D36E972-E325-11CE-BFC1-08002BE10318}"
#define CONNECTIONS_KEY \
   L"SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}"
#define DEVICE_PREFIX L"\\\\.\\Global\\"
#define DEVICE_SUFFIX L".tap"

/* The type of the driver -- different component IDs can reside in the system simultaneously */
#define TAP_COMPONENT_ID L"tap0901"

#define NAME_SIZE 256

struct bba_tap
{
   struct exi_ethernet *eth;
   sthread_t *read_thread;
   HANDLE adapter;
   OVERLAPPED read_overlapped;
   OVERLAPPED write_overlapped;
   common_flag_t is_stopping;
   bool is_writing;
   u8 write_frame[COMMON_MAX_FRAME_SIZE]; /* until the write is done */
};

/* A string of a key, always terminated */
static bool registry_string(HKEY key, const wchar_t *name, wchar_t *text)
{
   DWORD size = (NAME_SIZE - 1) * sizeof(*text);
   DWORD type;
   if (RegQueryValueExW(key, name, NULL, &type, (LPBYTE)text, &size) != ERROR_SUCCESS
         || type != REG_SZ)
      return false;
   text[size / sizeof(*text)] = L'\0';
   return true;
}

static TAP_NOINLINE bool tap_is_device(const wchar_t *guid)
{
   HKEY adapters;
   DWORD i;
   bool is_found = false;

   if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ADAPTER_KEY, 0, KEY_READ, &adapters) != ERROR_SUCCESS)
      return false;

   for (i = 0; !is_found; i++)
   {
      wchar_t name[NAME_SIZE];
      wchar_t text[NAME_SIZE];
      DWORD length = NAME_SIZE;
      HKEY adapter;
      if (RegEnumKeyExW(adapters, i, name, &length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
         break;
      /* one that cannot be opened is not ours to look at */
      if (RegOpenKeyExW(adapters, name, 0, KEY_READ, &adapter) != ERROR_SUCCESS)
         continue;
      if (registry_string(adapter, L"ComponentId", text))
      {
         const wchar_t *const id = wcsstr(text, TAP_COMPONENT_ID);
         is_found = id && wcscmp(id, TAP_COMPONENT_ID) == 0
            && registry_string(adapter, L"NetCfgInstanceId", text) && wcscmp(text, guid) == 0;
      }
      RegCloseKey(adapter);
   }

   RegCloseKey(adapters);
   return is_found;
}

static TAP_NOINLINE HANDLE tap_open_device(const wchar_t *guid)
{
   wchar_t path[NAME_SIZE + 32];
   common_log_text_t text;
   HANDLE adapter;

   wcscpy(path, DEVICE_PREFIX);
   wcscat(path, guid);
   wcscat(path, DEVICE_SUFFIX);
   adapter = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
         FILE_ATTRIBUTE_SYSTEM | FILE_FLAG_OVERLAPPED, NULL);
   text    = common_wchar_to_utf8_text(path);
   if (adapter == INVALID_HANDLE_VALUE)
      common_log(TAP_LOG(COMMON_LOG_LINFO), "Failed to open TAP at %s", text.str);
   else
      common_log(TAP_LOG(COMMON_LOG_LINFO), "OPENED %s", text.str);
   return adapter;
}

/* The first of the network's connections that is a TAP and can be opened */
static HANDLE tap_open(void)
{
   HANDLE adapter = INVALID_HANDLE_VALUE;
   bool is_any    = false;
   HKEY connections;
   DWORD i;

   if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, CONNECTIONS_KEY, 0, KEY_READ, &connections)
         == ERROR_SUCCESS)
   {
      for (i = 0; adapter == INVALID_HANDLE_VALUE; i++)
      {
         wchar_t guid[NAME_SIZE];
         DWORD length = NAME_SIZE;
         if (RegEnumKeyExW(connections, i, guid, &length, NULL, NULL, NULL, NULL)
               != ERROR_SUCCESS)
            break;
         if (!tap_is_device(guid))
            continue;
         is_any  = true;
         adapter = tap_open_device(guid);
      }
      RegCloseKey(connections);
   }

   if (!is_any)
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Failed to find a TAP GUID");
   else if (adapter == INVALID_HANDLE_VALUE)
      common_msg_alert(TAP_ALERT, "Failed to open any TAP");
   return adapter;
}

static bool tap_set_up(HANDLE adapter)
{
   ULONG version[3] = { 0, 0, 0 };
   ULONG status     = TRUE;
   DWORD length;

   if (DeviceIoControl(adapter, TAP_IOCTL_GET_VERSION, version, sizeof(version), version,
         sizeof(version), &length, NULL))
      common_log(TAP_LOG(COMMON_LOG_LINFO), "TAP-Win32 Driver Version %lu.%lu %s", version[0],
            version[1], version[2] ? "(DEBUG)" : "");
   if (version[0] < TAP_MIN_MAJOR)
   {
      common_msg_alert(TAP_ALERT,
            "ERROR: This version of Dolphin requires a TAP-Win32 driver that is at least version "
            "%d.0 -- If you recently upgraded your Dolphin distribution, a reboot is probably "
            "required at this point to get Windows to see the new driver.",
            TAP_MIN_MAJOR);
      return false;
   }

   /* the media is connected */
   if (!DeviceIoControl(adapter, TAP_IOCTL_SET_MEDIA_STATUS, &status, sizeof(status), &status,
         sizeof(status), &length, NULL))
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "WARNING: The TAP-Win32 driver rejected a "
            "TAP_IOCTL_SET_MEDIA_STATUS DeviceIoControl call.");
      return false;
   }
   return true;
}

static void tap_read_thread(void *user)
{
   struct bba_tap *const tap = (struct bba_tap*)user;
   while (!common_flag_is_set(&tap->is_stopping))
   {
      common_net_frame_t *const frame = exi_ethernet_frame(tap->eth);
      DWORD size;
      if (ReadFile(tap->adapter, frame->bytes, sizeof(frame->bytes), &size,
            &tap->read_overlapped))
      {
         /* Returning immediately is not likely to happen, but if so, reset the event state
          * manually */
         ResetEvent(tap->read_overlapped.hEvent);
      }
      else if (GetLastError() != ERROR_IO_PENDING
            || !GetOverlappedResult(tap->adapter, &tap->read_overlapped, &size, TRUE))
      {
         /* The read is canceled where this is to end */
         if (GetLastError() != ERROR_OPERATION_ABORTED)
         {
            common_log(TAP_LOG(COMMON_LOG_LERROR), "Failed to read from the TAP (err=%#lx)",
                  GetLastError());
            break;
         }
         continue;
      }

      frame->size = (u16)size;
      exi_ethernet_push_frame(tap->eth);
   }
}

struct bba_tap *bba_tap_new(struct exi_ethernet *eth)
{
   struct bba_tap *const tap = (struct bba_tap*)calloc(1, sizeof(*tap));
   if (!tap)
      abort();
   tap->eth     = eth;
   tap->adapter = INVALID_HANDLE_VALUE;
   return tap;
}

static void tap_deactivate(struct bba_tap *tap)
{
   DWORD size;

   if (tap->adapter == INVALID_HANDLE_VALUE)
      return;
   common_flag_set(&tap->is_stopping, true);
   /* What both this thread, which writes, and the other, which reads, still wait for */
   CancelIoEx(tap->adapter, NULL);
   if (tap->read_thread)
      common_join_thread(&tap->read_thread);
   if (tap->is_writing)
      GetOverlappedResult(tap->adapter, &tap->write_overlapped, &size, TRUE);
   tap->is_writing = false;

   if (tap->read_overlapped.hEvent)
      CloseHandle(tap->read_overlapped.hEvent);
   if (tap->write_overlapped.hEvent)
      CloseHandle(tap->write_overlapped.hEvent);
   CloseHandle(tap->adapter);
   tap->adapter = INVALID_HANDLE_VALUE;
   memset(&tap->read_overlapped, 0, sizeof(tap->read_overlapped));
   memset(&tap->write_overlapped, 0, sizeof(tap->write_overlapped));
}

void bba_tap_free(struct bba_tap *tap)
{
   tap_deactivate(tap);
   free(tap);
}

bool bba_tap_activate(struct bba_tap *tap)
{
   if (tap->adapter != INVALID_HANDLE_VALUE)
      return true;
   tap->adapter = tap_open();
   if (tap->adapter == INVALID_HANDLE_VALUE)
      return false;

   if (tap_set_up(tap->adapter))
   {
      tap->read_overlapped.hEvent  = CreateEventW(NULL, TRUE, FALSE, NULL);
      tap->write_overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
      common_flag_set(&tap->is_stopping, false);
      if (tap->read_overlapped.hEvent && tap->write_overlapped.hEvent)
         tap->read_thread = sthread_create(tap_read_thread, tap);
   }
   if (!tap->read_thread)
      tap_deactivate(tap);
   return tap->adapter != INVALID_HANDLE_VALUE;
}

bool bba_tap_send(struct bba_tap *tap, const u8 *frame, u32 size)
{
   DWORD written;

   if (tap->adapter == INVALID_HANDLE_VALUE || size > sizeof(tap->write_frame))
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Unable to send a frame of %u bytes", size);
      return false;
   }

   /* The last write has to be done first */
   if (tap->is_writing
         && !GetOverlappedResult(tap->adapter, &tap->write_overlapped, &written, TRUE))
      common_log(TAP_LOG(COMMON_LOG_LERROR), "GetOverlappedResult failed (err=%#lx)",
            GetLastError());

   memcpy(tap->write_frame, frame, size);
   tap->is_writing = true;
   if (WriteFile(tap->adapter, tap->write_frame, size, &written, &tap->write_overlapped))
   {
      /* Returning immediately is not likely to happen, but if so, reset the event state manually */
      ResetEvent(tap->write_overlapped.hEvent);
      tap->is_writing = false;
   }
   else if (GetLastError() != ERROR_IO_PENDING)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "WriteFile failed (err=%#lx)", GetLastError());
      ResetEvent(tap->write_overlapped.hEvent);
      tap->is_writing = false;
      return false;
   }

   /* Always report the packet as being sent successfully, even though it might be a lie */
   exi_ethernet_send_complete(tap->eth);
   return true;
}
