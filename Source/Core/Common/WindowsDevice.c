/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef _WIN32

#include "Common/WindowsDevice.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <hidclass.h>

#include "Common/Logging/LogC.h"

#if defined(__MINGW32__) && !defined(CM_Get_Device_Interface_Property)
CONFIGRET WINAPI CM_Get_Device_Interface_PropertyW(LPCWSTR pszDeviceInterface,
                                                   const DEVPROPKEY *PropertyKey,
                                                   DEVPROPTYPE *PropertyType, PBYTE Buffer,
                                                   PULONG BufferSize, ULONG ulFlags);
CONFIGRET WINAPI CM_Register_Notification(PCM_NOTIFY_FILTER pFilter, PVOID pContext,
                                          PCM_NOTIFY_CALLBACK pCallback,
                                          PHCMNOTIFICATION pNotifyContext);
CONFIGRET WINAPI CM_Unregister_Notification(HCMNOTIFICATION NotifyContext);
#define CM_Get_Device_Interface_Property CM_Get_Device_Interface_PropertyW
#endif

/* What a property read left in out, of the buffer_size octets it reported */
static bool win_device_string_result(CONFIGRET result, DEVPROPTYPE type, ULONG buffer_size,
                                     WCHAR *out, size_t out_len)
{
   size_t length;

   if (result != CR_SUCCESS && result != CR_BUFFER_SMALL)
   {
      if (result != CR_NO_SUCH_VALUE)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                    "CM_Get_DevNode_Property returned: %" PRIu64, (uint64_t)result);
   }
   else if (type != DEVPROP_TYPE_STRING)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "CM_Get_DevNode_Property unexpected type: 0x%" PRIx64, (uint64_t)type);
   else if (result != CR_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "CM_Get_DevNode_Property returned: %" PRIu64, (uint64_t)result);
   else
   {
      /* The string's terminator is the last character read */
      length = buffer_size / sizeof(WCHAR);
      if (length)
         length--;
      if (length >= out_len)
         length = out_len - 1;
      out[length] = 0;
      return true;
   }

   out[0] = 0;
   return false;
}

bool common_win_devnode_string_property(DEVINST device, const DEVPROPKEY *requested_property,
                                        WCHAR *out, size_t out_len)
{
   DEVPROPTYPE type  = 0;
   ULONG buffer_size = (ULONG)(out_len * sizeof(WCHAR));
   const CONFIGRET result =
      CM_Get_DevNode_PropertyW(device, requested_property, &type, (PBYTE)out, &buffer_size, 0);

   return win_device_string_result(result, type, buffer_size, out, out_len);
}

bool common_win_device_interface_string_property(LPCWSTR iface,
                                                 const DEVPROPKEY *requested_property,
                                                 WCHAR *out, size_t out_len)
{
   DEVPROPTYPE type  = 0;
   ULONG buffer_size = (ULONG)(out_len * sizeof(WCHAR));
   const CONFIGRET result = CM_Get_Device_Interface_PropertyW(iface, requested_property, &type,
                                                              (PBYTE)out, &buffer_size, 0);

   return win_device_string_result(result, type, buffer_size, out, out_len);
}

WCHAR *common_win_device_interface_list(LPGUID iface_class_guid, DEVINSTID_W device_id,
                                        ULONG flags)
{
   for (;;)
   {
      ULONG list_size = 0;
      CONFIGRET result;
      WCHAR *buffer;

      result = CM_Get_Device_Interface_List_SizeW(&list_size, iface_class_guid, device_id, flags);
      if (result != CR_SUCCESS || list_size == 0)
         list_size = 1;

      buffer = (WCHAR*)malloc(list_size * sizeof(WCHAR));
      if (!buffer)
         return NULL;
      result =
         CM_Get_Device_Interface_ListW(iface_class_guid, device_id, buffer, list_size, flags);

      /* "A new device can be added to the system causing the size returned to no longer be
       * valid." Microsoft recommends trying again in a loop. */
      if (result == CR_BUFFER_SMALL)
      {
         free(buffer);
         continue;
      }

      if (result != CR_SUCCESS)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                    "CM_Get_Device_Interface_List: %" PRIu64, (uint64_t)result);
         buffer[0] = 0;
      }

      return buffer;
   }
}

static DWORD CALLBACK win_device_changed(HCMNOTIFICATION notify_handle, PVOID context,
                                         CM_NOTIFY_ACTION action,
                                         PCM_NOTIFY_EVENT_DATA event_data,
                                         DWORD event_data_size)
{
   const common_win_device_change_t *change = (const common_win_device_change_t*)context;

   (void)notify_handle;
   (void)event_data;
   (void)event_data_size;

   switch (action)
   {
      case CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL:
         change->callback(change->user, COMMON_WIN_DEVICE_ARRIVAL);
         break;
      case CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL:
         change->callback(change->user, COMMON_WIN_DEVICE_REMOVAL);
         break;
      default:
         break;
   }
   return ERROR_SUCCESS;
}

void common_win_device_change_register(common_win_device_change_t *change,
                                       common_win_device_change_fn callback, void *user)
{
   CM_NOTIFY_FILTER notify_filter;
   CONFIGRET result;

   common_win_device_change_unregister(change);
   change->callback = callback;
   change->user     = user;

   /* The filter's union is larger than the member set here, and all of it is read */
   memset(&notify_filter, 0, sizeof(notify_filter));
   notify_filter.cbSize                      = sizeof(notify_filter);
   notify_filter.FilterType                  = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
   notify_filter.u.DeviceInterface.ClassGuid = GUID_DEVINTERFACE_HID;

   result = CM_Register_Notification(&notify_filter, change, win_device_changed,
                                     &change->notify_handle);
   if (result != CR_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "CM_Register_Notification failed: %" PRIx64, (uint64_t)result);
}

void common_win_device_change_unregister(common_win_device_change_t *change)
{
   CONFIGRET result;

   if (!change->notify_handle)
      return;

   result = CM_Unregister_Notification(change->notify_handle);
   if (result != CR_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "CM_Unregister_Notification failed: %" PRIx64, (uint64_t)result);
   change->notify_handle = NULL;
}

#endif
