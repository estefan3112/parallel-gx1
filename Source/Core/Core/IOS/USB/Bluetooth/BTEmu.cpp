// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Bluetooth/BTEmu.h"

#include <cinttypes>
#include <cstring>
#include <memory>
#include <new>
#include <string>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/Debugger/Debugger_SymbolMap.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/DesiredWiimoteState.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/BTInfo.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/SysConf.h"
#include "Core/System.h"
#include "Core/WiiNand.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

namespace IOS::HLE
{
SQueuedEvent::SQueuedEvent(u32 size_, u16 handle) : size(size_), connection_handle(handle)
{
  if (size > 1024)
    PanicAlert("SQueuedEvent: The size is too large.");
}

BluetoothEmuDevice::BluetoothEmuDevice(ios_kernel_t* ios, const char* device_name)
    : BluetoothBaseDevice(ios, device_name)
{
  queued_events_init(&m_event_queue, 16);
  sysconf_t conf;
  wii_nand_load_sysconf(ios->nand, &conf);
  bt_info_back_up(&conf);

  ConfPads bt_dinf{};

  for (u8 i = 0; i != MAX_BBMOTES; ++i)
  {
    // Note: BluetoothEmu::GetConnectionHandle and WiimoteDevice::GetNumber rely on final byte.
    const bdaddr_t tmp_bd = {0x11, 0x02, 0x19, 0x79, 0, i};

    // Previous records can be safely overwritten, since they are backed up
    // stored reversed
    for (std::size_t b = 0; b < sizeof(tmp_bd); b++)
    {
      bt_dinf.active[i].bdaddr[sizeof(tmp_bd) - 1 - b] = tmp_bd[b];
      bt_dinf.registered[i].bdaddr[sizeof(tmp_bd) - 1 - b] = tmp_bd[b];
    }

    const auto& wm_name =
        (i == WIIMOTE_BALANCE_BOARD) ? "Nintendo RVL-WBC-01" : "Nintendo RVL-CNT-01";
    memcpy(bt_dinf.registered[i].name, wm_name, 20);
    memcpy(bt_dinf.active[i].name, wm_name, 20);

    DEBUG_LOG(IOS_WIIMOTE, "Wii Remote %u BT ID %x,%x,%x,%x,%x,%x", (unsigned)i,
              (unsigned)tmp_bd[0], (unsigned)tmp_bd[1], (unsigned)tmp_bd[2], (unsigned)tmp_bd[3],
              (unsigned)tmp_bd[4], (unsigned)tmp_bd[5]);

    m_wiimotes[i] = new WiimoteDevice(this, tmp_bd, i);
  }

  bt_dinf.num_registered = MAX_BBMOTES;

  // save now so that when games load sysconf file it includes the new Wii Remotes
  // and the correct order for connected Wii Remotes
  sysconf_entry_t* const section = sysconf_find_or_add(&conf, "BT.DINF", SYSCONF_ENTRY_BIG_ARRAY);
  if (!section || !sysconf_entry_resize(section, sizeof(ConfPads)))
    PanicAlert("Failed to write BT.DINF to SYSCONF");
  else
    std::memcpy(section->bytes, &bt_dinf, sizeof(ConfPads));
  if (!wii_nand_save_sysconf(ios->nand, &conf))
    PanicAlert("Failed to write BT.DINF to SYSCONF");
  sysconf_free(&conf);
}

BluetoothEmuDevice::~BluetoothEmuDevice()
{
  ReleaseHciEndpoint();
  ReleaseAclEndpoint();
  queued_events_free(&m_event_queue);
  for (WiimoteDevice* wiimote : m_wiimotes)
    delete wiimote;
}

void BluetoothEmuDevice::HoldHciEndpoint(const IOCtlVRequest& request)
{
  ReleaseHciEndpoint();
  m_hci_endpoint = new (m_hci_storage) USB::V0IntrMessage(kernel, request);
}

void BluetoothEmuDevice::HoldAclEndpoint(const IOCtlVRequest& request)
{
  ReleaseAclEndpoint();
  m_acl_endpoint = new (m_acl_storage) USB::V0BulkMessage(kernel, request);
}

void BluetoothEmuDevice::ReleaseHciEndpoint()
{
  if (m_hci_endpoint)
    m_hci_endpoint->~V0IntrMessage();
  m_hci_endpoint = nullptr;
}

void BluetoothEmuDevice::ReleaseAclEndpoint()
{
  if (m_acl_endpoint)
    m_acl_endpoint->~V0BulkMessage();
  m_acl_endpoint = nullptr;
}

void BluetoothEmuDevice::DoState(pointer_wrap_t* p)
{
  bool passthrough_bluetooth = false;
  pointer_wrap_do_bool(p, &passthrough_bluetooth);
  if (passthrough_bluetooth && pointer_wrap_is_read(p))
  {
    Core::DisplayMessage("State needs Bluetooth passthrough to be enabled. Aborting load.");
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }

  Device::DoState(p);
  POINTER_WRAP_DO(p, m_controller_bd);
  // each buffer waiting as its request's address, 0 for none, as DoStateForMessage wrote it
  {
    u32 hci_address = m_hci_endpoint ? m_hci_endpoint->ios_request.address : 0;
    u32 acl_address;
    IOCtlVRequest request;
    POINTER_WRAP_DO(p, hci_address);
    if (hci_address != 0)
    {
      ios_read_ioctlv_request(&request, kernel->memory, hci_address);
      HoldHciEndpoint(request);
    }
    else if (pointer_wrap_is_read(p))
    {
      ReleaseHciEndpoint();
    }
    acl_address = m_acl_endpoint ? m_acl_endpoint->ios_request.address : 0;
    POINTER_WRAP_DO(p, acl_address);
    if (acl_address != 0)
    {
      ios_read_ioctlv_request(&request, kernel->memory, acl_address);
      HoldAclEndpoint(request);
    }
    else if (pointer_wrap_is_read(p))
    {
      ReleaseAclEndpoint();
    }
  }
  POINTER_WRAP_DO(p, m_last_ticks);
  pointer_wrap_do(p, m_packet_count, sizeof(m_packet_count));
  POINTER_WRAP_DO(p, m_scan_enable);
  DO_RETRO_DEQUE(p, queued_events, &m_event_queue);
  m_acl_pool.DoState(p);

  for (unsigned int i = 0; i < MAX_BBMOTES; i++)
    m_wiimotes[i]->DoState(p);
}

bool BluetoothEmuDevice::RemoteConnect(WiimoteDevice& wiimote)
{
  // If page scan is disabled the controller will not see this connection request.
  if (!(m_scan_enable & HCI_PAGE_SCAN_ENABLE))
    return false;

  SendEventRequestConnection(wiimote);
  return true;
}

bool BluetoothEmuDevice::RemoteDisconnect(const bdaddr_t& address)
{
  return SendEventDisconnect(GetConnectionHandle(address), 0x13);
}

IPCReply BluetoothEmuDevice::Close(u32 fd)
{
  // Clean up state
  m_scan_enable = 0;
  m_last_ticks = 0;
  memset(m_packet_count, 0, sizeof(m_packet_count));
  ReleaseHciEndpoint();
  ReleaseAclEndpoint();

  return Device::Close(fd);
}

IPCReply BluetoothEmuDevice::IOCtlV(const IOCtlVRequest& request)
{
  bool send_reply = true;
  switch (request.request)
  {
  case USB::IOCTLV_USBV0_CTRLMSG:  // HCI command is received from the stack
  {
    // Replies are generated inside
    ExecuteHCICommandMessage(USB::V0CtrlMessage(kernel, request));
    send_reply = false;
    break;
  }

  case USB::IOCTLV_USBV0_BLKMSG:
  {
    const USB::V0BulkMessage ctrl{kernel, request};
    switch (ctrl.endpoint)
    {
    case ACL_DATA_OUT:  // ACL data is received from the stack
    {
      auto& system = GetSystem();
      auto& memory = system.GetMemory();

      // This is the ACL datapath from CPU to Wii Remote
      const auto* acl_header = reinterpret_cast<hci_acldata_hdr_t*>(
          mem_get_pointer_for_range(&memory, ctrl.data_address, sizeof(hci_acldata_hdr_t)));
      // the header and the packet after it, both in emulated memory, or nothing is sent
      u8* const acl_data =
          acl_header ?
              mem_get_pointer_for_range(&memory, ctrl.data_address + sizeof(hci_acldata_hdr_t),
                                        acl_header->length) :
              nullptr;
      if (!acl_data)
      {
        ERROR_LOG(IOS_WIIMOTE, "ACL_DATA_OUT: packet at %#010x is not in emulated memory",
                  ctrl.data_address);
        break;
      }

      DEBUG_ASSERT(HCI_BC_FLAG(acl_header->con_handle) == HCI_POINT2POINT);
      DEBUG_ASSERT(HCI_PB_FLAG(acl_header->con_handle) == HCI_PACKET_START);

      SendToDevice(HCI_CON_HANDLE(acl_header->con_handle), acl_data, acl_header->length);
      break;
    }
    case ACL_DATA_IN:  // We are given an ACL buffer to fill
    {
      HoldAclEndpoint(request);
      DEBUG_LOG(IOS_WIIMOTE, "ACL_DATA_IN: %#010x", request.base.address);
      send_reply = false;
      break;
    }
    default:
      DEBUG_ASSERT_MSG(IOS_WIIMOTE, 0, "Unknown USB::IOCTLV_USBV0_BLKMSG: %#x",
                       (unsigned)ctrl.endpoint);
    }
    break;
  }

  case USB::IOCTLV_USBV0_INTRMSG:
  {
    const USB::V0IntrMessage ctrl{kernel, request};
    if (ctrl.endpoint == HCI_EVENT)  // We are given a HCI buffer to fill
    {
      HoldHciEndpoint(request);
      DEBUG_LOG(IOS_WIIMOTE, "HCI_EVENT: %#010x", request.base.address);
      send_reply = false;
    }
    else
    {
      DEBUG_ASSERT_MSG(IOS_WIIMOTE, 0, "Unknown USB::IOCTLV_USBV0_INTRMSG: %#x",
                       (unsigned)ctrl.endpoint);
    }
    break;
  }

  default:
    ios_ioctlv_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_WIIMOTE,
                            COMMON_LOG_LERROR);
  }

