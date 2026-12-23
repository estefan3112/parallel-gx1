// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteReal/IOWin.h"

#include <cassert>
#include <cinttypes>
#include <cstdlib>
#include <cwchar>
#include <retro_miscellaneous.h>

#include <algorithm>
#include <bit>
#include <functional>
#include <utility>
#include <vector>

#include <windows.h>
#include <bluetoothapis.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <hidclass.h>
#include <hidsdi.h>
#include <hidsdi.h>
#include <wtypes.h>
// initguid.h must be included before devpkey.h
#include <devpkey.h>
// wtypes.h must be included before propkey.h
#include <propkey.h>

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/DynamicLibrary.h"
#include "Common/Logging/Log.h"
#include "Common/Network.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

#include "Core/HW/WiimoteCommon/DataReport.h"
#include "Core/HW/WiimoteCommon/WiimoteConstants.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"

// Create func_t function pointer type and declare a nullptr-initialized static variable of that
// type named "pfunc".
#define DYN_FUNC_DECLARE(func)                                                                     \
  typedef decltype(&func) func##_t;                                                                \
  static func##_t p##func = nullptr;

DYN_FUNC_DECLARE(HidD_GetAttributes);
DYN_FUNC_DECLARE(HidD_GetHidGuid);
DYN_FUNC_DECLARE(HidD_SetOutputReport);
DYN_FUNC_DECLARE(HidD_GetProductString);

#ifndef BLUETOOTH_SERVICE_ENABLE
// MinGW-w64 headers before 12.0 lack these, and declare the in-parameters of
// BluetoothFindFirstRadio and BluetoothSetServiceState without const. The
// pointer types follow the Windows SDK signatures.
#define BLUETOOTH_SERVICE_ENABLE 0x01
typedef BLUETOOTH_DEVICE_INFO BLUETOOTH_DEVICE_INFO_STRUCT;
using BluetoothAuthenticateDevice_t = DWORD(WINAPI*)(HWND, HANDLE, BLUETOOTH_DEVICE_INFO*, PWSTR,
                                                    ULONG);
using BluetoothFindFirstRadio_t = HBLUETOOTH_RADIO_FIND(WINAPI*)(const BLUETOOTH_FIND_RADIO_PARAMS*,
                                                                 HANDLE*);
using BluetoothSetServiceState_t = DWORD(WINAPI*)(HANDLE, const BLUETOOTH_DEVICE_INFO*, const GUID*,
                                                  DWORD);
static BluetoothAuthenticateDevice_t pBluetoothAuthenticateDevice = nullptr;
static BluetoothFindFirstRadio_t pBluetoothFindFirstRadio = nullptr;
static BluetoothSetServiceState_t pBluetoothSetServiceState = nullptr;
#else
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4995)
#endif
DYN_FUNC_DECLARE(BluetoothAuthenticateDevice);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
DYN_FUNC_DECLARE(BluetoothFindFirstRadio);
DYN_FUNC_DECLARE(BluetoothSetServiceState);
#endif
DYN_FUNC_DECLARE(BluetoothAuthenticateDeviceEx);
DYN_FUNC_DECLARE(BluetoothFindDeviceClose);
DYN_FUNC_DECLARE(BluetoothFindFirstDevice);
DYN_FUNC_DECLARE(BluetoothFindNextDevice);
DYN_FUNC_DECLARE(BluetoothFindNextRadio);
DYN_FUNC_DECLARE(BluetoothFindRadioClose);
DYN_FUNC_DECLARE(BluetoothGetRadioInfo);
DYN_FUNC_DECLARE(BluetoothRemoveDevice);
DYN_FUNC_DECLARE(BluetoothEnumerateInstalledServices);

#undef DYN_FUNC_DECLARE

