// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#if defined(__LIBUSB__)
#include <string>

#include <retro_atomic.h>

#include "Common/CommonTypes.h"

#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/BTBase.h"
#include "Core/IOS/USB/Bluetooth/LibUSBBluetoothAdapter.h"
#include "Core/IOS/USB/Bluetooth/hci.h"
#include "Core/IOS/USB/UsbTransfer.h"

struct pointer_wrap;

namespace IOS::HLE
{
enum class SyncButtonState
{
  Unpressed,
  Held,
  Pressed,
  LongPressed,
  // On a real Wii, after a long press, the button release is ignored and doesn't trigger a sync.
  Ignored,
};

typedef u8 linkkey_t[16];

class BluetoothRealDevice final : public BluetoothBaseDevice
{
public:
  BluetoothRealDevice(ios_kernel_t* ios, const char* device_name);
  ~BluetoothRealDevice();

  IPCReply Open(const OpenRequest& request);
  IPCReply Close(u32 fd);
  IPCReply IOCtlV(const IOCtlVRequest& request);
  void Update();

  void DoState(struct pointer_wrap* p);
  void TriggerSyncButtonPressedEvent() override;

private:

  LibUSBBluetoothAdapter* m_lib_usb_bt_adapter = nullptr;  // owned

  retro_atomic_int_t m_sync_button_state{}; /* a SyncButtonState; 0 is Unpressed */
  SyncButtonState GetSyncButtonState() const
  {
    return static_cast<SyncButtonState>(retro_atomic_load_acquire_int(&m_sync_button_state));
  }
  void SetSyncButtonState(SyncButtonState state)
  {
    retro_atomic_store_release_int(&m_sync_button_state, static_cast<int>(state));
  }

  // Enqueued when we observe a command to which we need to fake a reply.
  // The vendor command opcodes still to fake a reply to, oldest first
  static constexpr u32 MAX_FAKE_REPLIES = 32;
  u16 m_fake_reply_opcodes[MAX_FAKE_REPLIES] = {};
  u32 m_fake_reply_head = 0;
  u32 m_fake_reply_count = 0;

  // This stores the address of paired devices and associated link keys, sorted by address.
  // It is needed because some adapters forget all stored link keys when they are reset,
  // which breaks pairings because the Wii relies on the Bluetooth module to remember them.
  struct LinkKeyEntry
  {
    bdaddr_t bdaddr;
    linkkey_t linkkey;
  };
  static constexpr std::size_t MAX_STORED_LINK_KEYS = 64;
  LinkKeyEntry m_link_keys[MAX_STORED_LINK_KEYS];
  std::size_t m_link_key_count = 0;

  void SetLinkKey(const bdaddr_t& bdaddr, const linkkey_t& linkkey);
  void EraseLinkKey(const bdaddr_t& bdaddr);

  // Endpoints provided by the emulated software.
  // The requests waiting for an HCI event and ACL data, and these or null when there is none
  usb_transfer_t m_hci_transfer;
  usb_transfer_t m_acl_transfer;
  usb_transfer_t* m_hci_endpoint = nullptr;
  usb_transfer_t* m_acl_endpoint = nullptr;

  // Used for proper Bluetooth packet timing, especially for Wii remote speaker data.

  void TryToFillHCIEndpoint();
  void TryToFillACLEndpoint();

  // Reads an HCI event and, for adapters other than the Wii's, changes it in place
  void ProcessHCIEvent(u8* buffer, std::size_t size);

  void SendHCIResetCommand();
  void SendHCIDeleteLinkKeyCommand();
  bool SendHCIStoreLinkKeyCommand();

  void FakeVendorCommandReply(u16 opcode, const usb_transfer_t& ctrl);

  void FakeSyncButtonEvent(const usb_transfer_t& ctrl, const u8* payload, std::size_t size);
  void FakeSyncButtonPressedEvent(const usb_transfer_t& ctrl);
  void FakeSyncButtonHeldEvent(const usb_transfer_t& ctrl);

  void LoadLinkKeys();
  void SaveLinkKeys();
};
}  // namespace IOS::HLE

#else
#include "Core/IOS/USB/Bluetooth/BTStub.h"

namespace IOS::HLE
{
using BluetoothRealDevice = BluetoothStubDevice;
}  // namespace IOS::HLE
#endif

namespace IOS::HLE
{
// The running kernel's; nullptr when there is none or Bluetooth is not passed through
BluetoothRealDevice* GetBluetoothRealDevice();
}  // namespace IOS::HLE
