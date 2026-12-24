/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbLibrary.h"

#include <string.h>

#include <libusb.h>

#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

const char *usb_library_error_name(int error)
{
   return libusb_error_name(error);
}

const char *usb_library_error_text(int error)
{
   return libusb_strerror((enum libusb_error)error);
}

static void run_events(void *user)
{
   usb_library_t *const library = (usb_library_t*)user;

   common_set_current_thread_name("libusb thread");
   while (common_flag_is_set(&library->is_running))
   {
      struct timeval timeout = { 5, 0 };
      const int error = libusb_handle_events_timeout_completed(library->context, &timeout, NULL);
      if (error != LIBUSB_SUCCESS)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "libusb_handle_events_timeout_completed failed: %s (%s)",
               usb_library_error_text(error), usb_library_error_name(error));
   }
}

bool usb_library_open(usb_library_t *library)
{
   int error = libusb_init(&library->context);

   if (error != LIBUSB_SUCCESS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Failed to init libusb: %s (%s)", usb_library_error_text(error),
            usb_library_error_name(error));
      library->context = NULL;
      return false;
   }
#ifdef _WIN32
   error = libusb_set_option(library->context, LIBUSB_OPTION_USE_USBDK);
   if (error != LIBUSB_SUCCESS && error != LIBUSB_ERROR_NOT_FOUND)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Failed to set LIBUSB_OPTION_USE_USBDK: %s (%s)", usb_library_error_text(error),
            usb_library_error_name(error));
#endif
   common_flag_set(&library->is_running, true);
   library->thread = sthread_create(run_events, library);
   if (library->thread)
      return true;
   common_flag_set(&library->is_running, false);
   libusb_exit(library->context);
   library->context = NULL;
   return false;
}

void usb_library_close(usb_library_t *library)
{
   if (!library->context)
      return;
   common_flag_set(&library->is_running, false);
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x01000105
   libusb_interrupt_event_handler(library->context);
#endif
   common_join_thread(&library->thread);
   libusb_exit(library->context);
   library->context = NULL;
}

bool usb_library_get_string(struct libusb_device_handle *handle, uint8_t index, char *out,
      size_t size)
{
   struct
   {
      uint8_t length;
      uint8_t type;
      uint16_t text[127];
   } descriptor;
   uint16_t language;
   int read;

   /* Language 0 is the list of those there are */
   memset(&descriptor, 0, sizeof(descriptor));
   read = libusb_get_string_descriptor(handle, index, 0, (unsigned char*)&descriptor, 4);
   if (read == 4 && descriptor.length >= 4 && descriptor.type == LIBUSB_DT_STRING)
   {
      language = descriptor.text[0];
      read     = libusb_get_string_descriptor(handle, index, language, (unsigned char*)&descriptor,
            255);
      if (read >= 2 && descriptor.length >= 2 && descriptor.length <= read
            && descriptor.type == LIBUSB_DT_STRING)
      {
         common_utf16_to_utf8(out, size, descriptor.text, (size_t)(descriptor.length - 2) / 2);
         return true;
      }
   }
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "libusb_get_string_descriptor(%u) result: %d", (unsigned)index, read);
   return false;
}