  if (!send_reply)
    return IPCReply::None();
  return IPCReply(IPC_SUCCESS);
}

// Here we handle the USB::IOCTLV_USBV0_BLKMSG Ioctlv
void BluetoothEmuDevice::SendToDevice(u16 connection_handle, u8* data, u32 size)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return;

  DEBUG_LOG(IOS_WIIMOTE, "Send ACL Packet to ConnectionHandle %#06x", (unsigned)connection_handle);
  IncDataPacket(connection_handle);
  wiimote->ExecuteL2capCmd(data, size);
}

void BluetoothEmuDevice::IncDataPacket(u16 connection_handle)
{
  m_packet_count[GetWiimoteNumberFromConnectionHandle(connection_handle)]++;
}

// Here we send ACL packets to CPU. They will consist of header + data.
// The header is for example 07 00 41 00 which means size 0x0007 and channel 0x0041.
void BluetoothEmuDevice::SendACLPacket(const bdaddr_t& source, const u8* data, u32 size)
{
  const u16 connection_handle = GetConnectionHandle(source);

  DEBUG_LOG(IOS_WIIMOTE, "ACL packet from %x ready to send to stack...",
            (unsigned)connection_handle);

  if (m_acl_endpoint && !m_hci_endpoint && queued_events_empty(&m_event_queue))
  {
    DEBUG_LOG(IOS_WIIMOTE, "ACL endpoint valid, sending packet to %08x",
              m_acl_endpoint->ios_request.address);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    // the header and the packet after it, both written into emulated memory
    hci_acldata_hdr_t* header = reinterpret_cast<hci_acldata_hdr_t*>(mem_get_pointer_for_range(
        &memory, m_acl_endpoint->data_address, sizeof(hci_acldata_hdr_t) + size));
    if (!header)
    {
      ERROR_LOG(IOS_WIIMOTE, "ACL endpoint buffer at %#010x is not in emulated memory",
                m_acl_endpoint->data_address);
      ios_kernel_reply(kernel, &m_acl_endpoint->ios_request, IPC_EINVAL);
      ReleaseAclEndpoint();
      return;
    }
    header->con_handle = HCI_MK_CON_HANDLE(connection_handle, HCI_PACKET_START, HCI_POINT2POINT);
    header->length = size;

    // Write the packet to the buffer
    memcpy(reinterpret_cast<u8*>(header) + sizeof(hci_acldata_hdr_t), data, header->length);

    ios_kernel_reply(kernel, &m_acl_endpoint->ios_request, sizeof(hci_acldata_hdr_t) + size);
    ReleaseAclEndpoint();
  }
  else
  {
    DEBUG_LOG(IOS_WIIMOTE, "ACL endpoint not currently valid, queuing...");
    m_acl_pool.Store(data, size, connection_handle);
  }
}

// These messages are sent from the Wii Remote to the game, for example RequestConnection()
// or ConnectionComplete().
//
// Our IOS is so efficient that we could fill the buffer immediately
// rather than enqueue it to some other memory and this will do good for StateSave
void BluetoothEmuDevice::AddEventToQueue(const SQueuedEvent& event)
{
  DEBUG_LOG(IOS_WIIMOTE, "HCI event %x completed...",
            (unsigned)((hci_event_hdr_t*)event.buffer)->event);

  if (m_hci_endpoint)
  {
    if (queued_events_empty(&m_event_queue))  // fast path :)
    {
      DEBUG_LOG(IOS_WIIMOTE, "HCI endpoint valid, sending packet to %08x",
                m_hci_endpoint->ios_request.address);
      m_hci_endpoint->FillBuffer(event.buffer, event.size);

      // Send a reply to indicate HCI buffer is filled
      ios_kernel_reply(kernel, &m_hci_endpoint->ios_request, event.size);
      ReleaseHciEndpoint();
    }
    else  // push new one, pop oldest
    {
      DEBUG_LOG(IOS_WIIMOTE, "HCI endpoint not currently valid, queueing (%" PRIu64 ")...",
                (u64)queued_events_count(&m_event_queue));
      queued_events_push_back_growing(&m_event_queue, &event);
      const SQueuedEvent& queued_event = *queued_events_front(&m_event_queue);
      DEBUG_LOG(IOS_WIIMOTE,
                "HCI event %x "
                "being written from queue (%" PRIu64 ") to %08x...",
                (unsigned)((hci_event_hdr_t*)queued_event.buffer)->event,
                (u64)(queued_events_count(&m_event_queue) - 1), m_hci_endpoint->ios_request.address);
      m_hci_endpoint->FillBuffer(queued_event.buffer, queued_event.size);

      // Send a reply to indicate HCI buffer is filled
      ios_kernel_reply(kernel, &m_hci_endpoint->ios_request, queued_event.size);
      ReleaseHciEndpoint();
      queued_events_pop_front(&m_event_queue);
    }
  }
  else
  {
    DEBUG_LOG(IOS_WIIMOTE, "HCI endpoint not currently valid, queuing (%" PRIu64 ")...",
              (u64)queued_events_count(&m_event_queue));
    queued_events_push_back_growing(&m_event_queue, &event);
  }
}

void BluetoothEmuDevice::Update()
{
  // check HCI queue
  if (!queued_events_empty(&m_event_queue) && m_hci_endpoint)
  {
    // an endpoint has become available, and we have a stored response.
    const SQueuedEvent& event = *queued_events_front(&m_event_queue);
    DEBUG_LOG(IOS_WIIMOTE, "HCI event %x being written from queue (%" PRIu64 ") to %08x...",
              (unsigned)((hci_event_hdr_t*)event.buffer)->event,
              (u64)(queued_events_count(&m_event_queue) - 1),
              m_hci_endpoint->ios_request.address);
    m_hci_endpoint->FillBuffer(event.buffer, event.size);

    // Send a reply to indicate HCI buffer is filled
    ios_kernel_reply(kernel, &m_hci_endpoint->ios_request, event.size);
    ReleaseHciEndpoint();
    queued_events_pop_front(&m_event_queue);
  }

  // check ACL queue
  if (!m_acl_pool.IsEmpty() && m_acl_endpoint && queued_events_empty(&m_event_queue))
  {
    m_acl_pool.WriteToEndpoint(*m_acl_endpoint);
    ReleaseAclEndpoint();
  }

  for (auto& wiimote : m_wiimotes)
    wiimote->Update();

  const u64 interval = st_ticks_per_second(&GetSystem().GetSystemTimers()) / Wiimote::UPDATE_FREQ;
  auto& core_timing = GetSystem().GetCoreTiming();
  const u64 now = ct_ticks(&core_timing);

  if (now - m_last_ticks > interval)
  {
    ciface_update_input();

    WiimoteEmu::DesiredWiimoteState wiimote_states[MAX_BBMOTES];
    WiimoteDevice::NextUpdateInputCall next_call[MAX_BBMOTES];

    for (size_t i = 0; i < MAX_BBMOTES; ++i)
      next_call[i] = m_wiimotes[i]->PrepareInput(&wiimote_states[i]);

    for (size_t i = 0; i < MAX_BBMOTES; ++i)
      m_wiimotes[i]->UpdateInput(next_call[i], wiimote_states[i]);

    m_last_ticks = now;
  }

  SendEventNumberOfCompletedPackets();
}

void BluetoothEmuDevice::ACLPool::Store(const u8* data, const u16 size, const u16 conn_handle)
{
  ACLQueuedPacket* packet;

  if (acl_packets_count(&m_queue) >= MAX_PACKETS)
  {
    // Many simultaneous exchanges of ACL packets tend to cause the queue to fill up.
    ERROR_LOG(IOS_WIIMOTE, "ACL queue size reached 100 - current packet will be dropped!");
    return;
  }

  DEBUG_ASSERT_MSG(IOS_WIIMOTE, size < ACL_PKT_SIZE, "ACL packet too large for pool");

  {
    const ACLQueuedPacket empty = {};
    acl_packets_push_back(&m_queue, &empty);
  }
  packet = acl_packets_back(&m_queue);

  std::memcpy(packet->data, data, size);
  packet->size = size;
  packet->conn_handle = conn_handle;
}

void BluetoothEmuDevice::ACLPool::WriteToEndpoint(const USB::V0BulkMessage& endpoint)
{
  const ACLQueuedPacket* const packet = acl_packets_front(&m_queue);

  const u8* const data = packet->data;
  const u16 size = packet->size;
  const u16 conn_handle = packet->conn_handle;

  DEBUG_LOG(IOS_WIIMOTE, "ACL packet being written from queue to %08x",
            endpoint.ios_request.address);

  auto& system = *m_ios->system;
  auto& memory = system.GetMemory();

  // the header and the packet after it, both written into emulated memory
  hci_acldata_hdr_t* header = (hci_acldata_hdr_t*)mem_get_pointer_for_range(
      &memory, endpoint.data_address, sizeof(hci_acldata_hdr_t) + size);
  if (!header)
  {
    ERROR_LOG(IOS_WIIMOTE, "ACL endpoint buffer at %#010x is not in emulated memory",
              endpoint.data_address);
    acl_packets_pop_front(&m_queue);
    ios_kernel_reply(m_ios, &endpoint.ios_request, IPC_EINVAL);
    return;
  }
  header->con_handle = HCI_MK_CON_HANDLE(conn_handle, HCI_PACKET_START, HCI_POINT2POINT);
  header->length = size;

  // Write the packet to the buffer
  std::memcpy((u8*)header + sizeof(hci_acldata_hdr_t), data, size);

  acl_packets_pop_front(&m_queue);

  ios_kernel_reply(m_ios, &endpoint.ios_request, sizeof(hci_acldata_hdr_t) + size);
}

