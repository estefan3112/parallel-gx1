/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteReal/WiimoteRealIO.h"

#include <stdlib.h>
#include <string.h>

#include "Common/WindowsDevice.h"

#include <bluetoothapis.h>
/* before what has GUIDs and property keys, which it defines here */
#include <initguid.h>
#include <hidclass.h>
#include <hidsdi.h>
#include <devpkey.h>

#include "Common/CommonFuncs.h"
#include "Common/DynamicLibrary.h"
#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Core/HW/WiimoteCommon/DataReport.h"

#define LOG_NOTICE  COMMON_LOG_LNOTICE, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_ERROR   COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_WARNING COMMON_LOG_LWARNING, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_INFO    COMMON_LOG_LINFO, COMMON_LOG_WIIMOTE, __FILE__, __LINE__

#ifndef BLUETOOTH_SERVICE_ENABLE
#define BLUETOOTH_SERVICE_ENABLE 0x01
#endif

/* The ms a read or a write may take */
#define IO_TIMEOUT 1000
/* In steps of 1.28 seconds; Wii games have 3 too */
#define INQUIRY_LENGTH 3
/* So that one press of a button on a remote is seen */
#define PAIR_INQUIRIES 3

/* The functions of hid.dll and bthprops.cpl, all of them there once s_loaded. The types are the
 * SDK's; MinGW's headers miss some, and some of their consts. */
typedef BOOLEAN (__stdcall *get_attributes_t)(HANDLE, HIDD_ATTRIBUTES*);
typedef DWORD (WINAPI *authenticate_t)(HWND, HANDLE, BLUETOOTH_DEVICE_INFO*, WCHAR*, ULONG);
typedef DWORD (WINAPI *enumerate_services_t)(HANDLE, const BLUETOOTH_DEVICE_INFO*, DWORD*, GUID*);
typedef DWORD (WINAPI *set_service_t)(HANDLE, const BLUETOOTH_DEVICE_INFO*, const GUID*, DWORD);
typedef HBLUETOOTH_RADIO_FIND (WINAPI *find_radio_t)(const BLUETOOTH_FIND_RADIO_PARAMS*, HANDLE*);
typedef BOOL (WINAPI *find_next_radio_t)(HBLUETOOTH_RADIO_FIND, HANDLE*);
typedef BOOL (WINAPI *find_radio_close_t)(HBLUETOOTH_RADIO_FIND);
typedef DWORD (WINAPI *get_radio_info_t)(HANDLE, BLUETOOTH_RADIO_INFO*);
typedef HBLUETOOTH_DEVICE_FIND (WINAPI *find_device_t)(const BLUETOOTH_DEVICE_SEARCH_PARAMS*,
      BLUETOOTH_DEVICE_INFO*);
typedef BOOL (WINAPI *find_next_device_t)(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO*);
typedef BOOL (WINAPI *find_device_close_t)(HBLUETOOTH_DEVICE_FIND);
typedef DWORD (WINAPI *remove_device_t)(const BLUETOOTH_ADDRESS*);

static get_attributes_t s_get_attributes;
static authenticate_t s_authenticate;
static enumerate_services_t s_enumerate_services;
static set_service_t s_set_service;
static find_radio_t s_find_radio;
static find_next_radio_t s_find_next_radio;
static find_radio_close_t s_find_radio_close;
static get_radio_info_t s_get_radio_info;
static find_device_t s_find_device;
static find_next_device_t s_find_next_device;
static find_device_close_t s_find_device_close;
static remove_device_t s_remove_device;
static bool s_loaded;

/* PKEY_Devices_Aep_AepId, which not every MinGW has */
static const DEVPROPKEY AEP_ID_KEY = {
   { 0x3b2ce006, 0x5e61, 0x4fde, { 0xba, 0xb8, 0x9b, 0x8a, 0xac, 0x9b, 0x26, 0xdf } }, 8
};

/* What was found of a HID interface that is a remote's */
typedef struct remote_interface
{
   struct remote_interface *next;
   bool balance_board_known; /* whether it is one, by its name or as it was asked */
   bool is_balance_board;
   char id[COMMON_WIN_DEVICE_STRING_LEN * 3 + 1]; /* the path in UTF-8 */
   WCHAR path[1];
} remote_interface_t;

/* The scanner's, looked for again once the system says that devices changed */
static remote_interface_t *s_interfaces;
static retro_atomic_int_t s_devices_changed;
static common_win_device_change_t s_device_change;

