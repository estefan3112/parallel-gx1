/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_WINDOWS_DEVICE_H
#define COMMON_WINDOWS_DEVICE_H

#ifdef _WIN32

#include <stddef.h>

#include <boolean.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <devpropdef.h>
#include <setupapi.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Room, in characters with the terminator, for the device strings read here: instance IDs
 * (MAX_DEVICE_ID_LEN), class names, endpoint IDs and device names */
#define COMMON_WIN_DEVICE_STRING_LEN 512

/* A string property, read straight into out and terminated. Each false, with out empty, when
 * the property is missing, not a string or longer than the out_len characters out has. */
bool common_win_devnode_string_property(DEVINST device, const DEVPROPKEY *requested_property,
                                        WCHAR *out, size_t out_len);
bool common_win_device_interface_string_property(LPCWSTR iface,
                                                 const DEVPROPKEY *requested_property,
                                                 WCHAR *out, size_t out_len);

/* The device interfaces as a list of null-terminated strings, ended by an empty one; freed with
 * free(). */
WCHAR *common_win_device_interface_list(LPGUID iface_class_guid, DEVINSTID_W device_id,
                                        ULONG flags);

enum common_win_device_event
{
   COMMON_WIN_DEVICE_ARRIVAL,
   COMMON_WIN_DEVICE_REMOVAL
};

typedef void (*common_win_device_change_fn)(void *user, enum common_win_device_event event);

/* Zeroed before its first use, and kept where it is while registered */
typedef struct common_win_device_change
{
   common_win_device_change_fn callback;
   void *user;
   HCMNOTIFICATION notify_handle;
} common_win_device_change_t;

/* callback is called, on a system thread, as HID device interfaces come and go; a notification
 * already registered is unregistered first. */
void common_win_device_change_register(common_win_device_change_t *change,
                                       common_win_device_change_fn callback, void *user);
/* No callback runs once this returns; nothing to do when not registered */
void common_win_device_change_unregister(common_win_device_change_t *change);

#ifdef __cplusplus
}
#endif

#endif

#endif
