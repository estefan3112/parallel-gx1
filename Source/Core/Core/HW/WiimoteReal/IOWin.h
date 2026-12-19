// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#ifdef _WIN32
#include <windows.h>

#include <vector>

#include "Common/SocketContext.h"
#include "Common/WindowsDevice.h"

#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/USBUtils.h"

namespace WiimoteReal
{
class WiimoteScannerWindows;

class WiimoteWindows final : public Wiimote
{
  friend WiimoteScannerWindows;

public:
  WiimoteWindows(std::wstring hid_iface);
  ~WiimoteWindows() override;
  std::string GetId() const override;

protected:
  bool ConnectInternal() override;
  void DisconnectInternal() override;
  bool IsConnected() const override;
  void IOWakeup() override;
  int IORead(u8* buf) override;
  int IOWrite(u8 const* buf, size_t len) override;

private:
  // These return 0 on error. -1 on no data.
  int OverlappedRead(u8* data, DWORD size);
  int OverlappedWrite(const u8* data, DWORD size);

  const std::wstring m_hid_iface;

  HANDLE m_dev_handle{INVALID_HANDLE_VALUE};
  HANDLE m_wakeup_event{INVALID_HANDLE_VALUE};

  OVERLAPPED m_hid_overlap_read{};
  OVERLAPPED m_hid_overlap_write{};

  retro_atomic_int_t m_is_connected{};
};

class WiimoteScannerWindows final : public WiimoteScannerBackend
{
public:
  struct EnumeratedWiimoteInterface
  {
    std::wstring hid_iface;
    // Whether is_balance_board is known, from the name or from asking the remote
    bool balance_board_known;
    bool is_balance_board;
  };

  WiimoteScannerWindows();
  ~WiimoteScannerWindows() override;

  void FindNewWiimotes(FoundFn found, void* user) override;
  void FindAttachedWiimotes(FoundFn found, void* user) override;

  void Update() override;
  void RequestStopSearching() override {}

  static void FindAndAuthenticateWiimotes();
  static void RemoveRememberedWiimotes();

private:
  void FindWiimoteHIDDevices(FoundFn found, void* user);

  // This vector is updated after we receive a device change notification.
  std::vector<EnumeratedWiimoteInterface> m_wiimote_hid_interfaces;
  retro_atomic_int_t m_devices_changed{1};

  common_win_device_change_t m_device_change_notification{};
};
}  // namespace WiimoteReal

#endif