bool BluetoothEmuDevice::SendEventInquiryComplete(u8 num_responses)
{
  SQueuedEvent event(sizeof(SHCIEventInquiryComplete), 0);

  SHCIEventInquiryComplete* inquiry_complete = (SHCIEventInquiryComplete*)event.buffer;
  inquiry_complete->EventType = HCI_EVENT_INQUIRY_COMPL;
  inquiry_complete->PayloadLength = sizeof(SHCIEventInquiryComplete) - 2;
  inquiry_complete->EventStatus = 0x00;
  inquiry_complete->num_responses = num_responses;

  AddEventToQueue(event);

  DEBUG_LOG(IOS_WIIMOTE, "Event: Inquiry complete");

  return true;
}

bool BluetoothEmuDevice::SendEventInquiryResponse()
{
  // We only respond with the first discoverable remote.
  // The Wii instructs users to press 1+2 in the desired play order.
  // Responding with all remotes at once can place them in undesirable slots.
  // Additional scans will connect each remote in the proper order.
  constexpr u8 num_responses = 1;

  static_assert(
      sizeof(SHCIEventInquiryResult) - 2 + (num_responses * sizeof(hci_inquiry_response)) < 256);

  const WiimoteDevice* wiimote = nullptr;
  for (const auto& candidate : m_wiimotes)
  {
    if (candidate->IsInquiryScanEnabled())
    {
      wiimote = candidate;
      break;
    }
  }
  if (!wiimote)
  {
    // No remotes are discoverable.
    SendEventInquiryComplete(0);
    return false;
  }

  SQueuedEvent event(
      u32(sizeof(SHCIEventInquiryResult) + num_responses * sizeof(hci_inquiry_response)), 0);

  const auto inquiry_result = reinterpret_cast<SHCIEventInquiryResult*>(event.buffer);
  inquiry_result->EventType = HCI_EVENT_INQUIRY_RESULT;
  inquiry_result->num_responses = num_responses;

  u8* const buffer = event.buffer + sizeof(SHCIEventInquiryResult);
  const auto response = reinterpret_cast<hci_inquiry_response*>(buffer);

  memcpy(response->bdaddr, wiimote->GetBD(), sizeof(bdaddr_t));
  response->page_scan_rep_mode = 1;
  response->page_scan_period_mode = 0;
  response->page_scan_mode = 0;
  std::memcpy(response->uclass, wiimote->GetClass(), HCI_CLASS_SIZE);
  response->clock_offset = 0x3818;

  DEBUG_LOG(IOS_WIIMOTE, "Event: Send Fake Inquiry of one controller");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)response->bdaddr[0],
            (unsigned)response->bdaddr[1], (unsigned)response->bdaddr[2],
            (unsigned)response->bdaddr[3], (unsigned)response->bdaddr[4],
            (unsigned)response->bdaddr[5]);

  inquiry_result->PayloadLength =
      u8(sizeof(SHCIEventInquiryResult) - 2 +
         (inquiry_result->num_responses * sizeof(hci_inquiry_response)));

  AddEventToQueue(event);
  SendEventInquiryComplete(num_responses);
  return true;
}

bool BluetoothEmuDevice::SendEventConnectionComplete(const bdaddr_t& bd, u8 status)
{
  SQueuedEvent event(sizeof(SHCIEventConnectionComplete), 0);

  SHCIEventConnectionComplete* connection_complete = (SHCIEventConnectionComplete*)event.buffer;

  connection_complete->EventType = HCI_EVENT_CON_COMPL;
  connection_complete->PayloadLength = sizeof(SHCIEventConnectionComplete) - 2;
  connection_complete->EventStatus = status;
  connection_complete->Connection_Handle = GetConnectionHandle(bd);
  memcpy(connection_complete->bdaddr, bd, sizeof(bdaddr_t));
  connection_complete->LinkType = HCI_LINK_ACL;
  connection_complete->EncryptionEnabled = HCI_ENCRYPTION_MODE_NONE;

  AddEventToQueue(event);

  static constexpr const char* link_type[] = {
      "HCI_LINK_SCO     0x00 - Voice",
      "HCI_LINK_ACL     0x01 - Data",
      "HCI_LINK_eSCO    0x02 - eSCO",
  };

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventConnectionComplete");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)connection_complete->Connection_Handle);
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)connection_complete->bdaddr[0], (unsigned)connection_complete->bdaddr[1],
            (unsigned)connection_complete->bdaddr[2], (unsigned)connection_complete->bdaddr[3],
            (unsigned)connection_complete->bdaddr[4], (unsigned)connection_complete->bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  LinkType: %s", link_type[connection_complete->LinkType]);
  DEBUG_LOG(IOS_WIIMOTE, "  EncryptionEnabled: %u",
            (unsigned)connection_complete->EncryptionEnabled);

  return true;
}

bool BluetoothEmuDevice::SendEventRequestConnection(const WiimoteDevice& wiimote)
{
  SQueuedEvent event(sizeof(SHCIEventRequestConnection), 0);

  SHCIEventRequestConnection* event_request_connection = (SHCIEventRequestConnection*)event.buffer;

  event_request_connection->EventType = HCI_EVENT_CON_REQ;
  event_request_connection->PayloadLength = sizeof(SHCIEventRequestConnection) - 2;
  memcpy(event_request_connection->bdaddr, wiimote.GetBD(), sizeof(bdaddr_t));
  event_request_connection->uclass[0] = wiimote.GetClass()[0];
  event_request_connection->uclass[1] = wiimote.GetClass()[1];
  event_request_connection->uclass[2] = wiimote.GetClass()[2];
  event_request_connection->LinkType = HCI_LINK_ACL;

  AddEventToQueue(event);

  static constexpr const char* link_type[] = {
      "HCI_LINK_SCO     0x00 - Voice",
      "HCI_LINK_ACL     0x01 - Data",
      "HCI_LINK_eSCO    0x02 - eSCO",
  };

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventRequestConnection");
  DEBUG_LOG(
      IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
      (unsigned)event_request_connection->bdaddr[0], (unsigned)event_request_connection->bdaddr[1],
      (unsigned)event_request_connection->bdaddr[2], (unsigned)event_request_connection->bdaddr[3],
      (unsigned)event_request_connection->bdaddr[4], (unsigned)event_request_connection->bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  COD[0]: %#04x", (unsigned)event_request_connection->uclass[0]);
  DEBUG_LOG(IOS_WIIMOTE, "  COD[1]: %#04x", (unsigned)event_request_connection->uclass[1]);
  DEBUG_LOG(IOS_WIIMOTE, "  COD[2]: %#04x", (unsigned)event_request_connection->uclass[2]);
  DEBUG_LOG(IOS_WIIMOTE, "  LinkType: %s", link_type[event_request_connection->LinkType]);

  return true;
}

bool BluetoothEmuDevice::SendEventDisconnect(u16 connection_handle, u8 reason)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventDisconnectCompleted), connection_handle);

  SHCIEventDisconnectCompleted* disconnect = (SHCIEventDisconnectCompleted*)event.buffer;
  disconnect->EventType = HCI_EVENT_DISCON_COMPL;
  disconnect->PayloadLength = sizeof(SHCIEventDisconnectCompleted) - 2;
  disconnect->EventStatus = 0;
  disconnect->Connection_Handle = connection_handle;
  disconnect->Reason = reason;

  AddEventToQueue(event);

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventDisconnect");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x", (unsigned)disconnect->Connection_Handle);
  DEBUG_LOG(IOS_WIIMOTE, "  Reason: %#04x", (unsigned)disconnect->Reason);

  return true;
}

bool BluetoothEmuDevice::SendEventAuthenticationCompleted(u16 connection_handle)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventAuthenticationCompleted), connection_handle);

  SHCIEventAuthenticationCompleted* event_authentication_completed =
      (SHCIEventAuthenticationCompleted*)event.buffer;
  event_authentication_completed->EventType = HCI_EVENT_AUTH_COMPL;
  event_authentication_completed->PayloadLength = sizeof(SHCIEventAuthenticationCompleted) - 2;
  event_authentication_completed->EventStatus = 0;
  event_authentication_completed->Connection_Handle = connection_handle;

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventAuthenticationCompleted");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)event_authentication_completed->Connection_Handle);

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventRemoteNameReq(const bdaddr_t& bd)
{
  WiimoteDevice* wiimote = AccessWiimote(bd);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventRemoteNameReq), 0);

  SHCIEventRemoteNameReq* remote_name_req = (SHCIEventRemoteNameReq*)event.buffer;

  remote_name_req->EventType = HCI_EVENT_REMOTE_NAME_REQ_COMPL;
  remote_name_req->PayloadLength = sizeof(SHCIEventRemoteNameReq) - 2;
  remote_name_req->EventStatus = 0x00;
  memcpy(remote_name_req->bdaddr, bd, sizeof(bdaddr_t));
  strcpy((char*)remote_name_req->RemoteName, wiimote->GetName());

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventRemoteNameReq");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)remote_name_req->bdaddr[0], (unsigned)remote_name_req->bdaddr[1],
            (unsigned)remote_name_req->bdaddr[2], (unsigned)remote_name_req->bdaddr[3],
            (unsigned)remote_name_req->bdaddr[4], (unsigned)remote_name_req->bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  RemoteName: %s", reinterpret_cast<char*>(remote_name_req->RemoteName));

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventReadRemoteFeatures(u16 connection_handle)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventReadRemoteFeatures), connection_handle);

  SHCIEventReadRemoteFeatures* read_remote_features = (SHCIEventReadRemoteFeatures*)event.buffer;

  read_remote_features->EventType = HCI_EVENT_READ_REMOTE_FEATURES_COMPL;
  read_remote_features->PayloadLength = sizeof(SHCIEventReadRemoteFeatures) - 2;
  read_remote_features->EventStatus = 0x00;
  read_remote_features->ConnectionHandle = connection_handle;
  std::memcpy(read_remote_features->features, wiimote->GetFeatures(), HCI_FEATURES_SIZE);

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventReadRemoteFeatures");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)read_remote_features->ConnectionHandle);
  DEBUG_LOG(
      IOS_WIIMOTE, "  features: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
      (unsigned)read_remote_features->features[0], (unsigned)read_remote_features->features[1],
      (unsigned)read_remote_features->features[2], (unsigned)read_remote_features->features[3],
      (unsigned)read_remote_features->features[4], (unsigned)read_remote_features->features[5],
      (unsigned)read_remote_features->features[6], (unsigned)read_remote_features->features[7]);

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventReadRemoteVerInfo(u16 connection_handle)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventReadRemoteVerInfo), connection_handle);

  SHCIEventReadRemoteVerInfo* read_remote_ver_info = (SHCIEventReadRemoteVerInfo*)event.buffer;
  read_remote_ver_info->EventType = HCI_EVENT_READ_REMOTE_VER_INFO_COMPL;
  read_remote_ver_info->PayloadLength = sizeof(SHCIEventReadRemoteVerInfo) - 2;
  read_remote_ver_info->EventStatus = 0x00;
  read_remote_ver_info->ConnectionHandle = connection_handle;
  read_remote_ver_info->lmp_version = wiimote->GetLMPVersion();
  read_remote_ver_info->manufacturer = wiimote->GetManufactorID();
  read_remote_ver_info->lmp_subversion = wiimote->GetLMPSubVersion();

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventReadRemoteVerInfo");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)read_remote_ver_info->ConnectionHandle);
  DEBUG_LOG(IOS_WIIMOTE, "  lmp_version: %#04x", (unsigned)read_remote_ver_info->lmp_version);
  DEBUG_LOG(IOS_WIIMOTE, "  manufacturer: %#06x", (unsigned)read_remote_ver_info->manufacturer);
  DEBUG_LOG(IOS_WIIMOTE, "  lmp_subversion: %#06x", (unsigned)read_remote_ver_info->lmp_subversion);

  AddEventToQueue(event);

  return true;
}