typedef struct win_remote
{
   wiimote_real_t remote; /* first: its functions have this */
   HANDLE handle;
   HANDLE wake_event;
   OVERLAPPED read;
   OVERLAPPED write;
   WCHAR path[1];
} win_remote_t;

/* A remote */

static int overlapped_write(win_remote_t *self, const uint8_t *data, size_t size)
{
   DWORD written = 0;
   DWORD error;
   bool done;

   if (WriteFile(self->handle, data, (DWORD)size, &written, &self->write))
      return (int)written;
   error = GetLastError();
   if (error != ERROR_IO_PENDING)
   {
      const common_error_string_t text = common_win32_error_string(error);
      common_log(LOG_ERROR, "Writing to a Wiimote: %s", text.str);
      return 0;
   }

   done = WaitForSingleObject(self->write.hEvent, IO_TIMEOUT) == WAIT_OBJECT_0;
   if (!done)
      CancelIo(self->handle);
   /* Done, or about to be cancelled. A DolphinBar's remote that is not connected has
    * ERROR_GEN_FAILURE here. */
   if (GetOverlappedResult(self->handle, &self->write, &written, !done))
      return (int)written;
   return 0;
}

/* The bytes, 0 for an error, -1 for none in time, or as win_wake asked */
static int overlapped_read(win_remote_t *self, uint8_t *data, size_t size)
{
   HANDLE events[2];
   DWORD read = 0;
   DWORD error;
   bool done;

   if (ReadFile(self->handle, data, (DWORD)size, &read, &self->read))
      return (int)read;
   error = GetLastError();
   if (error != ERROR_IO_PENDING)
   {
      const common_error_string_t text = common_win32_error_string(error);
      common_log(LOG_ERROR, "Reading from a Wiimote: %s", text.str);
      return 0;
   }

   events[0] = self->wake_event;
   events[1] = self->read.hEvent;
   done      = WaitForMultipleObjects(2, events, FALSE, IO_TIMEOUT) == WAIT_OBJECT_0 + 1;
   if (!done)
      CancelIo(self->handle);
   if (GetOverlappedResult(self->handle, &self->read, &read, !done))
      return (int)read;
   return GetLastError() == ERROR_OPERATION_ABORTED ? -1 : 0;
}