namespace
{
HINSTANCE s_hid_lib = nullptr;
HINSTANCE s_bthprops_lib = nullptr;

bool s_loaded_ok = false;

#define DYN_FUNC_UNLOAD(func) p##func = nullptr;

// Attempt to load the function from the given module handle.
#define DYN_FUNC_LOAD(module, func)                                                                \
  p##func = (func##_t)::GetProcAddress(module, #func);                                             \
  if (!p##func)                                                                                    \
  {                                                                                                \
    return false;                                                                                  \
  }

bool load_hid()
{
  auto loader = [&] {
    s_hid_lib = ::LoadLibrary(_T("hid.dll"));
    if (!s_hid_lib)
    {
      return false;
    }

    DYN_FUNC_LOAD(s_hid_lib, HidD_GetHidGuid);
    DYN_FUNC_LOAD(s_hid_lib, HidD_GetAttributes);
    DYN_FUNC_LOAD(s_hid_lib, HidD_SetOutputReport);
    DYN_FUNC_LOAD(s_hid_lib, HidD_GetProductString);

    return true;
  };

  bool loaded_ok = loader();

  if (!loaded_ok)
  {
    DYN_FUNC_UNLOAD(HidD_GetHidGuid);
    DYN_FUNC_UNLOAD(HidD_GetAttributes);
    DYN_FUNC_UNLOAD(HidD_SetOutputReport);
    DYN_FUNC_UNLOAD(HidD_GetProductString);

    if (s_hid_lib)
    {
      ::FreeLibrary(s_hid_lib);
      s_hid_lib = nullptr;
    }
  }

  return loaded_ok;
}

bool load_bthprops()
{
  auto loader = [&] {
    s_bthprops_lib = ::LoadLibrary(_T("bthprops.cpl"));
    if (!s_bthprops_lib)
    {
      return false;
    }

    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindDeviceClose);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindFirstDevice);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindFirstRadio);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindNextDevice);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindNextRadio);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothFindRadioClose);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothGetRadioInfo);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothRemoveDevice);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothSetServiceState);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothAuthenticateDevice);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothAuthenticateDeviceEx);
    DYN_FUNC_LOAD(s_bthprops_lib, BluetoothEnumerateInstalledServices);

    return true;
  };

  bool loaded_ok = loader();

  if (!loaded_ok)
  {
    DYN_FUNC_UNLOAD(BluetoothFindDeviceClose);
    DYN_FUNC_UNLOAD(BluetoothFindFirstDevice);
    DYN_FUNC_UNLOAD(BluetoothFindFirstRadio);
    DYN_FUNC_UNLOAD(BluetoothFindNextDevice);
    DYN_FUNC_UNLOAD(BluetoothFindNextRadio);
    DYN_FUNC_UNLOAD(BluetoothFindRadioClose);
    DYN_FUNC_UNLOAD(BluetoothGetRadioInfo);
    DYN_FUNC_UNLOAD(BluetoothRemoveDevice);
    DYN_FUNC_UNLOAD(BluetoothSetServiceState);
    DYN_FUNC_UNLOAD(BluetoothAuthenticateDeviceEx);
    DYN_FUNC_UNLOAD(BluetoothEnumerateInstalledServices);

    if (s_bthprops_lib)
    {
      ::FreeLibrary(s_bthprops_lib);
      s_bthprops_lib = nullptr;
    }
  }

  return loaded_ok;
}

#undef DYN_FUNC_LOAD
#undef DYN_FUNC_UNLOAD

void init_lib()
{
  if (common_is_uwp())
    return;

  static bool initialized = false;
  static common_dynamic_library_t bt_api_lib;

  if (!initialized)
  {
    // Only try once
    initialized = true;

    // After these calls, we know all dynamically loaded APIs will either all be valid or
    // all nullptr.
    if (!load_hid() || !load_bthprops())
    {
      NOTICE_LOG(WIIMOTE, "Failed to load Bluetooth support libraries, Wiimotes will not function");
      return;
    }

    // Try to incref on this dll to prevent it being reloaded continuously (caused by
    // BluetoothFindFirstRadio)
    common_dynamic_library_open(&bt_api_lib, "BluetoothApis.dll");

    s_loaded_ok = true;
  }
}
}  // Anonymous namespace

#ifdef _MSC_VER
#pragma comment(lib, "Bthprops.lib")
#endif

#if defined(__MINGW64_VERSION_MAJOR) && __MINGW64_VERSION_MAJOR < 13
static const PROPERTYKEY PKEY_Devices_Aep_AepId = {
    { 0x3b2ce006, 0x5e61, 0x4fde, { 0xba, 0xb8, 0x9b, 0x8a, 0xac, 0x9b, 0x26, 0xdf } }, 8
};
#endif