void BluetoothEmuDevice::SendEventCommandComplete(u16 opcode, const void* data, u32 data_size)
{
  DEBUG_ASSERT((sizeof(SHCIEventCommand) - 2 + data_size) < 256);

  SQueuedEvent event(sizeof(SHCIEventCommand) + data_size, 0);

  SHCIEventCommand* hci_event = reinterpret_cast<SHCIEventCommand*>(event.buffer);
  hci_event->EventType = HCI_EVENT_COMMAND_COMPL;
  hci_event->PayloadLength = (u8)(sizeof(SHCIEventCommand) - 2 + data_size);
  hci_event->PacketIndicator = 0x01;
  hci_event->Opcode = opcode;

  // add the payload
  if (data != nullptr && data_size > 0)
  {
    u8* payload = event.buffer + sizeof(SHCIEventCommand);
    memcpy(payload, data, data_size);
  }

  DEBUG_LOG(IOS_WIIMOTE, "Event: Command Complete (Opcode: %#06x)", (unsigned)hci_event->Opcode);

  AddEventToQueue(event);
}

bool BluetoothEmuDevice::SendEventCommandStatus(u16 opcode)
{
  SQueuedEvent event(sizeof(SHCIEventStatus), 0);

  SHCIEventStatus* hci_event = (SHCIEventStatus*)event.buffer;
  hci_event->EventType = HCI_EVENT_COMMAND_STATUS;
  hci_event->PayloadLength = sizeof(SHCIEventStatus) - 2;
  hci_event->EventStatus = 0x0;
  hci_event->PacketIndicator = 0x01;
  hci_event->Opcode = opcode;

  INFO_LOG(IOS_WIIMOTE, "Event: Command Status (Opcode: %#06x)", (unsigned)hci_event->Opcode);

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventRoleChange(const bdaddr_t& bd, bool master)
{
  WiimoteDevice* wiimote = AccessWiimote(bd);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventRoleChange), 0);

  SHCIEventRoleChange* role_change = (SHCIEventRoleChange*)event.buffer;

  role_change->EventType = HCI_EVENT_ROLE_CHANGE;
  role_change->PayloadLength = sizeof(SHCIEventRoleChange) - 2;
  role_change->EventStatus = 0x00;
  memcpy(role_change->bdaddr, bd, sizeof(bdaddr_t));
  role_change->NewRole = master ? 0x00 : 0x01;

  AddEventToQueue(event);

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventRoleChange");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)role_change->bdaddr[0],
            (unsigned)role_change->bdaddr[1], (unsigned)role_change->bdaddr[2],
            (unsigned)role_change->bdaddr[3], (unsigned)role_change->bdaddr[4],
            (unsigned)role_change->bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  NewRole: %u", (unsigned)role_change->NewRole);

  return true;
}

bool BluetoothEmuDevice::SendEventNumberOfCompletedPackets()
{
  SQueuedEvent event((u32)(sizeof(hci_event_hdr_t) + sizeof(hci_num_compl_pkts_ep) +
                           (sizeof(hci_num_compl_pkts_info) * MAX_BBMOTES)),
                     0);

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventNumberOfCompletedPackets");

  auto* event_hdr = (hci_event_hdr_t*)event.buffer;
  auto* hci_event = (hci_num_compl_pkts_ep*)((u8*)event_hdr + sizeof(hci_event_hdr_t));
  auto* info = (hci_num_compl_pkts_info*)((u8*)hci_event + sizeof(hci_num_compl_pkts_ep));

  event_hdr->event = HCI_EVENT_NUM_COMPL_PKTS;
  event_hdr->length = sizeof(hci_num_compl_pkts_ep);
  hci_event->num_con_handles = 0;

  u32 acc = 0;

  for (unsigned int i = 0; i < MAX_BBMOTES; i++)
  {
    event_hdr->length += sizeof(hci_num_compl_pkts_info);
    hci_event->num_con_handles++;
    info->compl_pkts = m_packet_count[i];
    info->con_handle = GetConnectionHandle(m_wiimotes[i]->GetBD());

    DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x", (unsigned)info->con_handle);
    DEBUG_LOG(IOS_WIIMOTE, "  Number_Of_Completed_Packets: %u", (unsigned)info->compl_pkts);

    acc += info->compl_pkts;
    m_packet_count[i] = 0;
    info++;
  }

  if (acc)
  {
    AddEventToQueue(event);
  }
  else
  {
    DEBUG_LOG(IOS_WIIMOTE, "SendEventNumberOfCompletedPackets: no packets; no event");
  }

  return true;
}

bool BluetoothEmuDevice::SendEventModeChange(u16 connection_handle, u8 mode, u16 value)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventModeChange), connection_handle);

  SHCIEventModeChange* mode_change = (SHCIEventModeChange*)event.buffer;
  mode_change->EventType = HCI_EVENT_MODE_CHANGE;
  mode_change->PayloadLength = sizeof(SHCIEventModeChange) - 2;
  mode_change->EventStatus = 0;
  mode_change->Connection_Handle = connection_handle;
  mode_change->CurrentMode = mode;
  mode_change->Value = value;

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventModeChange");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x", (unsigned)mode_change->Connection_Handle);
  DEBUG_LOG(IOS_WIIMOTE, "  Current Mode: %#04x", (unsigned)mode_change->CurrentMode);

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventLinkKeyNotification(const u8 num_to_send)
{
  u8 payload_length = sizeof(hci_return_link_keys_ep) + sizeof(hci_link_key_rep_cp) * num_to_send;
  SQueuedEvent event(2 + payload_length, 0);
  SHCIEventLinkKeyNotification* event_link_key = (SHCIEventLinkKeyNotification*)event.buffer;

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventLinkKeyNotification");

  // event header
  event_link_key->EventType = HCI_EVENT_RETURN_LINK_KEYS;
  event_link_key->PayloadLength = payload_length;
  // this is really hci_return_link_keys_ep.num_keys
  event_link_key->numKeys = num_to_send;

  // copy infos - this only works correctly if we're meant to start at first device and read all
  // keys
  for (int i = 0; i < num_to_send; i++)
  {
    hci_link_key_rep_cp* link_key_info =
        (hci_link_key_rep_cp*)((u8*)&event_link_key->bdaddr + sizeof(hci_link_key_rep_cp) * i);
    memcpy(link_key_info->bdaddr, m_wiimotes[i]->GetBD(), sizeof(bdaddr_t));
    std::memcpy(link_key_info->key, m_wiimotes[i]->GetLinkKey(), HCI_KEY_SIZE);

    DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
              (unsigned)link_key_info->bdaddr[0], (unsigned)link_key_info->bdaddr[1],
              (unsigned)link_key_info->bdaddr[2], (unsigned)link_key_info->bdaddr[3],
              (unsigned)link_key_info->bdaddr[4], (unsigned)link_key_info->bdaddr[5]);
  }

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventReadClockOffsetComplete(u16 connection_handle)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventReadClockOffsetComplete), connection_handle);

  SHCIEventReadClockOffsetComplete* read_clock_offset_complete =
      (SHCIEventReadClockOffsetComplete*)event.buffer;
  read_clock_offset_complete->EventType = HCI_EVENT_READ_CLOCK_OFFSET_COMPL;
  read_clock_offset_complete->PayloadLength = sizeof(SHCIEventReadClockOffsetComplete) - 2;
  read_clock_offset_complete->EventStatus = 0x00;
  read_clock_offset_complete->ConnectionHandle = connection_handle;
  read_clock_offset_complete->ClockOffset = 0x3818;

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventReadClockOffsetComplete");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)read_clock_offset_complete->ConnectionHandle);
  DEBUG_LOG(IOS_WIIMOTE, "  ClockOffset: %#06x", (unsigned)read_clock_offset_complete->ClockOffset);

  AddEventToQueue(event);

  return true;
}