static bool win_open(wiimote_real_t *remote)
{
   /* Windows keeps a device for remotes that are gone: opening it works, and reads time out, for
    * minutes. So it is with a DolphinBar's that never were there. A write fails right away. */
   static const uint8_t request_status[] = { WM_OUTPUT_REQUEST_STATUS, 0 };
   win_remote_t *const self              = (win_remote_t*)remote;

   self->handle = CreateFileW(self->path, GENERIC_READ | GENERIC_WRITE,
         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
   if (self->handle == INVALID_HANDLE_VALUE)
      return false;
   if (overlapped_write(self, request_status, sizeof(request_status)) > 0)
      return true;
   CloseHandle(self->handle);
   self->handle = INVALID_HANDLE_VALUE;
   return false;
}

static void win_close(wiimote_real_t *remote)
{
   win_remote_t *const self = (win_remote_t*)remote;
   CloseHandle(self->handle);
   self->handle = INVALID_HANDLE_VALUE;
}

/* The bytes of a report after its id (wiibrew.org/wiki/Wiimote), 0 for one that is not known */
static size_t report_size(uint8_t id)
{
   switch (id)
   {
      case WM_INPUT_STATUS:
         return sizeof(wm_input_status_t);
      case WM_INPUT_READ_DATA_REPLY:
         return sizeof(wm_input_read_data_reply_t) - 1;
      case WM_INPUT_ACK:
         return sizeof(wm_input_ack_t) - 1;
      default:
         return wm_data_layout_of(id)->size;
   }
}

static int win_read(wiimote_real_t *remote, uint8_t *data)
{
   const int read = overlapped_read((win_remote_t*)remote, data + 1, WM_MAX_PAYLOAD - 1);
   size_t size;

   if (read <= 0)
      return read;
   /* the interrupt channel's, which Windows leaves out */
   data[0] = HID_HEADER(HID_TYPE_DATA, HID_PARAM_INPUT);
   /* It says 22 bytes for each */
   size = report_size(data[1]);
   if (!size)
   {
      common_log(LOG_ERROR, "Received unknown report from a Wiimote: 0x%02x", (unsigned)data[1]);
      return -1;
   }
   return (int)(2 + size);
}

static int win_write(wiimote_real_t *remote, const uint8_t *data, size_t size)
{
   /* Windows has the header itself */
   return overlapped_write((win_remote_t*)remote, data + 1, size - 1);
}

static void win_wake(wiimote_real_t *remote)
{
   SetEvent(((win_remote_t*)remote)->wake_event);
}

static void close_event(HANDLE event)
{
   if (event)
      CloseHandle(event);
}

static void win_release(wiimote_real_t *remote)
{
   win_remote_t *const self = (win_remote_t*)remote;
   close_event(self->read.hEvent);
   close_event(self->write.hEvent);
   close_event(self->wake_event);
}

static const wiimote_real_io_t s_io = {
   win_open,
   win_close,
   win_read,
   win_write,
   win_wake,
   win_release
};

static wiimote_real_t *new_remote(const remote_interface_t *iface)
{
   const size_t path_size   = (wcslen(iface->path) + 1) * sizeof(WCHAR);
   win_remote_t *const self = (win_remote_t*)wiimote_real_new(sizeof(*self) + path_size, &s_io,
         iface->id);
   if (!self)
      return NULL;
   memcpy(self->path, iface->path, path_size);
   self->handle       = INVALID_HANDLE_VALUE;
   self->read.hEvent  = CreateEventW(NULL, FALSE, FALSE, NULL);
   self->write.hEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
   self->wake_event   = CreateEventW(NULL, FALSE, FALSE, NULL);
   return &self->remote;
}

/* The libraries */

#define LOAD(library, type, var, name)                                                             \
   (var = (type)(void*)GetProcAddress(library, name)) != NULL

static bool load_functions(HMODULE hid, HMODULE bluetooth)
{
   return LOAD(hid, get_attributes_t, s_get_attributes, "HidD_GetAttributes")
      && LOAD(bluetooth, authenticate_t, s_authenticate, "BluetoothAuthenticateDevice")
      && LOAD(bluetooth, enumerate_services_t, s_enumerate_services,
            "BluetoothEnumerateInstalledServices")
      && LOAD(bluetooth, set_service_t, s_set_service, "BluetoothSetServiceState")
      && LOAD(bluetooth, find_radio_t, s_find_radio, "BluetoothFindFirstRadio")
      && LOAD(bluetooth, find_next_radio_t, s_find_next_radio, "BluetoothFindNextRadio")
      && LOAD(bluetooth, find_radio_close_t, s_find_radio_close, "BluetoothFindRadioClose")
      && LOAD(bluetooth, get_radio_info_t, s_get_radio_info, "BluetoothGetRadioInfo")
      && LOAD(bluetooth, find_device_t, s_find_device, "BluetoothFindFirstDevice")
      && LOAD(bluetooth, find_next_device_t, s_find_next_device, "BluetoothFindNextDevice")
      && LOAD(bluetooth, find_device_close_t, s_find_device_close, "BluetoothFindDeviceClose")
      && LOAD(bluetooth, remove_device_t, s_remove_device, "BluetoothRemoveDevice");
}

#undef LOAD

static void load_libraries(void)
{
   static bool tried;
   /* Kept loaded, as BluetoothFindFirstRadio would load it each time */
   static common_dynamic_library_t bluetooth_apis;
   HMODULE hid, bluetooth;

   if (tried || common_is_uwp())
      return;
   tried     = true;
   hid       = LoadLibraryW(L"hid.dll");
   bluetooth = LoadLibraryW(L"bthprops.cpl");
   if (hid && bluetooth && load_functions(hid, bluetooth))
   {
      common_dynamic_library_open(&bluetooth_apis, "BluetoothApis.dll");
      s_loaded = true;
      return;
   }
   if (hid)
      FreeLibrary(hid);
   if (bluetooth)
      FreeLibrary(bluetooth);
   common_log(LOG_NOTICE,
         "Failed to load Bluetooth support libraries, Wiimotes will not function");
}

/* The Bluetooth devices */

typedef void (*bluetooth_remote_fn)(void *user, HANDLE radio, const BLUETOOTH_RADIO_INFO *info,
      BLUETOOTH_DEVICE_INFO *device);

static void enumerate_radio(HANDLE radio, unsigned inquiry_length, bluetooth_remote_fn found,
      void *user)
{
   BLUETOOTH_DEVICE_SEARCH_PARAMS params;
   BLUETOOTH_RADIO_INFO info;
   BLUETOOTH_DEVICE_INFO device;
   HBLUETOOTH_DEVICE_FIND find;

   memset(&info, 0, sizeof(info));
   info.dwSize = sizeof(info);
   if (s_get_radio_info(radio, &info) != ERROR_SUCCESS)
   {
      common_log(LOG_ERROR, "BluetoothGetRadioInfo");
      return;
   }

   memset(&params, 0, sizeof(params));
   params.dwSize               = sizeof(params);
   params.fReturnAuthenticated = TRUE;
   params.fReturnRemembered    = TRUE;
   params.fReturnUnknown       = TRUE;
   params.fReturnConnected     = TRUE;
   params.fIssueInquiry        = inquiry_length > 0;
   params.cTimeoutMultiplier   = (UCHAR)inquiry_length;
   params.hRadio               = radio;

   memset(&device, 0, sizeof(device));
   device.dwSize = sizeof(device);
   find          = s_find_device(&params, &device);
   if (!find)
   {
      const DWORD error = GetLastError();
      if (error != ERROR_NO_MORE_ITEMS)
      {
         const common_error_string_t text = common_win32_error_string(error);
         common_log(LOG_ERROR, "BluetoothFindFirstDevice: %s", text.str);
      }
      return;
   }
   do
   {
      if (       wiimote_real_is_remote_name(device.szName)
            || wiimote_real_is_balance_board_name(device.szName))
         found(user, radio, &info, &device);
   } while (s_find_next_device(find, &device));
   s_find_device_close(find);
}

/* Every remote each radio knows of, and with an inquiry_length, those it finds */
static void enumerate_bluetooth_remotes(unsigned inquiry_length, bluetooth_remote_fn found,
      void *user)
{
   BLUETOOTH_FIND_RADIO_PARAMS params;
   HBLUETOOTH_RADIO_FIND find;
   HANDLE radio = NULL;
   BOOL more;

   if (!s_loaded)
      return;
   params.dwSize = sizeof(params);
   find          = s_find_radio(&params, &radio);
   if (!find)
   {
      const common_error_string_t text = common_last_error_string();
      common_log(LOG_ERROR, "BluetoothFindFirstRadio: %s", text.str);
      return;
   }
   do
   {
      const HANDLE current = radio;
      enumerate_radio(current, inquiry_length, found, user);
      more = s_find_next_radio(find, &radio);
      CloseHandle(current);
   } while (more);
   s_find_radio_close(find);
}

/* user counts them */
static void forget_remote(void *user, BLUETOOTH_DEVICE_INFO *device)
{
   DWORD error;
   common_log(LOG_NOTICE, "Removing Wiimote device.");
   error = s_remove_device(&device->Address);
   if (error == ERROR_SUCCESS)
      ++*(unsigned*)user;
   else
      common_log(LOG_ERROR, "BluetoothRemoveDevice failed: %lu", (unsigned long)error);
}

/* Windows remembers remotes that are gone. One that is authenticated comes back with any button,
 * but there is no way to have another back, unless it is forgotten first. */
static void forget_unusable(void *user, HANDLE radio, const BLUETOOTH_RADIO_INFO *info,
      BLUETOOTH_DEVICE_INFO *device)
{
   (void)radio;
   (void)info;
   if (device->fRemembered && !device->fConnected && !device->fAuthenticated)
      forget_remote(user, device);
}

static void forget_remembered(void *user, HANDLE radio, const BLUETOOTH_RADIO_INFO *info,
      BLUETOOTH_DEVICE_INFO *device)
{
   (void)radio;
   (void)info;
   if (device->fRemembered)
      forget_remote(user, device);
}

/* For a remote on which the sync button was pressed: with 1 and 2 held, it wants its own address
 * as the pass key, not the radio's, and Windows drops it if it is the wrong one. This one comes
 * back with any button later. */
static void authenticate_remote(HANDLE radio, const BLUETOOTH_RADIO_INFO *info,
      BLUETOOTH_DEVICE_INFO *device)
{
   WCHAR pass_key[sizeof(info->address.rgBytes)];
   DWORD services = 0;
   DWORD error;
   unsigned i;

   for (i = 0; i < sizeof(info->address.rgBytes); i++)
      pass_key[i] = info->address.rgBytes[i];
   error = s_authenticate(NULL, radio, device, pass_key, sizeof(info->address.rgBytes));
   if (error != ERROR_SUCCESS)
   {
      common_log(LOG_ERROR, "BluetoothAuthenticateDevice failed: %lu", (unsigned long)error);
      return;
   }
   /* without which the remote does not remember it */
   error = s_enumerate_services(radio, device, &services, NULL);
   if (error != ERROR_SUCCESS && error != ERROR_MORE_DATA)
      common_log(LOG_ERROR, "BluetoothEnumerateInstalledServices failed: %lu",
            (unsigned long)error);
}

typedef struct pairing
{
   unsigned count;
   bool authenticate;
} pairing_t;

static void pair_remote(void *user, HANDLE radio, const BLUETOOTH_RADIO_INFO *info,
      BLUETOOTH_DEVICE_INFO *device)
{
   pairing_t *const pairing = (pairing_t*)user;
   DWORD error;

   if (device->fConnected)
      return;
   common_log(LOG_INFO, "Enabling HID service on Wiimote");
   if (!device->fAuthenticated && pairing->authenticate)
      authenticate_remote(radio, info, device);
   error = s_set_service(radio, device, &HumanInterfaceDeviceServiceClass_UUID,
         BLUETOOTH_SERVICE_ENABLE);
   if (error == ERROR_SUCCESS)
      pairing->count++;
   else
      common_log(LOG_ERROR, "BluetoothSetServiceState failed: %lu", (unsigned long)error);
}

void wiimote_win_pair(void)
{
   pairing_t pairing;
   unsigned forgotten = 0;
   int i;

   pairing.count        = 0;
   pairing.authenticate = true;
   enumerate_bluetooth_remotes(0, forget_unusable, &forgotten);
   for (i = 0; i < PAIR_INQUIRIES; i++)
      enumerate_bluetooth_remotes(INQUIRY_LENGTH, pair_remote, &pairing);
   common_log(LOG_NOTICE, "Successfully paired Wiimotes: %u", pairing.count);
}

void wiimote_win_forget(void)
{
   unsigned forgotten = 0;
   enumerate_bluetooth_remotes(0, forget_remembered, &forgotten);
   common_log(LOG_NOTICE, "Removed remembered Wiimotes: %u", forgotten);
}

/* The HID interfaces */

/* The device a HID interface's device is a child of */
static bool interface_parent(const WCHAR *path, DEVINST *parent)
{
   WCHAR id[COMMON_WIN_DEVICE_STRING_LEN];
   DEVINST device;
   return common_win_device_interface_string_property(path, &DEVPKEY_Device_InstanceId, id,
            COMMON_WIN_DEVICE_STRING_LEN)
      && CM_Locate_DevNodeW(&device, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS
      && CM_Get_Parent(parent, device, 0) == CR_SUCCESS;
}

/* The Bluetooth name of a device, into name, COMMON_WIN_DEVICE_STRING_LEN long: that of the
 * sibling of the class "Bluetooth" with the same association endpoint, whose id is like
 * "Bluetooth#Bluetoothbc:fc:e7:2d:83:72-d8:6b:f7:32:db:46" */
static bool bluetooth_name(DEVINST device, WCHAR *name)
{
   WCHAR endpoint[COMMON_WIN_DEVICE_STRING_LEN];
   DEVINST parent, child;

   if (       !common_win_devnode_string_property(device, &AEP_ID_KEY, endpoint,
               COMMON_WIN_DEVICE_STRING_LEN)
         || CM_Get_Parent(&parent, device, 0) != CR_SUCCESS
         || CM_Get_Child(&child, parent, 0) != CR_SUCCESS)
      return false;
   do
   {
      if (       common_win_devnode_string_property(child, &DEVPKEY_Device_Class, name,
                  COMMON_WIN_DEVICE_STRING_LEN) && !wcscmp(name, L"Bluetooth")
            && common_win_devnode_string_property(child, &AEP_ID_KEY, name,
                  COMMON_WIN_DEVICE_STRING_LEN) && !wcscmp(name, endpoint))
         return common_win_devnode_string_property(child, &DEVPKEY_NAME, name,
               COMMON_WIN_DEVICE_STRING_LEN);
   } while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
   return false;
}

static bool is_known_device(const WCHAR *path)
{
   HIDD_ATTRIBUTES attributes;
   HANDLE handle;
   bool ok;

   if (!s_loaded)
      return false;
   /* its attributes need no access to it */
   handle = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
         FILE_FLAG_OVERLAPPED, NULL);
   if (handle == INVALID_HANDLE_VALUE)
      return false;
   memset(&attributes, 0, sizeof(attributes));
   attributes.Size = sizeof(attributes);
   ok              = s_get_attributes(handle, &attributes) != 0;
   CloseHandle(handle);
   return ok && wiimote_real_is_known_device(attributes.VendorID, attributes.ProductID);
}

/* Whether an interface is a remote's, and what is known of a Balance Board */
static bool is_remote_interface(const WCHAR *path, bool *balance_board_known,
      bool *is_balance_board)
{
   WCHAR name[COMMON_WIN_DEVICE_STRING_LEN];
   DEVINST parent;

   *balance_board_known = false;
   *is_balance_board    = false;
   if (interface_parent(path, &parent))
   {
      if (bluetooth_name(parent, name))
      {
         /* "Nintendo RVL-CNT-01" or "Nintendo RVL-WBC-01" */
         *is_balance_board    = wiimote_real_is_balance_board_name(name);
         *balance_board_known = *is_balance_board || wiimote_real_is_remote_name(name);
         if (*balance_board_known)
            return true;
      }
      /* This one is "Nintendo RVL-CNT-01" for a Balance Board too. Every DolphinBar has its own,
       * and the USB id of a remote. */
      else if (common_win_devnode_string_property(parent, &DEVPKEY_Device_BusReportedDeviceDesc,
                  name, COMMON_WIN_DEVICE_STRING_LEN)
            && (!wcscmp(name, L"Mayflash Wiimote PC Adapter") || wiimote_real_is_remote_name(name)
                  || wiimote_real_is_balance_board_name(name)))
         return true;
   }
   return is_known_device(path);
}

static void free_interfaces(void)
{
   while (s_interfaces)
   {
      remote_interface_t *const next = s_interfaces->next;
      free(s_interfaces);
      s_interfaces = next;
   }
}

static void list_interfaces(void)
{
   GUID hid_class            = GUID_DEVINTERFACE_HID;
   WCHAR *const paths        = common_win_device_interface_list(&hid_class, NULL,
         CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
   remote_interface_t **last = &s_interfaces;
   const WCHAR *path;
   unsigned count            = 0;

   free_interfaces();
   for (path = paths; path && *path; path += wcslen(path) + 1)
   {
      const size_t length = wcslen(path);
      bool known, is_balance_board;
      remote_interface_t *iface;

      if (!is_remote_interface(path, &known, &is_balance_board))
         continue;
      iface = (remote_interface_t*)calloc(1, sizeof(*iface) + length * sizeof(WCHAR));
      if (!iface)
         break;
      iface->balance_board_known = known;
      iface->is_balance_board    = is_balance_board;
      common_wchar_to_utf8(iface->id, sizeof(iface->id), path, length);
      memcpy(iface->path, path, length * sizeof(WCHAR));
      *last = iface;
      last  = &iface->next;
      count++;
   }
   free(paths);
   common_log(LOG_INFO, "Found %u HID interface(s).", count);
}

/* The scanner */

/* On a thread of the system's */
static void on_devices_changed(void *user, enum common_win_device_event event)
{
   (void)user;
   (void)event;
   retro_atomic_store_release_int(&s_devices_changed, 1);
}

void wiimote_win_start(void)
{
   load_libraries();
   retro_atomic_store_release_int(&s_devices_changed, 1);
   common_win_device_change_register(&s_device_change, on_devices_changed, NULL);
}

void wiimote_win_stop(void)
{
   common_win_device_change_unregister(&s_device_change);
   free_interfaces();
}

void wiimote_win_find(bool inquire)
{
   remote_interface_t *iface;

   if (inquire)
   {
      unsigned forgotten = 0;
      pairing_t pairing;
      pairing.count        = 0;
      pairing.authenticate = false;
      enumerate_bluetooth_remotes(0, forget_unusable, &forgotten);
      enumerate_bluetooth_remotes(INQUIRY_LENGTH, pair_remote, &pairing);
   }

   if (retro_atomic_exchange_int(&s_devices_changed, 0))
      list_interfaces();

   for (iface = s_interfaces; iface; iface = iface->next)
   {
      wiimote_real_t *remote;
      if (!wiimote_real_is_new(iface->id))
         continue;
      remote = new_remote(iface);
      if (!remote)
         continue;
      /* which it often is not: Windows and the DolphinBar have interfaces of remotes that are not
       * connected */
      if (!wiimote_real_open(remote))
      {
         wiimote_real_free(remote);
         continue;
      }
      if (!iface->balance_board_known)
      {
         iface->is_balance_board    = wiimote_real_ask_is_balance_board(remote);
         iface->balance_board_known = true;
      }
      wiimote_real_found(remote, iface->is_balance_board);
   }
}