namespace WiimoteReal
{
constexpr u8 DEFAULT_INQUIRY_LENGTH = 3;

enum class EnumerationControl : bool
{
  Stop,
  Continue,
};

// Use inquiry_length of 0 to enumerate known devices.
void EnumerateBluetoothWiimotes(u8 inquiry_length, auto&& enumeration_callback)
{
  EnumerateBluetoothDevices(inquiry_length,
                            [&](HANDLE radio_handle, const auto& radio_info, auto* btdi) {
                              // Does it have an RVL- name?
                              const std::string name = common_wchar_to_utf8_text(btdi->szName).str;
                              if (!IsValidDeviceName(name))
                                return EnumerationControl::Continue;

                              return enumeration_callback(radio_handle, radio_info, btdi);
                            });
}

enum class AuthenticationMethod : bool
{
  OneTwo,
  SyncButton,
};

// BluetoothAuthenticateDevice is marked as deprecated.
// BluetoothAuthenticateDeviceEx requires a bunch of rigmarole.. maybe some other day.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4995)
#endif
static bool AuthenticateWiimote(HANDLE radio_handle, const BLUETOOTH_RADIO_INFO& radio_info,
                                BLUETOOTH_DEVICE_INFO_STRUCT* btdi,
                                AuthenticationMethod auth_method)
{
  if (!s_loaded_ok)
    return false;

  // When pressing the sync button, the remote expects the host's address as the pass key.
  // When pressing 1+2 it expects its own address.
  // I'm not sure if there is a convenient way to determine which one the remote wants?
  // And using the wrong method makes Windows immediately disconnect the remote..
  const auto& bdaddr_to_use =
      (auth_method == AuthenticationMethod::SyncButton) ? radio_info.address : btdi->Address;

  // The Bluetooth device address is stored in the typical order (reverse of display order).
  WCHAR pass_key[sizeof(bdaddr_to_use.rgBytes)];
  std::ranges::copy(bdaddr_to_use.rgBytes, pass_key);

  const DWORD auth_result = pBluetoothAuthenticateDevice(nullptr, radio_handle, btdi, pass_key,
                                                         ULONG(ARRAY_SIZE(pass_key)));
  if (ERROR_SUCCESS != auth_result)
  {
    // FYI: Tends to fail with ERROR_NO_MORE_ITEMS or ERROR_GEN_FAILURE.
    ERROR_LOG(WIIMOTE, "BluetoothAuthenticateDevice failed: %" PRIu64, (u64)auth_result);
    return false;
  }

  // Apparently must be done to make the remote remember the pairing.
  DWORD pc_services{};
  const DWORD services_result =
      pBluetoothEnumerateInstalledServices(radio_handle, btdi, &pc_services, nullptr);
  if (services_result != ERROR_SUCCESS && services_result != ERROR_MORE_DATA)
  {
    ERROR_LOG(WIIMOTE, "BluetoothEnumerateInstalledServices failed: %" PRIu64,
              (u64)services_result);
    return false;
  }

  return true;
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

static bool GetDeviceInfo(const WCHAR* hid_iface, usb_device_id_t* info)
{
  if (!s_loaded_ok)
    return false;

  // libusb opens without read/write access to get attributes, so we'll do that too.
  constexpr auto open_access = 0;
  constexpr auto open_flags = FILE_SHARE_READ | FILE_SHARE_WRITE;
  const auto dev_handle = CreateFile(hid_iface, open_access, open_flags, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OVERLAPPED, nullptr);
  if (dev_handle == INVALID_HANDLE_VALUE)
  {
    WARN_LOG(WIIMOTE, "CreateFile");
    return false;
  }

  HIDD_ATTRIBUTES attributes{.Size = sizeof(attributes)};
  const bool got_attributes = pHidD_GetAttributes(dev_handle, &attributes);
  CloseHandle(dev_handle);
  if (!got_attributes)
  {
    ERROR_LOG(WIIMOTE, "HidD_GetAttributes");
    return false;
  }

  *info = usb_device_id_t{attributes.VendorID, attributes.ProductID};
  return true;
}

static bool GetInst(const WCHAR* hid_iface, DEVINST* dev_inst)
{
  WCHAR dev_inst_id[COMMON_WIN_DEVICE_STRING_LEN];
  if (!common_win_device_interface_string_property(hid_iface, &DEVPKEY_Device_InstanceId,
                                                   dev_inst_id, ARRAY_SIZE(dev_inst_id)))
    return false;

  constexpr ULONG locate_flags = CM_LOCATE_DEVNODE_NORMAL;
  *dev_inst = {};
  if (CM_Locate_DevNode(dev_inst, dev_inst_id, locate_flags) != CR_SUCCESS)
  {
    ERROR_LOG(WIIMOTE, "CM_Locate_DevNode");
    return false;
  }

  return true;
}

static bool GetParentInst(DEVINST dev_inst, DEVINST* parent_inst)
{
  *parent_inst = {};
  if (CM_Get_Parent(parent_inst, dev_inst, 0) != CR_SUCCESS)
  {
    ERROR_LOG(WIIMOTE, "CM_Get_Parent");
    return false;
  }

  return true;
}

static bool GetBluetoothName(DEVINST dev_inst, std::string* name)
{
  // Association Endpoint ID.
  const auto aep_id_key = std::bit_cast<DEVPROPKEY>(PKEY_Devices_Aep_AepId);

  // This provides a string like "Bluetooth#Bluetoothbc:fc:e7:2d:83:72-d8:6b:f7:32:db:46".
  WCHAR aep_id[COMMON_WIN_DEVICE_STRING_LEN];
  if (!common_win_devnode_string_property(dev_inst, &aep_id_key, aep_id, ARRAY_SIZE(aep_id)))
    return false;

  // Traverse all siblings and find the "Bluetooth" class device with a matching AepID.
  DEVINST parent_inst;
  if (!GetParentInst(dev_inst, &parent_inst))
    return false;

  DEVINST child;
  if (CM_Get_Child(&child, parent_inst, 0) != CR_SUCCESS)
    return false;

  while (true)
  {
    WCHAR property[COMMON_WIN_DEVICE_STRING_LEN];
    if (common_win_devnode_string_property(child, &DEVPKEY_Device_Class, property,
                                           ARRAY_SIZE(property)) &&
        !wcscmp(property, L"Bluetooth") &&
        common_win_devnode_string_property(child, &aep_id_key, property,
                                           ARRAY_SIZE(property)) &&
        !wcscmp(property, aep_id))
    {
      if (!common_win_devnode_string_property(child, &DEVPKEY_NAME, property,
                                              ARRAY_SIZE(property)))
        return false;
      char utf8[COMMON_WIN_DEVICE_STRING_LEN * 3 + 1];
      common_wchar_to_utf8(utf8, sizeof(utf8), property, wcslen(property));
      *name = utf8;
      return true;
    }

    if (CM_Get_Sibling(&child, child, 0) != CR_SUCCESS)
      return false;
  }
}

void EnumerateRadios(std::invocable<HANDLE> auto&& enumeration_callback)
{
  if (!s_loaded_ok)
    return;

  constexpr BLUETOOTH_FIND_RADIO_PARAMS radio_params{
      .dwSize = sizeof(radio_params),
  };

  HANDLE radio_handle{};
  const auto find_radio = pBluetoothFindFirstRadio(&radio_params, &radio_handle);
  if (find_radio == nullptr)
  {
    ERROR_LOG(WIIMOTE, "BluetoothFindFirstRadio: %s", common_last_error_string().str);
    return;
  }

  while (true)
  {
    // Each radio's handle is closed once the next one is found, or the search ends.
    const HANDLE radio = radio_handle;
    const bool stop = enumeration_callback(radio) == EnumerationControl::Stop ||
                      !pBluetoothFindNextRadio(find_radio, &radio_handle);
    CloseHandle(radio);
    if (stop)
      break;
  }
  pBluetoothFindRadioClose(find_radio);
}

// Use inquiry_length of 0 to enumerate known devices.
void EnumerateBluetoothDevices(u8 inquiry_length, auto&& enumeration_callback)
{
  if (!s_loaded_ok)
    return;

  BLUETOOTH_DEVICE_SEARCH_PARAMS search_params{
      .dwSize = sizeof(search_params),
      .fReturnAuthenticated = true,
      .fReturnRemembered = true,
      .fReturnUnknown = true,
      .fReturnConnected = true,
      .fIssueInquiry = inquiry_length > 0,
      .cTimeoutMultiplier = inquiry_length,
  };

  EnumerateRadios([&](HANDLE radio_handle) {
    BLUETOOTH_RADIO_INFO radio_info{.dwSize = sizeof(radio_info)};
    if (pBluetoothGetRadioInfo(radio_handle, &radio_info) != ERROR_SUCCESS)
    {
      ERROR_LOG(WIIMOTE, "BluetoothGetRadioInfo");
      return EnumerationControl::Continue;
    }

    search_params.hRadio = radio_handle;

    BLUETOOTH_DEVICE_INFO btdi{.dwSize = sizeof(btdi)};
    const auto find_device = pBluetoothFindFirstDevice(&search_params, &btdi);
    if (find_device == nullptr)
    {
      const auto find_device_error = GetLastError();
      if (find_device_error != ERROR_NO_MORE_ITEMS)
      {
        ERROR_LOG(WIIMOTE, "BluetoothFindFirstDevice: %s",
                  common_win32_error_string(find_device_error).str);
      }
      return EnumerationControl::Continue;
    }

    while (true)
    {
      if (enumeration_callback(radio_handle, radio_info, &btdi) == EnumerationControl::Stop)
        break;

      if (!pBluetoothFindNextDevice(find_device, &btdi))
        break;
    }
    pBluetoothFindDeviceClose(find_device);
    return EnumerationControl::Continue;
  });
}

u32 RemoveWiimoteBluetoothDevices(std::invocable<BLUETOOTH_DEVICE_INFO> auto&& should_remove_filter)
{
  if (!s_loaded_ok)
    return 0;

  u32 remove_count = 0;
  EnumerateBluetoothWiimotes(0, [&](HANDLE radio_handle, const auto& radio_info, auto* btdi) {
    if (!std::invoke(should_remove_filter, *btdi))
      return EnumerationControl::Continue;

    NOTICE_LOG(WIIMOTE, "Removing Wiimote device.");

    const auto remove_device_result = pBluetoothRemoveDevice(&btdi->Address);
    if (remove_device_result != ERROR_SUCCESS)
    {
      ERROR_LOG(WIIMOTE, "BluetoothRemoveDevice failed: %" PRIu64, (u64)remove_device_result);
      return EnumerationControl::Continue;
    }

    ++remove_count;
    return EnumerationControl::Continue;
  });

  return remove_count;
}

// Windows is problematic with remembering disconnected Wii remotes.
// If they are authenticated, the remote can reestablish the connection with any button.
// If they are *not* authenticated there's apparently no feasible way to reconnect them.
// We remove these problematic remembered devices so we can reconnect them.
// Otherwise, the user would need to manually deleting the device in control panel.
static u32 RemoveUnusableWiimoteBluetoothDevices()
{
  return RemoveWiimoteBluetoothDevices([](const BLUETOOTH_DEVICE_INFO& btdi) {
    return btdi.fRemembered && !btdi.fConnected && !btdi.fAuthenticated;
  });
}

// auth_method null to pair without authenticating
static u32 DiscoverAndPairWiimotes(u8 inquiry_length,
                                   const AuthenticationMethod* auth_method = nullptr)
{
  if (!s_loaded_ok)
    return 0;

  u32 success_count = 0;
  EnumerateBluetoothWiimotes(
      inquiry_length, [&](HANDLE radio_handle, const auto& radio_info, auto* btdi) {
        if (btdi->fConnected)
          return EnumerationControl::Continue;

        const std::string name = common_wchar_to_utf8_text(btdi->szName).str;
        INFO_LOG(WIIMOTE, "Found Bluetooth device with name: %s", name.c_str());

        if (!btdi->fAuthenticated && auth_method)
        {
          INFO_LOG(WIIMOTE, "Authenticating Wiimote");
          AuthenticateWiimote(radio_handle, radio_info, btdi, *auth_method);
        }

        INFO_LOG(WIIMOTE, "Enabling HID service on Wiimote");
        const auto service_state_result = pBluetoothSetServiceState(
            radio_handle, btdi, &HumanInterfaceDeviceServiceClass_UUID, BLUETOOTH_SERVICE_ENABLE);
        if (service_state_result != ERROR_SUCCESS)
        {
          // FYI: Tends to fail with ERROR_INVALID_PARAMETER.
          ERROR_LOG(WIIMOTE, "BluetoothSetServiceState failed: %" PRIu64,
                    (u64)service_state_result);
          return EnumerationControl::Continue;
        }

        ++success_count;
        return EnumerationControl::Continue;
      });

  return success_count;
}

void WiimoteScannerWindows::FindAndAuthenticateWiimotes()
{
  // The sync button method conveniently makes remotes seek reconnection on button press.
  // I think the 1+2 method is effectively pointless?
  static constexpr auto auth_method = AuthenticationMethod::SyncButton;

  // Windows isn't so cooperative. This helps one button click actually able to pair a remote.
  constexpr int ITERATION_COUNT = 3;

  RemoveUnusableWiimoteBluetoothDevices();

  auto pair_count = 0;
  for (int i = 0; i != ITERATION_COUNT; ++i)
    pair_count += DiscoverAndPairWiimotes(DEFAULT_INQUIRY_LENGTH, &auth_method);

  NOTICE_LOG(WIIMOTE, "Successfully paired Wiimotes: %d", pair_count);
}

void WiimoteScannerWindows::RemoveRememberedWiimotes()
{
  const auto forget_count = RemoveWiimoteBluetoothDevices(&BLUETOOTH_DEVICE_INFO::fRemembered);
  NOTICE_LOG(WIIMOTE, "Removed remembered Wiimotes: %u", forget_count);
}

// user is the scanner's m_devices_changed
static void OnDevicesChanged(void* user, enum common_win_device_event)
{
  retro_atomic_store_release_int(static_cast<retro_atomic_int_t*>(user), 1);
}

WiimoteScannerWindows::WiimoteScannerWindows()
{
  init_lib();

  common_win_device_change_register(&m_device_change_notification, OnDevicesChanged,
                                    &m_devices_changed);
}

WiimoteScannerWindows::~WiimoteScannerWindows()
{
  common_win_device_change_unregister(&m_device_change_notification);
}

void WiimoteScannerWindows::Update()
{
}

// See http://wiibrew.org/wiki/Wiimote for the Report IDs and its sizes
static size_t GetReportSize(u8 rid)
{
  using namespace WiimoteCommon;

  switch (const auto report_id = static_cast<InputReportID>(rid))
  {
  case InputReportID::Status:
    return sizeof(InputReportStatus);
  case InputReportID::ReadDataReply:
    return sizeof(InputReportReadDataReply);
  case InputReportID::Ack:
    return sizeof(InputReportAck);
  default:
    if (DataReportBuilder::IsValidMode(report_id))
      return MakeDataReportManipulator(report_id, nullptr).GetDataSize();
    else
      return 0;
  }
}

WiimoteWindows::WiimoteWindows(std::wstring hid_iface) : m_hid_iface{std::move(hid_iface)}
{
  constexpr bool manual_reset = false;
  constexpr bool initial_state = false;
  m_hid_overlap_read.hEvent = CreateEvent(nullptr, manual_reset, initial_state, nullptr);
  m_hid_overlap_write.hEvent = CreateEvent(nullptr, manual_reset, initial_state, nullptr);
  m_wakeup_event = CreateEvent(nullptr, manual_reset, initial_state, nullptr);
}

WiimoteWindows::~WiimoteWindows()
{
  Shutdown();
  CloseHandle(m_hid_overlap_read.hEvent);
  CloseHandle(m_hid_overlap_write.hEvent);
  CloseHandle(m_wakeup_event);
}

bool WiimoteWindows::ConnectInternal()
{
  if (IsConnected())
    return true;

  // TODO: Try without shared? Would that stop Steam from messing with things?
  constexpr auto open_flags = FILE_SHARE_READ | FILE_SHARE_WRITE;
  m_dev_handle = CreateFile(m_hid_iface.c_str(), GENERIC_READ | GENERIC_WRITE, open_flags, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);

  if (m_dev_handle == INVALID_HANDLE_VALUE)
    return false;

  // Note: Windows keeps devices around for disconnected Wii remotes.
  //
  // Windows 11 Microsoft Bluetooth stack behavior:
  // Even minutes after a disconnect, CreateFile will succeed and reads will just time out.
  // But the first write will immediately fail with ERROR_OPERATION_ABORTED.
  // After that write the interface seems to properly enumerate as not present.
  //
  // The Mayflash DolphinBar behaves similarly, but CreateFile always succeeds.
  // And write attempts immediately produce ERROR_GEN_FAILURE.
  //
  // TLDR: We need to do a write to see if a Wii remote is actually connected.

  // Attempt a write. We don't care about the response right now.
  u8 const req_status_report[] = {u8(WiimoteCommon::OutputReportID::RequestStatus), 0};
  const auto write_result = OverlappedWrite(req_status_report, sizeof(req_status_report));

  if (write_result <= 0)
  {
    CloseHandle(std::exchange(m_dev_handle, nullptr));
    return false;
  }

  retro_atomic_store_relaxed_int(&m_is_connected, 1);
  return true;
}

void WiimoteWindows::DisconnectInternal()
{
  if (!IsConnected())
    return;

  retro_atomic_store_relaxed_int(&m_is_connected, 0);
  CloseHandle(std::exchange(m_dev_handle, nullptr));
}

std::string WiimoteWindows::GetId() const
{
  return common_wchar_to_utf8_text(m_hid_iface.c_str()).str;
}

bool WiimoteWindows::IsConnected() const
{
  return retro_atomic_load_relaxed_int(&m_is_connected) != 0;
}

int WiimoteWindows::OverlappedRead(u8* data, DWORD size)
{
  DWORD bytes_read = 0;
  if (ReadFile(m_dev_handle, data, size, &bytes_read, &m_hid_overlap_read))
    return bytes_read;

  auto const read_error = GetLastError();
  if (ERROR_IO_PENDING != read_error)
  {
    ERROR_LOG(WIIMOTE, "ReadFile on Wiimote %d: %s", m_index + 1,
              common_win32_error_string(read_error).str);
    return 0;
  }

  // Wait for either our wakeup event or the above I/O operation.
  const HANDLE objs[2]{m_wakeup_event, m_hid_overlap_read.hEvent};
  constexpr bool wait_for_all = false;
  const auto wait_result =
      WaitForMultipleObjects(DWORD(ARRAY_SIZE(objs)), objs, wait_for_all, WIIMOTE_DEFAULT_TIMEOUT);
  bool io_pending = true;
  switch (wait_result)
  {
  case WAIT_OBJECT_0:
    // Handle IOWakeup.
    DEBUG_LOG(WIIMOTE, "IOWakeup");
    break;
  case WAIT_OBJECT_0 + 1:
    // The I/O operation is complete.
    io_pending = false;
    break;
  case WAIT_TIMEOUT:
    DEBUG_LOG(WIIMOTE, "OverlappedRead: WAIT_TIMEOUT");
    break;
  default:
    ERROR_LOG(WIIMOTE, "OverlappedRead WaitForMultipleObjects: %s", common_last_error_string().str);
    break;
  }

  if (io_pending)
    CancelIo(m_dev_handle);

  // Once here, either the I/O is ready or being cancelled from just above.
  if (GetOverlappedResult(m_dev_handle, &m_hid_overlap_read, &bytes_read, io_pending))
    return bytes_read;

  const auto overlapped_error = GetLastError();

  // This is okay. It happens on read timeout or IOWakeup.
  if (overlapped_error == ERROR_OPERATION_ABORTED)
    return -1;

  DEBUG_LOG(WIIMOTE, "GetOverlappedResult: %s", common_win32_error_string(overlapped_error).str);
  return 0;
}

// positive = read packet
// negative = didn't read packet
// zero = error
int WiimoteWindows::IORead(u8* buf)
{
  // We need to prepend an HID Profile byte that Windows doesn't include.
  constexpr u8 HID_DATA_INPUT = 0xa1;
  buf[0] = HID_DATA_INPUT;

  const auto read_result = OverlappedRead(buf + 1, MAX_PAYLOAD - 1);

  DEBUG_LOG(WIIMOTE, "OverlappedRead bytes: %d", read_result);

  if (read_result <= 0)
    return read_result;

  // ReadFile will always return 22 bytes read.
  // So we need to calculate the actual report size by its report ID.
  const u8 report_id = buf[1];
  const auto report_size = static_cast<DWORD>(GetReportSize(report_id));

  if (report_size == 0)
  {
    ERROR_LOG(WIIMOTE, "Received unknown report on Wiimote %d: 0x%02x", m_index + 1,
              (unsigned)report_id);
    return -1;
  }

  return sizeof(HID_DATA_INPUT) + sizeof(report_id) + report_size;
}

void WiimoteWindows::IOWakeup()
{
  SetEvent(m_wakeup_event);
}

int WiimoteWindows::OverlappedWrite(const u8* data, DWORD size)
{
  DWORD bytes_written = 0;
  if (WriteFile(m_dev_handle, data, size, &bytes_written, &m_hid_overlap_write))
    return bytes_written;

  auto const write_error = GetLastError();
  if (ERROR_IO_PENDING != write_error)
  {
    ERROR_LOG(WIIMOTE, "WriteFile on Wiimote %d: %s", m_index + 1,
              common_win32_error_string(write_error).str);
    return 0;
  }

  const auto wait_result = WaitForSingleObject(m_hid_overlap_write.hEvent, WIIMOTE_DEFAULT_TIMEOUT);

  bool io_pending = true;
  switch (wait_result)
  {
  case WAIT_OBJECT_0:
    // The I/O operation is complete.
    io_pending = false;
    break;
  default:
    ERROR_LOG(WIIMOTE, "OverlappedWrite WaitForSingleObject: %s", common_last_error_string().str);
    break;
  }

  if (io_pending)
    CancelIo(m_dev_handle);

  if (GetOverlappedResult(m_dev_handle, &m_hid_overlap_write, &bytes_written, io_pending))
    return bytes_written;

  // Note: DolphinBar's disconnected remotes produce ERROR_GEN_FAILURE here.
  DEBUG_LOG(WIIMOTE, "OverlappedWrite GetOverlappedResult: %s", common_last_error_string().str);
  return 0;
}

int WiimoteWindows::IOWrite(const u8* buf, size_t len)
{
  assert(len > 0);

  // Skip the HID Profile byte. Windows handles that on its own.
  const u8* const write_buffer = buf + 1;
  const DWORD bytes_to_write = DWORD(len - 1);

  const auto write_result = OverlappedWrite(write_buffer, bytes_to_write);

  DEBUG_LOG(WIIMOTE, "OverlappedWrite bytes: %d", write_result);

  return write_result;
}

static std::vector<WiimoteScannerWindows::EnumeratedWiimoteInterface> GetAllWiimoteHIDInterfaces()
{
  std::vector<WiimoteScannerWindows::EnumeratedWiimoteInterface> results;

  // Enumerate connected HID interfaces IDs.
  auto class_guid = GUID_DEVINTERFACE_HID;
  constexpr ULONG flags = CM_GET_DEVICE_INTERFACE_LIST_PRESENT;

  WCHAR* const hid_ifaces = common_win_device_interface_list(&class_guid, nullptr, flags);
  for (WCHAR* hid_iface = hid_ifaces; hid_iface && *hid_iface; hid_iface += wcslen(hid_iface) + 1)
  {
    DEBUG_LOG(WIIMOTE, "Found HID interface.");

    DEVINST inst, parent_inst;
    const bool has_parent_inst = GetInst(hid_iface, &inst) && GetParentInst(inst, &parent_inst);

    // This provides a proper name like "Nintendo RVL-CNT-01" or "Nintendo RVL-WBC-01".
    std::string bluetooth_name;
    const bool has_bluetooth_name =
        has_parent_inst && GetBluetoothName(parent_inst, &bluetooth_name);
    DEBUG_LOG(WIIMOTE, " BluetoothName: %s",
              has_bluetooth_name ? bluetooth_name.c_str() : "<error>");

    // For some reason, a Balance Board `BusReportedDeviceDesc` is "Nintendo RVL-CNT-01".
    std::string device_description;
    WCHAR device_description_wide[COMMON_WIN_DEVICE_STRING_LEN];
    const bool has_device_description =
        has_parent_inst &&
        common_win_devnode_string_property(parent_inst, &DEVPKEY_Device_BusReportedDeviceDesc,
                                           device_description_wide,
                                           ARRAY_SIZE(device_description_wide));
    if (has_device_description)
    {
      char utf8[COMMON_WIN_DEVICE_STRING_LEN * 3 + 1];
      common_wchar_to_utf8(utf8, sizeof(utf8), device_description_wide,
                           wcslen(device_description_wide));
      device_description = utf8;
    }
    DEBUG_LOG(WIIMOTE, " BusReportedDeviceDesc: %s",
              has_device_description ? device_description.c_str() : "<error>");

    // Mayflash has confirmed in email that every revision of the DolphinBar
    //  advertises this descriptor and a VID:PID of 057e:0306.
    constexpr auto dolphinbar_device_description = "Mayflash Wiimote PC Adapter";

    // TODO: If we wanted to be fancy,
    //  it might be possible to determine which "slot" of the DolphinBar this is.
    // It really ultimately doesn't matter, but it could keep the
    //  player LEDs consistent after the DolphinBar assigns them.
    // Alternatively, it might be easier to just request a status report
    //  to read back the current LED state.

    // Sometimes we can determine this from the device description.
    bool balance_board_known = false;
    bool is_balance_board = false;

    bool is_relevant_description = false;
    if (has_bluetooth_name)
    {
      if (IsWiimoteName(bluetooth_name))
      {
        is_relevant_description = true;
        balance_board_known = true;
        is_balance_board = false;
      }
      else if (IsBalanceBoardName(bluetooth_name))
      {
        is_relevant_description = true;
        balance_board_known = true;
        is_balance_board = true;
      }
    }
    else if (has_device_description && (device_description == dolphinbar_device_description ||
                                        IsValidDeviceName(device_description)))
    {
      is_relevant_description = true;
    }

    // Whelp, if the description didn't match, let's check the VID/PID ?
    // This is potentially unnecessary. Checking the description should be enough.
    // FYI: I think some off brand Wii remotes have different IDs.
    // IIRC: They all do spoof the description because the Wii only checks that.
    if (!is_relevant_description)
    {
      usb_device_id_t dev_info;
      if (!GetDeviceInfo(hid_iface, &dev_info))
        continue;

      DEBUG_LOG(WIIMOTE, "HID VID/PID: %04x:%04x", (unsigned)dev_info.vid, (unsigned)dev_info.pid);

      if (!IsKnownDeviceId(dev_info))
        continue;
    }

    // Once here, we are confident that this is a Wii device.
    results.push_back({hid_iface, balance_board_known, is_balance_board});
  }
  std::free(hid_ifaces);

  return results;
}

void WiimoteScannerWindows::FindWiimoteHIDDevices(FoundFn found, void* user)
{
  if (retro_atomic_exchange_int(&m_devices_changed, 0))
  {
    m_wiimote_hid_interfaces = GetAllWiimoteHIDInterfaces();
    INFO_LOG(WIIMOTE, "Found %" PRIu64 " HID interface(s).", (u64)m_wiimote_hid_interfaces.size());
  }

  for (auto& [hid_iface, balance_board_known, is_balance_board] : m_wiimote_hid_interfaces)
  {
    // Are we already using this device?
    if (!IsNewWiimote(common_wchar_to_utf8_text(hid_iface.c_str()).str))
      continue;

    DEBUG_LOG(WIIMOTE, "Creating WiimoteWindows");

    WiimoteWindows* const wiimote = new WiimoteWindows(hid_iface);
    if (!wiimote->ConnectInternal())
    {
      // This happens frequently.
      // Windows and DolphinBar both expose interfaces for non-connected Wii Remotes.
      DEBUG_LOG(WIIMOTE, "ConnectInternal failed");
      delete wiimote;
      continue;
    }

    // If we didn't learn it from the name, run the balance board extension check.
    if (!balance_board_known)
    {
      is_balance_board = wiimote->IsBalanceBoard();
      balance_board_known = true;
    }

    found(user, wiimote, is_balance_board);
  }
}

void WiimoteScannerWindows::FindNewWiimotes(FoundFn found, void* user)
{
  // Ideally we'd only enumerate the radios once.
  RemoveUnusableWiimoteBluetoothDevices();
  DiscoverAndPairWiimotes(DEFAULT_INQUIRY_LENGTH);

  FindWiimoteHIDDevices(found, user);
}

void WiimoteScannerWindows::FindAttachedWiimotes(FoundFn found, void* user)
{
  FindWiimoteHIDDevices(found, user);
}

}  // namespace WiimoteReal
