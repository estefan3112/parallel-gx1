// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/LibusbUtils.h"

#include <cstring>

#include <retro_miscellaneous.h>

#if defined(__LIBUSB__)
#include <libusb.h>
#endif

#include "Common/Flag.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

namespace LibusbUtils
{
#if defined(__LIBUSB__)
class Context::Impl
{
public:
  Impl()
  {
    const int ret = libusb_init(&m_context);
    if (ret != LIBUSB_SUCCESS)
    {
      ERROR_LOG(IOS_USB, "Failed to init libusb: %s (%d: %s)",
                LibusbUtils::ErrorWrap(ret).GetStrError(), LibusbUtils::ErrorWrap(ret).m_error,
                LibusbUtils::ErrorWrap(ret).GetName());
      return;
    }

#ifdef _WIN32
    const int usbdk_ret = libusb_set_option(m_context, LIBUSB_OPTION_USE_USBDK);
    if (usbdk_ret != LIBUSB_SUCCESS && usbdk_ret != LIBUSB_ERROR_NOT_FOUND)
      WARN_LOG(IOS_USB, "Failed to set LIBUSB_OPTION_USE_USBDK: %s (%d: %s)",
               ErrorWrap(usbdk_ret).GetStrError(), usbdk_ret, ErrorWrap(usbdk_ret).GetName());
#endif
    common_flag_set(&m_event_thread_running, true);
    m_event_thread =
        sthread_create([](void* self) { static_cast<Impl*>(self)->EventThread(); }, this);
  }

  ~Impl()
  {
    if (!m_context || !common_flag_test_and_set(&m_event_thread_running, false))
      return;
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x01000105
    libusb_interrupt_event_handler(m_context);
#endif
    common_join_thread(&m_event_thread);
    libusb_exit(m_context);
  }

  void Shutdown()
  {
    if (!m_context || !common_flag_test_and_set(&m_event_thread_running, false))
      return;
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x01000105
    libusb_interrupt_event_handler(m_context);
#endif
    common_join_thread(&m_event_thread);
    libusb_exit(m_context);
    m_context = nullptr; // clear this so it no longer fires in deconstructor again
  }

  libusb_context* GetContext() const { return m_context; }

  int GetDeviceList(GetDeviceListCallback callback, void* user) const
  {
    // libusb_get_device_list is thread-safe in libusb itself.
    libusb_device** list;
    ssize_t count = libusb_get_device_list(m_context, &list);
    if (count < 0)
      return static_cast<int>(count);

    for (ssize_t i = 0; i < count; ++i)
    {
      if (!callback(user, list[i]))
        break;
    }
    libusb_free_device_list(list, 1);
    return LIBUSB_SUCCESS;
  }

private:
  void EventThread()
  {
    common_set_current_thread_name("libusb thread");
    timeval tv{5, 0};
    while (common_flag_is_set(&m_event_thread_running))
    {
      const int ret = libusb_handle_events_timeout_completed(m_context, &tv, nullptr);
      if (ret != LIBUSB_SUCCESS)
        WARN_LOG(IOS_USB, "libusb_handle_events_timeout_completed failed: %s (%d: %s)",
                 LibusbUtils::ErrorWrap(ret).GetStrError(), LibusbUtils::ErrorWrap(ret).m_error,
                 LibusbUtils::ErrorWrap(ret).GetName());
    }
  }

  libusb_context* m_context = nullptr;
  common_flag_t m_event_thread_running;
  sthread_t* m_event_thread = nullptr;
};
#else
class Context::Impl
{
public:
  libusb_context* GetContext() const { return nullptr; }
  int GetDeviceList(GetDeviceListCallback callback, void* user) const { return -1; }
};
#endif

Context::Context() : m_impl{new Impl()}
{
}

Context::~Context()
{
  delete m_impl;
}

#if defined(__LIBUSB__)
void Context::Shutdown()
{
  if(m_impl)
    m_impl->Shutdown();
}
#endif

Context::operator libusb_context*() const
{
  return m_impl->GetContext();
}

bool Context::IsValid() const
{
  return m_impl->GetContext() != nullptr;
}

int Context::GetDeviceList(GetDeviceListCallback callback, void* user) const
{
  return m_impl->GetDeviceList(callback, user);
}

const char* ErrorWrap::GetName() const
{
#if defined(__LIBUSB__)
  return libusb_error_name(m_error);
#else
  return "__LIBUSB__ not defined";
#endif
}

const char* ErrorWrap::GetStrError() const
{
#if defined(__LIBUSB__)
  return libusb_strerror(static_cast<libusb_error>(m_error));
#else
  return "__LIBUSB__ not defined";
#endif
}

bool GetStringDescriptor(libusb_device_handle* dev_handle, uint8_t desc_index, std::string* out)
{
#if defined(__LIBUSB__)
  struct StringDescriptor
  {
    u8 length;
    u8 descriptor_type;
    char16_t data[127];
  };

  StringDescriptor buffer{};

  // Reading lang ID 0 returns a list of lang IDs.
  const auto lang_id_result = libusb_get_string_descriptor(
      dev_handle, desc_index, 0, reinterpret_cast<unsigned char*>(&buffer), 4);

  if (lang_id_result != 4 || buffer.length < 4 || buffer.descriptor_type != LIBUSB_DT_STRING)
  {
    ERROR_LOG(IOS_USB, "libusb_get_string_descriptor(desc_index=%d, lang_id=0) result:%d",
              static_cast<int>(desc_index), lang_id_result);
    return false;
  }

  const u16 lang_id = buffer.data[0];

  const auto str_result = libusb_get_string_descriptor(
      dev_handle, desc_index, lang_id, reinterpret_cast<unsigned char*>(&buffer), 255);

  if (str_result < 2 || buffer.length > str_result || buffer.descriptor_type != LIBUSB_DT_STRING)
  {
    ERROR_LOG(IOS_USB, "libusb_get_string_descriptor(desc_index=%d, lang_id=%u) result:%d",
              static_cast<int>(desc_index), (unsigned)lang_id, str_result);
    return false;
  }

  // The UTF-16 data size should be even and equal to the return value.
  if ((buffer.length & 1u) != 0 || buffer.length != str_result)
  {
    WARN_LOG(IOS_USB, "GetStringDescriptor: buffer.length:%u result:%d", (unsigned)buffer.length,
             str_result);
  }

  const std::size_t str_length = MAX(0, buffer.length - 2) / 2;
  // three bytes a unit at most
  char utf8[127 * 3 + 1];
  out->assign(utf8, common_utf16_to_utf8(utf8, sizeof(utf8),
                                         reinterpret_cast<const uint16_t*>(buffer.data),
                                         str_length < 127 ? str_length : 127));
  return true;
#else
  *out = "__LIBUSB__ not defined";
  return true;
#endif
}

}  // namespace LibusbUtils