bool BluetoothEmuDevice::SendEventConPacketTypeChange(u16 connection_handle, u16 packet_type)
{
  WiimoteDevice* wiimote = AccessWiimote(connection_handle);
  if (wiimote == nullptr)
    return false;

  SQueuedEvent event(sizeof(SHCIEventConPacketTypeChange), connection_handle);

  SHCIEventConPacketTypeChange* change_con_packet_type =
      (SHCIEventConPacketTypeChange*)event.buffer;
  change_con_packet_type->EventType = HCI_EVENT_CON_PKT_TYPE_CHANGED;
  change_con_packet_type->PayloadLength = sizeof(SHCIEventConPacketTypeChange) - 2;
  change_con_packet_type->EventStatus = 0x00;
  change_con_packet_type->ConnectionHandle = connection_handle;
  change_con_packet_type->PacketType = packet_type;

  DEBUG_LOG(IOS_WIIMOTE, "Event: SendEventConPacketTypeChange");
  DEBUG_LOG(IOS_WIIMOTE, "  Connection_Handle: %#06x",
            (unsigned)change_con_packet_type->ConnectionHandle);
  DEBUG_LOG(IOS_WIIMOTE, "  PacketType: %#06x", (unsigned)change_con_packet_type->PacketType);

  AddEventToQueue(event);

  return true;
}

// Command dispatcher
// This is called from the USB::IOCTLV_USBV0_CTRLMSG Ioctlv
void BluetoothEmuDevice::ExecuteHCICommandMessage(const USB::V0CtrlMessage& ctrl_message)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 input_address = ctrl_message.data_address + 3;

  SCommandMessage msg;
  mem_copy_from_emu(&memory, &msg, ctrl_message.data_address, sizeof(msg));

  const u16 ocf = HCI_OCF(msg.Opcode);
  const u16 ogf = HCI_OGF(msg.Opcode);

  DEBUG_LOG(IOS_WIIMOTE, "**************************************************");
  DEBUG_LOG(IOS_WIIMOTE, "Execute HCI Command: %#06x (ocf: %#04x, ogf: %#04x)",
            (unsigned)msg.Opcode, (unsigned)ocf, (unsigned)ogf);

  switch (msg.Opcode)
  {
  //
  // --- read commands ---
  //
  case HCI_CMD_RESET:
    CommandReset(input_address);
    break;

  case HCI_CMD_READ_BUFFER_SIZE:
    CommandReadBufferSize(input_address);
    break;

  case HCI_CMD_READ_LOCAL_VER:
    CommandReadLocalVer(input_address);
    break;

  case HCI_CMD_READ_BDADDR:
    CommandReadBDAdrr(input_address);
    break;

  case HCI_CMD_READ_LOCAL_FEATURES:
    CommandReadLocalFeatures(input_address);
    break;

  case HCI_CMD_READ_STORED_LINK_KEY:
    CommandReadStoredLinkKey(input_address);
    break;

  case HCI_CMD_WRITE_UNIT_CLASS:
    CommandWriteUnitClass(input_address);
    break;

  case HCI_CMD_WRITE_LOCAL_NAME:
    CommandWriteLocalName(input_address);
    break;

  case HCI_CMD_WRITE_PIN_TYPE:
    CommandWritePinType(input_address);
    break;

  case HCI_CMD_HOST_BUFFER_SIZE:
    CommandHostBufferSize(input_address);
    break;

  case HCI_CMD_WRITE_PAGE_TIMEOUT:
    CommandWritePageTimeOut(input_address);
    break;

  case HCI_CMD_WRITE_SCAN_ENABLE:
    CommandWriteScanEnable(input_address);
    break;

  case HCI_CMD_WRITE_INQUIRY_MODE:
    CommandWriteInquiryMode(input_address);
    break;

  case HCI_CMD_WRITE_PAGE_SCAN_TYPE:
    CommandWritePageScanType(input_address);
    break;

  case HCI_CMD_SET_EVENT_FILTER:
    CommandSetEventFilter(input_address);
    break;

  case HCI_CMD_INQUIRY:
    CommandInquiry(input_address);
    break;

  case HCI_CMD_WRITE_INQUIRY_SCAN_TYPE:
    CommandWriteInquiryScanType(input_address);
    break;

  // vendor specific...
  case 0xFC4C:
    CommandVendorSpecific_FC4C(input_address, ctrl_message.length - 3);
    break;

  case 0xFC4F:
    CommandVendorSpecific_FC4F(input_address, ctrl_message.length - 3);
    break;

  case HCI_CMD_INQUIRY_CANCEL:
    CommandInquiryCancel(input_address);
    break;

  case HCI_CMD_REMOTE_NAME_REQ:
    CommandRemoteNameReq(input_address);
    break;

  case HCI_CMD_CREATE_CON:
    CommandCreateCon(input_address);
    break;

  case HCI_CMD_ACCEPT_CON:
    CommandAcceptCon(input_address);
    break;

  case HCI_CMD_CHANGE_CON_PACKET_TYPE:
    CommandChangeConPacketType(input_address);
    break;

  case HCI_CMD_READ_CLOCK_OFFSET:
    CommandReadClockOffset(input_address);
    break;

  case HCI_CMD_READ_REMOTE_VER_INFO:
    CommandReadRemoteVerInfo(input_address);
    break;

  case HCI_CMD_READ_REMOTE_FEATURES:
    CommandReadRemoteFeatures(input_address);
    break;

  case HCI_CMD_WRITE_LINK_POLICY_SETTINGS:
    CommandWriteLinkPolicy(input_address);
    break;

  case HCI_CMD_AUTH_REQ:
    CommandAuthenticationRequested(input_address);
    break;

  case HCI_CMD_SNIFF_MODE:
    CommandSniffMode(input_address);
    break;

  case HCI_CMD_DISCONNECT:
    CommandDisconnect(input_address);
    break;

  case HCI_CMD_WRITE_LINK_SUPERVISION_TIMEOUT:
    CommandWriteLinkSupervisionTimeout(input_address);
    break;

  case HCI_CMD_LINK_KEY_NEG_REP:
    CommandLinkKeyNegRep(input_address);
    break;

  case HCI_CMD_LINK_KEY_REP:
    CommandLinkKeyRep(input_address);
    break;

  case HCI_CMD_DELETE_STORED_LINK_KEY:
    CommandDeleteStoredLinkKey(input_address);
    break;

  default:
    // send fake okay msg...
    SendEventCommandComplete(msg.Opcode, nullptr, 0);

    if (ogf == HCI_OGF_VENDOR)
    {
      ERROR_LOG(IOS_WIIMOTE, "Command: vendor specific: %#06x (ocf: %#x)", (unsigned)msg.Opcode,
                (unsigned)ocf);
      for (int i = 0; i < msg.len; i++)
      {
        ERROR_LOG(IOS_WIIMOTE, "  0x02%#x", (unsigned)mem_read_u8(&memory, input_address + i));
      }
    }
    else
    {
      DEBUG_ASSERT_MSG(IOS_WIIMOTE, 0, "Unknown USB_IOCTL_CTRLMSG: %#06x (ocf: %#04x ogf %#04x)",
                       (unsigned)msg.Opcode, (unsigned)ocf, (unsigned)ogf);
    }
    break;
  }

  // HCI command is finished, send a reply to command
  ios_kernel_reply(kernel, &ctrl_message.ios_request, ctrl_message.length);
}

//
//
// --- command helper
//
//
void BluetoothEmuDevice::CommandInquiry(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // Inquiry should not be called normally
  hci_inquiry_cp inquiry;
  mem_copy_from_emu(&memory, &inquiry, input_address, sizeof(inquiry));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_INQUIRY:");
  DEBUG_LOG(IOS_WIIMOTE, "write:");
  DEBUG_LOG(IOS_WIIMOTE, "  LAP[0]: %#04x", (unsigned)inquiry.lap[0]);
  DEBUG_LOG(IOS_WIIMOTE, "  LAP[1]: %#04x", (unsigned)inquiry.lap[1]);
  DEBUG_LOG(IOS_WIIMOTE, "  LAP[2]: %#04x", (unsigned)inquiry.lap[2]);
  DEBUG_LOG(IOS_WIIMOTE, "  inquiry_length: %u (N x 1.28) sec", (unsigned)inquiry.inquiry_length);
  DEBUG_LOG(IOS_WIIMOTE, "  num_responses: %u (N x 1.28) sec", (unsigned)inquiry.num_responses);

  SendEventCommandStatus(HCI_CMD_INQUIRY);
  SendEventInquiryResponse();
}

void BluetoothEmuDevice::CommandInquiryCancel(u32 input_address)
{
  hci_inquiry_cancel_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_INQUIRY_CANCEL");

  SendEventCommandComplete(HCI_CMD_INQUIRY_CANCEL, &reply, sizeof(hci_inquiry_cancel_rp));
}

void BluetoothEmuDevice::CommandCreateCon(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_create_con_cp create_connection;
  mem_copy_from_emu(&memory, &create_connection, input_address, sizeof(create_connection));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_CREATE_CON");
  DEBUG_LOG(IOS_WIIMOTE, "Input:");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)create_connection.bdaddr[0], (unsigned)create_connection.bdaddr[1],
            (unsigned)create_connection.bdaddr[2], (unsigned)create_connection.bdaddr[3],
            (unsigned)create_connection.bdaddr[4], (unsigned)create_connection.bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  pkt_type: %u", (unsigned)create_connection.pkt_type);
  DEBUG_LOG(IOS_WIIMOTE, "  page_scan_rep_mode: %u",
            (unsigned)create_connection.page_scan_rep_mode);
  DEBUG_LOG(IOS_WIIMOTE, "  page_scan_mode: %u", (unsigned)create_connection.page_scan_mode);
  DEBUG_LOG(IOS_WIIMOTE, "  clock_offset: %u", (unsigned)create_connection.clock_offset);
  DEBUG_LOG(IOS_WIIMOTE, "  accept_role_switch: %u",
            (unsigned)create_connection.accept_role_switch);

  SendEventCommandStatus(HCI_CMD_CREATE_CON);

  WiimoteDevice* wiimote = AccessWiimote(create_connection.bdaddr);
  const bool successful = wiimote && wiimote->EventConnectionRequest();

  // Status 0x08 (Connection Timeout) if WiimoteDevice does not accept the connection.
  SendEventConnectionComplete(create_connection.bdaddr, successful ? 0x00 : 0x08);
}

