// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Bluetooth/BTReal.h"

#include <cassert>

#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include <cstdio>

#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Common/ValueText.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/USB/Host.h"
#include "Core/System.h"

namespace IOS::HLE
{

BluetoothRealDevice::BluetoothRealDevice(EmulationKernel& ios, const char* device_name)
    : BluetoothBaseDevice(ios, device_name)
{
  LoadLinkKeys();
}

BluetoothRealDevice::~BluetoothRealDevice()
{
  SaveLinkKeys();
  delete m_hci_endpoint;
  delete m_acl_endpoint;
  delete m_lib_usb_bt_adapter;
}

// The message waiting on a request, kept as the request's address, 0 for none
template <typename T>
static void DoStateForMessage(EmulationKernel& ios, pointer_wrap_t* p, T*& message)
{
  u32 request_address = (message != nullptr) ? message->ios_request.address : 0;
  POINTER_WRAP_DO(p, request_address);
  if (request_address != 0)
  {
    IOCtlVRequest request{ios.GetSystem(), request_address};
    delete message;
    message = new T(ios, request);
  }
}

IPCReply BluetoothRealDevice::Open(const OpenRequest& request)
{
  delete m_lib_usb_bt_adapter;
  m_lib_usb_bt_adapter = new LibUSBBluetoothAdapter();

  return Device::Open(request);
}

IPCReply BluetoothRealDevice::Close(u32 fd)
{
  delete m_hci_endpoint;
  m_hci_endpoint = nullptr;
  delete m_acl_endpoint;
  m_acl_endpoint = nullptr;

  m_fake_reply_head = 0;
  m_fake_reply_count = 0;

  // FYI: LibUSBBluetoothAdapter destruction will attempt to wait for command completion.
  SendHCIResetCommand();

  delete m_lib_usb_bt_adapter;
  m_lib_usb_bt_adapter = nullptr;

  return Device::Close(fd);
}

IPCReply BluetoothRealDevice::IOCtlV(const IOCtlVRequest& request)
{
  switch (request.request)
  {
  // HCI commands to the Bluetooth adapter
  case USB::IOCTLV_USBV0_CTRLMSG:
  {
    auto& memory = GetSystem().GetMemory();

    const USB::V0CtrlMessage ctrl(GetEmulationKernel(), request);
    const USB::V0CtrlMessage* const cmd = &ctrl;
    const u16 opcode = common_swap16(mem_read_u16(&memory, cmd->data_address));
    if (!m_lib_usb_bt_adapter->IsWiiBTModule() && (opcode == 0xFC4C || opcode == 0xFC4F))
    {
      if (m_fake_reply_count < MAX_FAKE_REPLIES)
      {
        m_fake_reply_opcodes[(m_fake_reply_head + m_fake_reply_count) % MAX_FAKE_REPLIES] = opcode;
        m_fake_reply_count++;
      }
      else
      {
        ERROR_LOG(IOS_WIIMOTE, "Too many vendor commands awaiting a reply");
      }
    }
    else
    {
      if (opcode == HCI_CMD_DELETE_STORED_LINK_KEY)
      {
        INFO_LOG(IOS_WIIMOTE, "HCI_CMD_DELETE_STORED_LINK_KEY");

        // Delete link key(s) from our own link key storage when the game tells the adapter to
        hci_delete_stored_link_key_cp delete_cmd;
        mem_copy_from_emu(&memory, &delete_cmd, cmd->data_address, sizeof(delete_cmd));

        if (delete_cmd.delete_all != 0)
          m_link_key_count = 0;
        else
          EraseLinkKey(delete_cmd.bdaddr);
      }
      else if (opcode == HCI_CMD_SNIFF_MODE)
      {
        // FYI: This is what causes Wii Remotes to operate at 200hz instead of 100hz.
        DEBUG_LOG(IOS_WIIMOTE, "HCI_CMD_SNIFF_MODE");
      }

      // Lent from guest memory; the adapter copies it into the transfer.
      const u8* const payload = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
      if (payload)
      {
        m_lib_usb_bt_adapter->SendControlTransfer(cmd->request_type, cmd->request, cmd->value,
                                                  cmd->index, payload, cmd->length);
      }

      if (opcode == HCI_CMD_RESET)
      {
        // After the console issues HCI reset is a good place to restore our link keys.
        //  We need to do this because:
        // Some adapters apparently incorrectly delete keys on HCI reset.
        // The adapter was potentially being controlled by the host OS bluetooth stack
        //  or a Dolphin instance with different link keys.
        SendHCIDeleteLinkKeyCommand();
        SendHCIStoreLinkKeyCommand();
      }
    }
    return IPCReply{cmd->length};
  }
  // ACL data (incoming or outgoing)
  case USB::IOCTLV_USBV0_BLKMSG:
  {
    USB::V0BulkMessage* const cmd = new USB::V0BulkMessage(GetEmulationKernel(), request);
    if (cmd->endpoint == ACL_DATA_IN)
    {
      delete m_acl_endpoint;
      m_acl_endpoint = cmd;
      TryToFillACLEndpoint();
      return IPCReply::None();
    }

    auto& memory = GetSystem().GetMemory();
    const u8* const payload = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
    if (payload)
      m_lib_usb_bt_adapter->SendBulkTransfer(cmd->endpoint, payload, cmd->length);
    delete cmd;
    break;
  }
  // Incoming HCI events
  case USB::IOCTLV_USBV0_INTRMSG:
  {
    USB::V0IntrMessage* const cmd = new USB::V0IntrMessage(GetEmulationKernel(), request);
    if (cmd->endpoint == HCI_EVENT)
    {
      delete m_hci_endpoint;
      m_hci_endpoint = cmd;
      TryToFillHCIEndpoint();
      return IPCReply::None();
    }

    ERROR_LOG(IOS_WIIMOTE, "IOCTLV_USBV0_INTRMSG: Unknown endpoint: 0x%02x",
              (unsigned)cmd->endpoint);
    delete cmd;
    break;
  }
  default:
    ERROR_LOG(IOS_WIIMOTE, "IOCtlV: Unknown request: 0x%08x", request.request);
    break;
  }

  return IPCReply{IPC_SUCCESS};
}

void BluetoothRealDevice::Update()
{
  TryToFillHCIEndpoint();
  TryToFillACLEndpoint();
}

void BluetoothRealDevice::TryToFillHCIEndpoint()
{
  if (!m_hci_endpoint)
    return;

  if (GetSyncButtonState() == SyncButtonState::Pressed)
  {
    Core::DisplayMessage("Scanning for Wii Remotes");
    FakeSyncButtonPressedEvent(*m_hci_endpoint);
  }
  else if (GetSyncButtonState() == SyncButtonState::LongPressed)
  {
    Core::DisplayMessage("Reset saved Wii Remote pairings");
    FakeSyncButtonHeldEvent(*m_hci_endpoint);
  }
  else if (m_fake_reply_count)
  {
    const u16 opcode = m_fake_reply_opcodes[m_fake_reply_head];
    m_fake_reply_head = (m_fake_reply_head + 1) % MAX_FAKE_REPLIES;
    m_fake_reply_count--;
    FakeVendorCommandReply(opcode, *m_hci_endpoint);
  }
  else
  {
    std::size_t size;
    u8* const buffer = m_lib_usb_bt_adapter->ReceiveHCIEvent(&size);
    if (!buffer)
      return;
    ProcessHCIEvent(buffer, size);

    assert(size <= m_hci_endpoint->length);

    m_hci_endpoint->FillBuffer(buffer, size);
    GetEmulationKernel().EnqueueIPCReply(m_hci_endpoint->ios_request, s32(size));
    m_lib_usb_bt_adapter->ReleaseHCIEvent();
  }

  delete m_hci_endpoint;
  m_hci_endpoint = nullptr;
}

void BluetoothRealDevice::ProcessHCIEvent(u8* buffer, std::size_t size)
{
  if (size == 0)
    return;

  const auto event = buffer[0];
  if (event == HCI_EVENT_LINK_KEY_NOTIFICATION)
  {
    INFO_LOG(IOS_WIIMOTE, "HCI_EVENT_LINK_KEY_NOTIFICATION");

    hci_link_key_notification_ep notification;
    std::memcpy(&notification, buffer + sizeof(hci_event_hdr_t), sizeof(notification));
    linkkey_t key;
    std::memcpy(key, notification.key, sizeof(key));
    SetLinkKey(notification.bdaddr, key);
  }

  if (m_lib_usb_bt_adapter->IsWiiBTModule())
    return;

  // Handle some quirks for non-Wii BT adapters below.

  if (event == HCI_EVENT_COMMAND_COMPL)
  {
    hci_command_compl_ep ev;
    std::memcpy(&ev, buffer + sizeof(hci_event_hdr_t), sizeof(ev));

    if (ev.opcode == HCI_CMD_READ_BUFFER_SIZE)
    {
      hci_read_buffer_size_rp reply;
      std::memcpy(&reply, buffer + sizeof(hci_event_hdr_t) + sizeof(ev), sizeof(reply));

      if (reply.status != 0x00)
      {
        ERROR_LOG(IOS_WIIMOTE, "HCI_CMD_READ_BUFFER_SIZE status: 0x%02x.", (unsigned)reply.status);

        reply.status = 0x00;
        reply.num_acl_pkts = ACL_PKT_NUM;
      }
      else if (reply.num_acl_pkts > ACL_PKT_NUM)
      {
        // Due to how the widcomm stack which Nintendo uses is coded, we must never
        // let the stack think the controller is buffering more than 10 data packets
        // - it will cause a u8 underflow and royally screw things up.
        // Therefore, the reply to this command has to be faked to avoid random, weird issues
        // (including Wiimote disconnects and "event mismatch" warning messages).
        reply.num_acl_pkts = ACL_PKT_NUM;
      }
      else if (reply.num_acl_pkts < ACL_PKT_NUM)
      {
        // The controller buffers fewer ACL packets than the original BT module.
        WARN_LOG(IOS_WIIMOTE, "HCI_CMD_READ_BUFFER_SIZE num_acl_pkts(%u) < ACL_PKT_NUM(%d)",
                 (unsigned)reply.num_acl_pkts, ACL_PKT_NUM);
      }

      // Force the other the parameters to match that of the original BT module.
      reply.max_acl_size = ACL_PKT_SIZE;
      reply.max_sco_size = SCO_PKT_SIZE;
      reply.num_sco_pkts = SCO_PKT_NUM;

      std::memcpy(buffer + sizeof(hci_event_hdr_t) + sizeof(ev), &reply, sizeof(reply));
    }
  }
  else if (event == HCI_EVENT_CON_COMPL)
  {
    // Some devices (e.g. Sena UD100 0a12:0001) default to HCI_SERVICE_TYPE_BEST_EFFORT.
    // This can cause less than 200hz input and drop-outs in some games (e.g. Brawl).

    // We configure HCI_SERVICE_TYPE_GUARANTEED for each new connection.
    // This solves dropped input issues at least for the mentioned Sena adapter.

    INFO_LOG(IOS_WIIMOTE, "Sending HCI_CMD_QOS_SETUP");

    HCICommandPayload<HCI_CMD_QOS_SETUP, hci_qos_setup_cp> payload;

    // Copy the connection handle.
    std::memcpy(&payload.command.con_handle, buffer + 3, sizeof(payload.command.con_handle));

    payload.command.service_type = HCI_SERVICE_TYPE_GUARANTEED;
    payload.command.token_rate = 0xffffffff;
    payload.command.peak_bandwidth = 0xffffffff;
    payload.command.latency = 10000;
    payload.command.delay_variation = 0xffffffff;

    m_lib_usb_bt_adapter->SendControlTransfer(&payload, sizeof(payload));
  }
  else if (event == HCI_EVENT_QOS_SETUP_COMPL)
  {
    const auto service_type = buffer[6];
    if (service_type != HCI_SERVICE_TYPE_GUARANTEED)
      WARN_LOG(IOS_WIIMOTE, "Got HCI_EVENT_QOS_SETUP_COMPL service_type: %u",
               (unsigned)service_type);
    else
      INFO_LOG(IOS_WIIMOTE, "Got HCI_EVENT_QOS_SETUP_COMPL HCI_SERVICE_TYPE_GUARANTEED");
  }

  return;
}

void BluetoothRealDevice::TryToFillACLEndpoint()
{
  if (!m_acl_endpoint)
    return;

  std::size_t size;
  const u8* const buffer = m_lib_usb_bt_adapter->PeekACLData(&size);
  if (!buffer)
    return;

  assert(size <= m_acl_endpoint->length);

  m_acl_endpoint->FillBuffer(buffer, size);
  GetEmulationKernel().EnqueueIPCReply(m_acl_endpoint->ios_request, s32(size));
  m_lib_usb_bt_adapter->PopACLData();

  delete m_acl_endpoint;
  m_acl_endpoint = nullptr;
}

void BluetoothRealDevice::DoState(pointer_wrap_t* p)
{
  bool passthrough_bluetooth = true;
  pointer_wrap_do_bool(p, &passthrough_bluetooth);
  if (!passthrough_bluetooth && pointer_wrap_is_read(p))
  {
    Core::DisplayMessage("State needs Bluetooth passthrough to be disabled. Aborting load.");
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }

  Device::DoState(p);

  DoStateForMessage(GetEmulationKernel(), p, m_hci_endpoint);
  DoStateForMessage(GetEmulationKernel(), p, m_acl_endpoint);

  if (pointer_wrap_is_read(p))
  {
    Core::DisplayMessage("If the savestate does not load correctly, disconnect all Wii Remotes "
                    "and reload it.");
  }

  static bool s_has_shown_savestate_warning = false;

  if (!s_has_shown_savestate_warning && p->mode == POINTER_WRAP_WRITE)
  {
    Core::DisplayMessage("Savestates may not work with Bluetooth passthrough in all cases.\n"
                    "They will only work if no remote is connected when restoring the state,\n"
                    "or no remote is disconnected after saving.");
    s_has_shown_savestate_warning = true;
  }
}

void BluetoothRealDevice::TriggerSyncButtonPressedEvent()
{
  SetSyncButtonState(SyncButtonState::Pressed);
}

void BluetoothRealDevice::SendHCIResetCommand()
{
  INFO_LOG(IOS_WIIMOTE, "SendHCIResetCommand");
  const hci_cmd_hdr_t reset{.opcode = HCI_CMD_RESET, .length = 0};
  m_lib_usb_bt_adapter->SendControlTransfer(&reset, sizeof(reset));
}

void BluetoothRealDevice::SendHCIDeleteLinkKeyCommand()
{
  INFO_LOG(IOS_WIIMOTE, "SendHCIDeleteLinkKeyCommand");

  HCICommandPayload<HCI_CMD_DELETE_STORED_LINK_KEY, hci_delete_stored_link_key_cp> payload;
  memset(payload.command.bdaddr, 0, sizeof(bdaddr_t));
  payload.command.delete_all = 0x01;

  m_lib_usb_bt_adapter->SendControlTransfer(&payload, sizeof(payload));
}

bool BluetoothRealDevice::SendHCIStoreLinkKeyCommand()
{
  if (!m_link_key_count)
    return false;

  // Range: 0x01 to 0x0B per Bluetooth spec.
  static constexpr std::size_t MAX_LINK_KEYS = 0x0B;
  const auto num_link_keys =
      u8(m_link_key_count < MAX_LINK_KEYS ? m_link_key_count : MAX_LINK_KEYS);

  INFO_LOG(IOS_WIIMOTE, "SendHCIStoreLinkKeyCommand num_link_keys: %u", (unsigned)num_link_keys);

  struct Payload
  {
    hci_cmd_hdr_t header{.opcode = HCI_CMD_WRITE_STORED_LINK_KEY};
    hci_write_stored_link_key_cp command{};
    struct LinkKey
    {
      bdaddr_t bdaddr;
      linkkey_t linkkey;
    };
    LinkKey link_keys[MAX_LINK_KEYS] = {};
  } payload;
  static_assert(sizeof(Payload) == 4 + (6 + 16) * MAX_LINK_KEYS);

  const u8 payload_size =
      sizeof(payload.header) + sizeof(payload.command) + (sizeof(Payload::LinkKey) * num_link_keys);

  payload.header.length = payload_size - sizeof(payload.header);
  payload.command.num_keys_write = num_link_keys;

  for (u8 index = 0; index < num_link_keys; index++)
  {
    memcpy(payload.link_keys[index].bdaddr, m_link_keys[index].bdaddr, sizeof(bdaddr_t));
    std::memcpy(payload.link_keys[index].linkkey, m_link_keys[index].linkkey, sizeof(linkkey_t));
  }

  m_lib_usb_bt_adapter->SendControlTransfer(&payload, payload_size);
  return true;
}

void BluetoothRealDevice::FakeVendorCommandReply(u16 opcode, USB::V0IntrMessage& ctrl)
{
  DEBUG_LOG(IOS_WIIMOTE, "FakeVendorCommandReply");

  struct Payload
  {
    hci_event_hdr_t header{.event = HCI_EVENT_COMMAND_COMPL};
    hci_command_compl_ep command{};
  } payload;

  payload.header.length = sizeof(payload) - sizeof(payload.header);

  payload.command.num_cmd_pkts = 0x01;
  payload.command.opcode = opcode;

  assert(sizeof(payload) <= ctrl.length);

  mem_copy_to_emu(&GetSystem().GetMemory(), ctrl.data_address, &payload, sizeof(payload));
  GetEmulationKernel().EnqueueIPCReply(ctrl.ios_request, s32(sizeof(payload)));
}

void BluetoothRealDevice::FakeSyncButtonEvent(USB::V0IntrMessage& ctrl, const u8* payload,
                                              std::size_t size)
{
  const hci_event_hdr_t hci_event{.event = HCI_EVENT_VENDOR, .length = u8(size)};

  auto& memory = GetSystem().GetMemory();

  mem_copy_to_emu(&memory, ctrl.data_address, &hci_event, sizeof(hci_event));
  mem_copy_to_emu(&memory, ctrl.data_address + sizeof(hci_event), payload, size);
  GetEmulationKernel().EnqueueIPCReply(ctrl.ios_request, s32(sizeof(hci_event) + size));
}

void BluetoothRealDevice::SetLinkKey(const bdaddr_t& bdaddr, const linkkey_t& linkkey)
{
  // sorted by address: find the slot, replace or insert
  std::size_t index = 0;
  while (index < m_link_key_count &&
         memcmp(m_link_keys[index].bdaddr, bdaddr, sizeof(bdaddr_t)) < 0)
    index++;
  if (index < m_link_key_count && memcmp(m_link_keys[index].bdaddr, bdaddr, sizeof(bdaddr_t)) == 0)
  {
    std::memcpy(m_link_keys[index].linkkey, linkkey, sizeof(linkkey_t));
    return;
  }
  if (m_link_key_count == MAX_STORED_LINK_KEYS)
  {
    WARN_LOG(IOS_WIIMOTE, "Too many link keys; dropping one.");
    return;
  }
  for (std::size_t i = m_link_key_count; i > index; i--)
    m_link_keys[i] = m_link_keys[i - 1];
  memcpy(m_link_keys[index].bdaddr, bdaddr, sizeof(bdaddr_t));
  std::memcpy(m_link_keys[index].linkkey, linkkey, sizeof(linkkey_t));
  m_link_key_count++;
}

void BluetoothRealDevice::EraseLinkKey(const bdaddr_t& bdaddr)
{
  for (std::size_t index = 0; index < m_link_key_count; index++)
  {
    if (memcmp(m_link_keys[index].bdaddr, bdaddr, sizeof(bdaddr_t)) != 0)
      continue;
    for (std::size_t i = index + 1; i < m_link_key_count; i++)
      m_link_keys[i - 1] = m_link_keys[i];
    m_link_key_count--;
    return;
  }
}

// When the red sync button is pressed, a HCI event is generated.
// This causes the emulated software to perform a BT inquiry and connect to found Wiimotes.
void BluetoothRealDevice::FakeSyncButtonPressedEvent(USB::V0IntrMessage& ctrl)
{
  NOTICE_LOG(IOS_WIIMOTE, "Faking 'sync button pressed' (0x08) event packet");
  constexpr u8 payload[1] = {0x08};
  FakeSyncButtonEvent(ctrl, payload, sizeof(payload));
  SetSyncButtonState(SyncButtonState::Ignored);
}

// When the red sync button is held for 10 seconds, a HCI event with payload 09 is sent.
void BluetoothRealDevice::FakeSyncButtonHeldEvent(USB::V0IntrMessage& ctrl)
{
  NOTICE_LOG(IOS_WIIMOTE, "Faking 'sync button held' (0x09) event packet");
  constexpr u8 payload[1] = {0x09};
  FakeSyncButtonEvent(ctrl, payload, sizeof(payload));
  SetSyncButtonState(SyncButtonState::Ignored);
}

void BluetoothRealDevice::LoadLinkKeys()
{
  char* const entries = config_get_string(&Config::MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS);
  const size_t entries_length = std::strlen(entries);
  const char* piece;
  size_t piece_length;
  size_t split_pos = 0;
  while (common_string_split_next(entries, entries_length, ',', &split_pos, &piece, &piece_length))
  {
    const std::string_view pair(piece, piece_length);
    const auto index = pair.find('=');
    if (index == std::string::npos)
      continue;

    const auto address_string = pair.substr(0, index);
    common_mac_address_t address;
    if (!common_string_to_mac_address(address_string.data(), address_string.size(), &address))
    {
      ERROR_LOG(IOS_WIIMOTE, "Malformed MAC address (%.*s). Skipping loading of current link key.",
                static_cast<int>(address_string.size()), address_string.data());
      continue;
    }

    bdaddr_t mac;
    for (std::size_t i = 0; i < sizeof(mac); i++)
      mac[i] = address.bytes[sizeof(mac) - 1 - i];

    const auto key_string = pair.substr(index + 1);
    linkkey_t key{};
    size_t pos = 0;
    for (size_t i = 0; i < key_string.length() && pos != sizeof(key); i += 2)
    {
      // two hex digits a byte; the last may be alone
      const char byte_text[3] = {key_string[i],
                                 i + 1 < key_string.length() ? key_string[i + 1] : '\0', '\0'};
      uint64_t value;
      if (common_value_parse_unsigned(byte_text, 16, 0xff, &value))
        key[pos] = static_cast<u8>(value);
      pos++;
    }

    SetLinkKey(mac, key);
  }
  std::free(entries);
}

void BluetoothRealDevice::SaveLinkKeys()
{
  std::string config_string;
  for (std::size_t index = 0; index < m_link_key_count; index++)
  {
    const bdaddr_t& bdaddr = m_link_keys[index].bdaddr;
    const linkkey_t& linkkey = m_link_keys[index].linkkey;
    common_mac_address_t address;
    // Reverse the address so that it is stored in the correct order in the config file
    for (std::size_t i = 0; i < sizeof(bdaddr_t); i++)
      address.bytes[i] = bdaddr[sizeof(bdaddr_t) - 1 - i];

    config_string += common_mac_address_to_string(&address).str;
    config_string += '=';
    for (u8 c : linkkey)
    {
      static const char digits[] = "0123456789abcdef";
      config_string += digits[c >> 4];
      config_string += digits[c & 0xf];
    }

    config_string += ',';
  }

  if (!config_string.empty())
    config_string.pop_back();

  config_set_string(CONFIG_LAYER_BASE, &Config::MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS,
                    config_string.c_str());
}

}  // namespace IOS::HLE