void BluetoothEmuDevice::CommandDisconnect(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_discon_cp disconnect;
  mem_copy_from_emu(&memory, &disconnect, input_address, sizeof(disconnect));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_DISCONNECT");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)disconnect.con_handle);
  DEBUG_LOG(IOS_WIIMOTE, "  Reason: %#04x", (unsigned)disconnect.reason);

  SendEventCommandStatus(HCI_CMD_DISCONNECT);
  SendEventDisconnect(disconnect.con_handle, disconnect.reason);

  WiimoteDevice* wiimote = AccessWiimote(disconnect.con_handle);
  if (wiimote)
    wiimote->EventDisconnect(disconnect.reason);
}

void BluetoothEmuDevice::CommandAcceptCon(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_accept_con_cp accept_connection;
  mem_copy_from_emu(&memory, &accept_connection, input_address, sizeof(accept_connection));

  static constexpr const char* roles[] = {
      "Master (0x00)",
      "Slave (0x01)",
  };

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_ACCEPT_CON");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)accept_connection.bdaddr[0], (unsigned)accept_connection.bdaddr[1],
            (unsigned)accept_connection.bdaddr[2], (unsigned)accept_connection.bdaddr[3],
            (unsigned)accept_connection.bdaddr[4], (unsigned)accept_connection.bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  role: %s", roles[accept_connection.role]);

  SendEventCommandStatus(HCI_CMD_ACCEPT_CON);

  WiimoteDevice* wiimote = AccessWiimote(accept_connection.bdaddr);
  const bool successful = wiimote && wiimote->EventConnectionAccept();

  if (successful)
  {
    // This connection wants to be the master.
    // The controller performs a master-slave switch and notifies the host.
    if (accept_connection.role == 0)
      SendEventRoleChange(accept_connection.bdaddr, true);

    SendEventConnectionComplete(accept_connection.bdaddr, 0x00);
  }
  else
  {
    // Status 0x08 (Connection Timeout) if WiimoteDevice no longer wants this connection.
    SendEventConnectionComplete(accept_connection.bdaddr, 0x08);
  }
}

void BluetoothEmuDevice::CommandLinkKeyRep(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_link_key_rep_cp key_rep;
  mem_copy_from_emu(&memory, &key_rep, input_address, sizeof(key_rep));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_LINK_KEY_REP");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)key_rep.bdaddr[0],
            (unsigned)key_rep.bdaddr[1], (unsigned)key_rep.bdaddr[2], (unsigned)key_rep.bdaddr[3],
            (unsigned)key_rep.bdaddr[4], (unsigned)key_rep.bdaddr[5]);

  hci_link_key_rep_rp reply;
  reply.status = 0x00;
  memcpy(reply.bdaddr, key_rep.bdaddr, sizeof(bdaddr_t));

  SendEventCommandComplete(HCI_CMD_LINK_KEY_REP, &reply, sizeof(hci_link_key_rep_rp));
}

void BluetoothEmuDevice::CommandLinkKeyNegRep(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_link_key_neg_rep_cp key_neg;
  mem_copy_from_emu(&memory, &key_neg, input_address, sizeof(key_neg));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_LINK_KEY_NEG_REP");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)key_neg.bdaddr[0],
            (unsigned)key_neg.bdaddr[1], (unsigned)key_neg.bdaddr[2], (unsigned)key_neg.bdaddr[3],
            (unsigned)key_neg.bdaddr[4], (unsigned)key_neg.bdaddr[5]);

  hci_link_key_neg_rep_rp reply;
  reply.status = 0x00;
  memcpy(reply.bdaddr, key_neg.bdaddr, sizeof(bdaddr_t));

  SendEventCommandComplete(HCI_CMD_LINK_KEY_NEG_REP, &reply, sizeof(hci_link_key_neg_rep_rp));
}

void BluetoothEmuDevice::CommandChangeConPacketType(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_change_con_pkt_type_cp change_packet_type;
  mem_copy_from_emu(&memory, &change_packet_type, input_address, sizeof(change_packet_type));

  // ntd stack sets packet type 0xcc18, which is HCI_PKT_DH5 | HCI_PKT_DM5 | HCI_PKT_DH1 |
  // HCI_PKT_DM1
  // dunno what to do...run awayyyyyy!
  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_CHANGE_CON_PACKET_TYPE");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)change_packet_type.con_handle);
  DEBUG_LOG(IOS_WIIMOTE, "  PacketType: %#06x", (unsigned)change_packet_type.pkt_type);

  SendEventCommandStatus(HCI_CMD_CHANGE_CON_PACKET_TYPE);
  SendEventConPacketTypeChange(change_packet_type.con_handle, change_packet_type.pkt_type);
}

void BluetoothEmuDevice::CommandAuthenticationRequested(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_auth_req_cp auth_req;
  mem_copy_from_emu(&memory, &auth_req, input_address, sizeof(auth_req));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_AUTH_REQ");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)auth_req.con_handle);

  SendEventCommandStatus(HCI_CMD_AUTH_REQ);
  SendEventAuthenticationCompleted(auth_req.con_handle);
}

void BluetoothEmuDevice::CommandRemoteNameReq(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_remote_name_req_cp remote_name_req;
  mem_copy_from_emu(&memory, &remote_name_req, input_address, sizeof(remote_name_req));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_REMOTE_NAME_REQ");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)remote_name_req.bdaddr[0],
            (unsigned)remote_name_req.bdaddr[1], (unsigned)remote_name_req.bdaddr[2],
            (unsigned)remote_name_req.bdaddr[3], (unsigned)remote_name_req.bdaddr[4],
            (unsigned)remote_name_req.bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  page_scan_rep_mode: %u", (unsigned)remote_name_req.page_scan_rep_mode);
  DEBUG_LOG(IOS_WIIMOTE, "  page_scan_mode: %u", (unsigned)remote_name_req.page_scan_mode);
  DEBUG_LOG(IOS_WIIMOTE, "  clock_offset: %u", (unsigned)remote_name_req.clock_offset);

  SendEventCommandStatus(HCI_CMD_REMOTE_NAME_REQ);
  SendEventRemoteNameReq(remote_name_req.bdaddr);
}

void BluetoothEmuDevice::CommandReadRemoteFeatures(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_read_remote_features_cp read_remote_features;
  mem_copy_from_emu(&memory, &read_remote_features, input_address, sizeof(read_remote_features));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_REMOTE_FEATURES");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)read_remote_features.con_handle);

  SendEventCommandStatus(HCI_CMD_READ_REMOTE_FEATURES);
  SendEventReadRemoteFeatures(read_remote_features.con_handle);
}

void BluetoothEmuDevice::CommandReadRemoteVerInfo(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_read_remote_ver_info_cp read_remote_ver_info;
  mem_copy_from_emu(&memory, &read_remote_ver_info, input_address, sizeof(read_remote_ver_info));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_REMOTE_VER_INFO");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#04x", (unsigned)read_remote_ver_info.con_handle);

  SendEventCommandStatus(HCI_CMD_READ_REMOTE_VER_INFO);
  SendEventReadRemoteVerInfo(read_remote_ver_info.con_handle);
}

void BluetoothEmuDevice::CommandReadClockOffset(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_read_clock_offset_cp read_clock_offset;
  mem_copy_from_emu(&memory, &read_clock_offset, input_address, sizeof(read_clock_offset));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_CLOCK_OFFSET");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#04x", (unsigned)read_clock_offset.con_handle);

  SendEventCommandStatus(HCI_CMD_READ_CLOCK_OFFSET);
  SendEventReadClockOffsetComplete(read_clock_offset.con_handle);
}

void BluetoothEmuDevice::CommandSniffMode(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_sniff_mode_cp sniff_mode;
  mem_copy_from_emu(&memory, &sniff_mode, input_address, sizeof(sniff_mode));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_SNIFF_MODE");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)sniff_mode.con_handle);
  DEBUG_LOG(IOS_WIIMOTE, "  max_interval: %g msec", sniff_mode.max_interval * .625);
  DEBUG_LOG(IOS_WIIMOTE, "  min_interval: %g msec", sniff_mode.min_interval * .625);
  DEBUG_LOG(IOS_WIIMOTE, "  attempt: %g msec", sniff_mode.attempt * 1.25);
  DEBUG_LOG(IOS_WIIMOTE, "  timeout: %g msec", sniff_mode.timeout * 1.25);

  SendEventCommandStatus(HCI_CMD_SNIFF_MODE);
  SendEventModeChange(sniff_mode.con_handle, 0x02, sniff_mode.max_interval);  // 0x02 - sniff mode
}

void BluetoothEmuDevice::CommandWriteLinkPolicy(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_link_policy_settings_cp link_policy;
  mem_copy_from_emu(&memory, &link_policy, input_address, sizeof(link_policy));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_LINK_POLICY_SETTINGS");
  DEBUG_LOG(IOS_WIIMOTE, "  ConnectionHandle: %#06x", (unsigned)link_policy.con_handle);
  DEBUG_LOG(IOS_WIIMOTE, "  Policy: %#06x", (unsigned)link_policy.settings);

  SendEventCommandStatus(HCI_CMD_WRITE_LINK_POLICY_SETTINGS);
}

void BluetoothEmuDevice::CommandReset(u32 input_address)
{
  hci_status_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_RESET");
  SendEventCommandComplete(HCI_CMD_RESET, &reply, sizeof(hci_status_rp));

  // TODO: We should actually reset connections and channels and everything here.
}

void BluetoothEmuDevice::CommandSetEventFilter(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_set_event_filter_cp set_event_filter;
  mem_copy_from_emu(&memory, &set_event_filter, input_address, sizeof(set_event_filter));

  // It looks like software only ever sets a "new device inquiry response" filter.
  // This is one we can safely ignore because of our fake inquiry implementation
  // and documentation says controllers can opt to not implement this filter anyways.

  // TODO: There should be a warn log if an actual filter is being set.

  hci_set_event_filter_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_SET_EVENT_FILTER:");
  DEBUG_LOG(IOS_WIIMOTE, "  filter_type: %u", (unsigned)set_event_filter.filter_type);
  DEBUG_LOG(IOS_WIIMOTE, "  filter_condition_type: %u",
            (unsigned)set_event_filter.filter_condition_type);

  SendEventCommandComplete(HCI_CMD_SET_EVENT_FILTER, &reply, sizeof(hci_set_event_filter_rp));
}

void BluetoothEmuDevice::CommandWritePinType(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_pin_type_cp write_pin_type;
  mem_copy_from_emu(&memory, &write_pin_type, input_address, sizeof(write_pin_type));

  hci_write_pin_type_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_PIN_TYPE:");
  DEBUG_LOG(IOS_WIIMOTE, "  pin_type: %x", (unsigned)write_pin_type.pin_type);

  SendEventCommandComplete(HCI_CMD_WRITE_PIN_TYPE, &reply, sizeof(hci_write_pin_type_rp));
}

void BluetoothEmuDevice::CommandReadStoredLinkKey(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_read_stored_link_key_cp read_stored_link_key;
  mem_copy_from_emu(&memory, &read_stored_link_key, input_address, sizeof(read_stored_link_key));

  hci_read_stored_link_key_rp reply;
  reply.status = 0x00;
  reply.num_keys_read = 0;
  reply.max_num_keys = 255;

  if (read_stored_link_key.read_all == 1)
    reply.num_keys_read = static_cast<u16>(MAX_BBMOTES);
  else
    ERROR_LOG(IOS_WIIMOTE, "CommandReadStoredLinkKey isn't looking for all devices");

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_STORED_LINK_KEY:");
  DEBUG_LOG(IOS_WIIMOTE, "input:");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)read_stored_link_key.bdaddr[0], (unsigned)read_stored_link_key.bdaddr[1],
            (unsigned)read_stored_link_key.bdaddr[2], (unsigned)read_stored_link_key.bdaddr[3],
            (unsigned)read_stored_link_key.bdaddr[4], (unsigned)read_stored_link_key.bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  read_all: %u", (unsigned)read_stored_link_key.read_all);
  DEBUG_LOG(IOS_WIIMOTE, "return:");
  DEBUG_LOG(IOS_WIIMOTE, "  max_num_keys: %u", (unsigned)reply.max_num_keys);
  DEBUG_LOG(IOS_WIIMOTE, "  num_keys_read: %u", (unsigned)reply.num_keys_read);

  SendEventLinkKeyNotification(static_cast<u8>(reply.num_keys_read));
  SendEventCommandComplete(HCI_CMD_READ_STORED_LINK_KEY, &reply,
                           sizeof(hci_read_stored_link_key_rp));
}

void BluetoothEmuDevice::CommandDeleteStoredLinkKey(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_delete_stored_link_key_cp delete_stored_link_key;
  mem_copy_from_emu(&memory, &delete_stored_link_key, input_address,
                    sizeof(delete_stored_link_key));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_OCF_DELETE_STORED_LINK_KEY");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)delete_stored_link_key.bdaddr[0], (unsigned)delete_stored_link_key.bdaddr[1],
            (unsigned)delete_stored_link_key.bdaddr[2], (unsigned)delete_stored_link_key.bdaddr[3],
            (unsigned)delete_stored_link_key.bdaddr[4], (unsigned)delete_stored_link_key.bdaddr[5]);
  DEBUG_LOG(IOS_WIIMOTE, "  delete_all: %#x", (unsigned)delete_stored_link_key.delete_all);

  const WiimoteDevice* wiimote = AccessWiimote(delete_stored_link_key.bdaddr);
  if (wiimote == nullptr)
    return;

  hci_delete_stored_link_key_rp reply;
  reply.status = 0x00;
  reply.num_keys_deleted = 0;

  SendEventCommandComplete(HCI_CMD_DELETE_STORED_LINK_KEY, &reply,
                           sizeof(hci_delete_stored_link_key_rp));

  ERROR_LOG(IOS_WIIMOTE, "HCI: CommandDeleteStoredLinkKey... Probably the security for linking "
                         "has failed. Could be a problem with loading the SCONF");
}

void BluetoothEmuDevice::CommandWriteLocalName(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_local_name_cp write_local_name;
  mem_copy_from_emu(&memory, &write_local_name, input_address, sizeof(write_local_name));

  hci_write_local_name_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_LOCAL_NAME:");
  DEBUG_LOG(IOS_WIIMOTE, "  local_name: %s", write_local_name.name);

  SendEventCommandComplete(HCI_CMD_WRITE_LOCAL_NAME, &reply, sizeof(hci_write_local_name_rp));
}

void BluetoothEmuDevice::CommandWritePageTimeOut(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_page_timeout_cp write_page_timeout;
  mem_copy_from_emu(&memory, &write_page_timeout, input_address, sizeof(write_page_timeout));

  hci_host_buffer_size_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_PAGE_TIMEOUT:");
  DEBUG_LOG(IOS_WIIMOTE, "  timeout: %u", (unsigned)write_page_timeout.timeout);

  SendEventCommandComplete(HCI_CMD_WRITE_PAGE_TIMEOUT, &reply, sizeof(hci_host_buffer_size_rp));
}

void BluetoothEmuDevice::CommandWriteScanEnable(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_scan_enable_cp write_scan_enable;
  mem_copy_from_emu(&memory, &write_scan_enable, input_address, sizeof(write_scan_enable));

  m_scan_enable = write_scan_enable.scan_enable;

  hci_write_scan_enable_rp reply;
  reply.status = 0x00;

  static constexpr const char* scanning[] = {
      "HCI_NO_SCAN_ENABLE",
      "HCI_INQUIRY_SCAN_ENABLE",
      "HCI_PAGE_SCAN_ENABLE",
      "HCI_INQUIRY_AND_PAGE_SCAN_ENABLE",
  };

  DEBUG_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_SCAN_ENABLE: (%#04x)",
            (unsigned)write_scan_enable.scan_enable);
  DEBUG_LOG(IOS_WIIMOTE, "  scan_enable: %s", scanning[write_scan_enable.scan_enable]);

  SendEventCommandComplete(HCI_CMD_WRITE_SCAN_ENABLE, &reply, sizeof(hci_write_scan_enable_rp));
}

void BluetoothEmuDevice::CommandWriteUnitClass(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_unit_class_cp write_unit_class;
  mem_copy_from_emu(&memory, &write_unit_class, input_address, sizeof(write_unit_class));

  hci_write_unit_class_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_UNIT_CLASS:");
  DEBUG_LOG(IOS_WIIMOTE, "  COD[0]: %#04x", (unsigned)write_unit_class.uclass[0]);
  DEBUG_LOG(IOS_WIIMOTE, "  COD[1]: %#04x", (unsigned)write_unit_class.uclass[1]);
  DEBUG_LOG(IOS_WIIMOTE, "  COD[2]: %#04x", (unsigned)write_unit_class.uclass[2]);

  SendEventCommandComplete(HCI_CMD_WRITE_UNIT_CLASS, &reply, sizeof(hci_write_unit_class_rp));
}

void BluetoothEmuDevice::CommandHostBufferSize(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_host_buffer_size_cp host_buffer_size;
  mem_copy_from_emu(&memory, &host_buffer_size, input_address, sizeof(host_buffer_size));

  hci_host_buffer_size_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_HOST_BUFFER_SIZE:");
  DEBUG_LOG(IOS_WIIMOTE, "  max_acl_size: %u", (unsigned)host_buffer_size.max_acl_size);
  DEBUG_LOG(IOS_WIIMOTE, "  max_sco_size: %u", (unsigned)host_buffer_size.max_sco_size);
  DEBUG_LOG(IOS_WIIMOTE, "  num_acl_pkts: %u", (unsigned)host_buffer_size.num_acl_pkts);
  DEBUG_LOG(IOS_WIIMOTE, "  num_sco_pkts: %u", (unsigned)host_buffer_size.num_sco_pkts);

  SendEventCommandComplete(HCI_CMD_HOST_BUFFER_SIZE, &reply, sizeof(hci_host_buffer_size_rp));
}

void BluetoothEmuDevice::CommandWriteLinkSupervisionTimeout(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_link_supervision_timeout_cp supervision;
  mem_copy_from_emu(&memory, &supervision, input_address, sizeof(supervision));

  // timeout of 0 means timing out is disabled
  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_LINK_SUPERVISION_TIMEOUT");
  DEBUG_LOG(IOS_WIIMOTE, "  con_handle: %#06x", (unsigned)supervision.con_handle);
  DEBUG_LOG(IOS_WIIMOTE, "  timeout: %#04x", (unsigned)supervision.timeout);

  hci_write_link_supervision_timeout_rp reply;
  reply.status = 0x00;
  reply.con_handle = supervision.con_handle;

  SendEventCommandComplete(HCI_CMD_WRITE_LINK_SUPERVISION_TIMEOUT, &reply,
                           sizeof(hci_write_link_supervision_timeout_rp));
}

void BluetoothEmuDevice::CommandWriteInquiryScanType(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_inquiry_scan_type_cp set_event_filter;
  mem_copy_from_emu(&memory, &set_event_filter, input_address, sizeof(set_event_filter));

  hci_write_inquiry_scan_type_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_INQUIRY_SCAN_TYPE:");
  DEBUG_LOG(IOS_WIIMOTE, "  type: %u", (unsigned)set_event_filter.type);

  SendEventCommandComplete(HCI_CMD_WRITE_INQUIRY_SCAN_TYPE, &reply,
                           sizeof(hci_write_inquiry_scan_type_rp));
}

void BluetoothEmuDevice::CommandWriteInquiryMode(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_inquiry_mode_cp inquiry_mode;
  mem_copy_from_emu(&memory, &inquiry_mode, input_address, sizeof(inquiry_mode));

  hci_write_inquiry_mode_rp reply;
  reply.status = 0x00;

  // TODO: Software seems to set an RSSI mode but our fake inquiries generate standard events.

  static constexpr const char* inquiry_mode_tag[] = {
      "Standard Inquiry Result event format (default)",
      "Inquiry Result format with RSSI",
      "Inquiry Result with RSSI format or Extended Inquiry Result format",
  };
  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_INQUIRY_MODE:");
  DEBUG_LOG(IOS_WIIMOTE, "  mode: %s", inquiry_mode_tag[inquiry_mode.mode]);

  SendEventCommandComplete(HCI_CMD_WRITE_INQUIRY_MODE, &reply, sizeof(hci_write_inquiry_mode_rp));
}

void BluetoothEmuDevice::CommandWritePageScanType(u32 input_address)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  hci_write_page_scan_type_cp write_page_scan_type;
  mem_copy_from_emu(&memory, &write_page_scan_type, input_address, sizeof(write_page_scan_type));

  hci_write_page_scan_type_rp reply;
  reply.status = 0x00;

  static constexpr const char* page_scan_type[] = {
      "Mandatory: Standard Scan (default)",
      "Optional: Interlaced Scan",
  };

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_WRITE_PAGE_SCAN_TYPE:");
  DEBUG_LOG(IOS_WIIMOTE, "  type: %s", page_scan_type[write_page_scan_type.type]);

  SendEventCommandComplete(HCI_CMD_WRITE_PAGE_SCAN_TYPE, &reply,
                           sizeof(hci_write_page_scan_type_rp));
}

void BluetoothEmuDevice::CommandReadLocalVer(u32 input_address)
{
  hci_read_local_ver_rp reply;
  reply.status = 0x00;
  reply.hci_version = 0x03;       // HCI version: 1.1
  reply.hci_revision = 0x40a7;    // current revision (?)
  reply.lmp_version = 0x03;       // LMP version: 1.1
  reply.manufacturer = 0x000F;    // manufacturer: reserved for tests
  reply.lmp_subversion = 0x430e;  // LMP subversion

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_LOCAL_VER:");
  DEBUG_LOG(IOS_WIIMOTE, "return:");
  DEBUG_LOG(IOS_WIIMOTE, "  status:         %u", (unsigned)reply.status);
  DEBUG_LOG(IOS_WIIMOTE, "  hci_revision:   %u", (unsigned)reply.hci_revision);
  DEBUG_LOG(IOS_WIIMOTE, "  lmp_version:    %u", (unsigned)reply.lmp_version);
  DEBUG_LOG(IOS_WIIMOTE, "  manufacturer:   %u", (unsigned)reply.manufacturer);
  DEBUG_LOG(IOS_WIIMOTE, "  lmp_subversion: %u", (unsigned)reply.lmp_subversion);

  SendEventCommandComplete(HCI_CMD_READ_LOCAL_VER, &reply, sizeof(hci_read_local_ver_rp));
}

void BluetoothEmuDevice::CommandReadLocalFeatures(u32 input_address)
{
  hci_read_local_features_rp reply;
  reply.status = 0x00;
  reply.features[0] = 0xFF;
  reply.features[1] = 0xFF;
  reply.features[2] = 0x8D;
  reply.features[3] = 0xFE;
  reply.features[4] = 0x9B;
  reply.features[5] = 0xF9;
  reply.features[6] = 0x00;
  reply.features[7] = 0x80;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_LOCAL_FEATURES:");
  DEBUG_LOG(IOS_WIIMOTE, "return:");
  DEBUG_LOG(IOS_WIIMOTE, "  features: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
            (unsigned)reply.features[0], (unsigned)reply.features[1], (unsigned)reply.features[2],
            (unsigned)reply.features[3], (unsigned)reply.features[4], (unsigned)reply.features[5],
            (unsigned)reply.features[6], (unsigned)reply.features[7]);

  SendEventCommandComplete(HCI_CMD_READ_LOCAL_FEATURES, &reply, sizeof(hci_read_local_features_rp));
}

void BluetoothEmuDevice::CommandReadBufferSize(u32 input_address)
{
  hci_read_buffer_size_rp reply;
  reply.status = 0x00;
  reply.max_acl_size = ACL_PKT_SIZE;
  // Due to how the widcomm stack which Nintendo uses is coded, we must never
  // let the stack think the controller is buffering more than 10 data packets
  // - it will cause a u8 underflow and royally screw things up.
  reply.num_acl_pkts = ACL_PKT_NUM;
  reply.max_sco_size = SCO_PKT_SIZE;
  reply.num_sco_pkts = SCO_PKT_NUM;

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_BUFFER_SIZE:");
  DEBUG_LOG(IOS_WIIMOTE, "return:");
  DEBUG_LOG(IOS_WIIMOTE, "  max_acl_size: %u", (unsigned)reply.max_acl_size);
  DEBUG_LOG(IOS_WIIMOTE, "  num_acl_pkts: %u", (unsigned)reply.num_acl_pkts);
  DEBUG_LOG(IOS_WIIMOTE, "  max_sco_size: %u", (unsigned)reply.max_sco_size);
  DEBUG_LOG(IOS_WIIMOTE, "  num_sco_pkts: %u", (unsigned)reply.num_sco_pkts);

  SendEventCommandComplete(HCI_CMD_READ_BUFFER_SIZE, &reply, sizeof(hci_read_buffer_size_rp));
}

void BluetoothEmuDevice::CommandReadBDAdrr(u32 input_address)
{
  hci_read_bdaddr_rp reply;
  reply.status = 0x00;
  memcpy(reply.bdaddr, m_controller_bd, sizeof(bdaddr_t));

  INFO_LOG(IOS_WIIMOTE, "Command: HCI_CMD_READ_BDADDR:");
  DEBUG_LOG(IOS_WIIMOTE, "return:");
  DEBUG_LOG(IOS_WIIMOTE, "  bd: %02x:%02x:%02x:%02x:%02x:%02x", (unsigned)reply.bdaddr[0],
            (unsigned)reply.bdaddr[1], (unsigned)reply.bdaddr[2], (unsigned)reply.bdaddr[3],
            (unsigned)reply.bdaddr[4], (unsigned)reply.bdaddr[5]);

  SendEventCommandComplete(HCI_CMD_READ_BDADDR, &reply, sizeof(hci_read_bdaddr_rp));
}

void BluetoothEmuDevice::CommandVendorSpecific_FC4F(u32 input_address, u32 size)
{
  // callstack...
  // BTM_VendorSpecificCommad()
  // WUDiRemovePatch()
  // WUDiAppendRuntimePatch()
  // WUDiGetFirmwareVersion()
  // WUDiStackSetupComplete()

  hci_status_rp reply;
  reply.status = 0x00;

  INFO_LOG(IOS_WIIMOTE, "Command: CommandVendorSpecific_FC4F: (callstack WUDiRemovePatch)");
  DEBUG_LOG(IOS_WIIMOTE, "Input (size %#x):", size);

  Dolphin_Debugger::PrintDataBuffer(GetSystem(), COMMON_LOG_IOS_WIIMOTE, input_address, size,
                                    "Data: ");

  SendEventCommandComplete(0xFC4F, &reply, sizeof(hci_status_rp));
}

void BluetoothEmuDevice::CommandVendorSpecific_FC4C(u32 input_address, u32 size)
{
  hci_status_rp reply;
  reply.status = 0x00;

  DEBUG_LOG(IOS_WIIMOTE, "Command: CommandVendorSpecific_FC4C:");
  DEBUG_LOG(IOS_WIIMOTE, "Input (size %#x):", size);
  Dolphin_Debugger::PrintDataBuffer(GetSystem(), COMMON_LOG_IOS_WIIMOTE, input_address, size,
                                    "Data: ");

  SendEventCommandComplete(0xFC4C, &reply, sizeof(hci_status_rp));
}

WiimoteDevice* BluetoothEmuDevice::AccessWiimoteByIndex(std::size_t index)
{
  if (index < MAX_BBMOTES)
    return m_wiimotes[index];

  return nullptr;
}

u16 BluetoothEmuDevice::GetConnectionHandle(const bdaddr_t& address)
{
  // Handles are normally generated per connection but HLE allows fixed values for each remote.
  return 0x100 + address[BLUETOOTH_BDADDR_SIZE - 1];
}

u32 BluetoothEmuDevice::GetWiimoteNumberFromConnectionHandle(u16 connection_handle)
{
  // Fixed handle values are generated in GetConnectionHandle.
  return connection_handle & 0xff;
}

WiimoteDevice* BluetoothEmuDevice::AccessWiimote(const bdaddr_t& address)
{
  // Fixed bluetooth addresses are generated in WiimoteDevice::WiimoteDevice.
  const auto wiimote = AccessWiimoteByIndex(address[BLUETOOTH_BDADDR_SIZE - 1]);

  if (wiimote && memcmp(wiimote->GetBD(), address, sizeof(bdaddr_t)) == 0)
    return wiimote;

  return nullptr;
}

WiimoteDevice* BluetoothEmuDevice::AccessWiimote(u16 connection_handle)
{
  const auto wiimote =
      AccessWiimoteByIndex(GetWiimoteNumberFromConnectionHandle(connection_handle));

  if (wiimote)
    return wiimote;

  ERROR_LOG(IOS_WIIMOTE, "Can't find Wiimote by connection handle %02x",
            (unsigned)connection_handle);
  PanicAlert("Can't find Wii Remote by connection handle %02x", (unsigned)connection_handle);

  return nullptr;
}

static ios_device_t* FindBluetoothDevice()
{
  ios_kernel_t* const ios = Core::System::GetInstance().GetIOS();
  return ios ? ios_kernel_find_device(ios, "/dev/usb/oh1/57e/305") : nullptr;
}

BluetoothEmuDevice* GetBluetoothEmuDevice()
{
  if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    return nullptr;
  return static_cast<BluetoothEmuDevice*>(FindBluetoothDevice());
}

BluetoothRealDevice* GetBluetoothRealDevice()
{
  if (!config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    return nullptr;
  return static_cast<BluetoothRealDevice*>(FindBluetoothDevice());
}
}  // namespace IOS::HLE
