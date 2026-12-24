// Copyright 2024 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceModem.h"

#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

namespace ExpansionInterface
{

// A receive ring this size holds dozens of frames; the guest drains it long before then.
constexpr size_t MODEM_RECEIVE_RING_SIZE = 256 * 1024;

CEXIModem::CEXIModem(Core::System& system_, ModemDeviceType modem_type)
    : exi_device_t{&system_, EXI_CLASS_MODEM, EXI_DEVICE_NONE}, m_system(system_)
{
  retro_spsc_init(&m_receive_buffer, MODEM_RECEIVE_RING_SIZE);
  switch (modem_type)
  {
  case ModemDeviceType::TAPSERVER:
  {
    char* const destination = config_get_string(&MAIN_MODEM_TAPSERVER_DESTINATION);
    m_network_interface = new TAPServerNetworkInterface(this, destination);
    std::free(destination);
    INFO_LOG(SP1, "Created tapserver physical network interface.");
    break;
  }
  }

  m_regs[Register::DEVICE_TYPE] = 0x02;
  m_regs[Register::INTERRUPT_MASK] = 0x02;
}

CEXIModem::~CEXIModem()
{
  m_network_interface->RecvStop();
  m_network_interface->Deactivate();
  delete m_network_interface;
  retro_spsc_free(&m_receive_buffer);
}

void CEXIModem::SetCS(u32 cs)
{
  m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
}

bool CEXIModem::IsInterruptSet()
{
  SyncReceiveState();
  return !!(m_regs[Register::INTERRUPT_MASK] & m_regs[Register::PENDING_INTERRUPT_MASK]);
}

void CEXIModem::ImmWrite(u32 data, u32 size)
{
  if (m_transfer_descriptor == INVALID_TRANSFER_DESCRIPTOR)
  {
    m_transfer_descriptor = data;
    if (m_transfer_descriptor == 0x00008000)
    {  // Reset
      m_network_interface->RecvStop();
      m_network_interface->Deactivate();
      m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
    }
  }
  else if (!IsWriteTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI IMM write %x (%u bytes) after read command %x", data, size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
  else if (IsModemTransfer(m_transfer_descriptor))
  {  // Write AT command buffer or packet send buffer
    const u32 be_data = htonl(data);
    HandleWriteModemTransfer(&be_data, size);
  }
  else
  {  // Write device register
    u8 reg_num = static_cast<uint8_t>((m_transfer_descriptor >> 24) & 0x1F);
    bool should_update_interrupts = false;
    for (; size && reg_num < sizeof(m_regs); size--)
    {
      should_update_interrupts |=
          ((reg_num == Register::INTERRUPT_MASK) || (reg_num == Register::PENDING_INTERRUPT_MASK));
      m_regs[reg_num++] = (data >> 24);
      data <<= 8;
    }
    if (should_update_interrupts)
    {
      exi_schedule_update_interrupts(&m_system.GetExpansionInterface(), CT_FROM_CPU, 0);
    }
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
}

void CEXIModem::DMAWrite(u32 addr, u32 size)
{
  if (m_transfer_descriptor == INVALID_TRANSFER_DESCRIPTOR)
  {
    ERROR_LOG(SP1, "Received EXI DMA write %x (%u bytes) after read command %x", addr, size,
              m_transfer_descriptor);
  }
  else if (!IsWriteTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI DMA write %x (%u bytes) after read command %x", addr, size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
  else if (!IsModemTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI DMA write %x (%u bytes) to registers %x", addr, size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
  else
  {
    auto& memory = m_system.GetMemory();
    const u8* const data = mem_get_pointer_for_range(&memory, addr, size);
    // a buffer that is not in emulated memory is not sent
    if (data)
      HandleWriteModemTransfer(data, size);
    else
      ERROR_LOG(SP1, "Modem DMA write from %#010x, not in emulated memory", addr);
  }
}

u32 CEXIModem::ImmRead(u32 size)
{
  if (m_transfer_descriptor == INVALID_TRANSFER_DESCRIPTOR)
  {
    ERROR_LOG(SP1, "Received EXI IMM read (%u bytes) with no pending transfer", size);
    return 0;
  }
  else if (IsWriteTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI IMM read (%u bytes) after write command %x", size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
    return 0;
  }
  else if (IsModemTransfer(m_transfer_descriptor))
  {
    u32 be_data = 0;
    HandleReadModemTransfer(&be_data, size);
    return ntohl(be_data);
  }
  else
  {
    // Read device register
    const u8 reg_num = static_cast<uint8_t>((m_transfer_descriptor >> 24) & 0x1F);
    if (reg_num == 0)
    {
      return 0x02020000;  // Device ID (modem)
    }
    SyncReceiveState();
    u32 ret = 0;
    for (u8 z = 0; z < size; z++)
    {
      if (reg_num + z >= sizeof(m_regs))
      {
        break;
      }
      ret |= (m_regs[reg_num + z] << ((3 - z) * 8));
    }
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
    return ret;
  }
}

void CEXIModem::DMARead(u32 addr, u32 size)
{
  if (m_transfer_descriptor == INVALID_TRANSFER_DESCRIPTOR)
  {
    ERROR_LOG(SP1, "Received EXI DMA read %x (%u bytes) with no pending transfer", addr, size);
  }
  else if (IsWriteTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI DMA read %x (%u bytes) after write command %x", addr, size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
  else if (!IsModemTransfer(m_transfer_descriptor))
  {
    ERROR_LOG(SP1, "Received EXI DMA read %x (%u bytes) to registers %x", addr, size,
              m_transfer_descriptor);
    m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;
  }
  else
  {
    auto& memory = m_system.GetMemory();
    u8* const data = mem_get_pointer_for_range(&memory, addr, size);
    // a buffer that is not in emulated memory is not read into
    if (data)
      HandleReadModemTransfer(data, size);
    else
      ERROR_LOG(SP1, "Modem DMA read into %#010x, not in emulated memory", addr);
  }
}

void CEXIModem::HandleReadModemTransfer(void* data, u32 size)
{
  const u16 bytes_requested = GetModemTransferSize(m_transfer_descriptor);
  if (size > bytes_requested)
  {
    ERROR_LOG(SP1, "More bytes requested (%u) than originally requested for transfer %x", size,
              m_transfer_descriptor);
    size = bytes_requested;
  }
  const u16 bytes_requested_after_read = bytes_requested - size;

  if ((m_transfer_descriptor & 0x0F000000) == 0x03000000)
  {
    // AT command buffer
    const std::size_t bytes_to_copy = size < m_at_reply_size ? size : m_at_reply_size;
    std::memcpy(data, m_at_reply_data, bytes_to_copy);
    m_at_reply_size -= bytes_to_copy;
    std::memmove(m_at_reply_data, m_at_reply_data + bytes_to_copy, m_at_reply_size);
    m_regs[Register::AT_REPLY_SIZE] = static_cast<u8>(m_at_reply_size);
    SetInterruptFlag(Interrupt::AT_REPLY_DATA_AVAILABLE, m_at_reply_size != 0, true);
  }
  else if ((m_transfer_descriptor & 0x0F000000) == 0x08000000)
  {
    // Packet receive buffer
    retro_spsc_read(&m_receive_buffer, data, size);
    SyncReceiveState();
  }
  else
  {
    ERROR_LOG(SP1, "Invalid modem read transfer type %x", m_transfer_descriptor);
  }

  m_transfer_descriptor =
      (bytes_requested_after_read == 0) ?
          INVALID_TRANSFER_DESCRIPTOR :
          SetModemTransferSize(m_transfer_descriptor, bytes_requested_after_read);
}

void CEXIModem::HandleWriteModemTransfer(const void* data, u32 size)
{
  const u16 bytes_expected = GetModemTransferSize(m_transfer_descriptor);
  if (size > bytes_expected)
  {
    ERROR_LOG(SP1, "More bytes received (%u) than expected for transfer %x", size,
              m_transfer_descriptor);
    return;
  }
  const u16 bytes_expected_after_write = bytes_expected - size;

  if ((m_transfer_descriptor & 0x0F000000) == 0x03000000)
  {  // AT command buffer
    std::size_t count = size;
    if (count > sizeof(m_at_command_data) - m_at_command_size)
    {
      ERROR_LOG(SP1, "Modem AT command buffer full; dropped %u bytes",
                (unsigned)(count - (sizeof(m_at_command_data) - m_at_command_size)));
      count = sizeof(m_at_command_data) - m_at_command_size;
    }
    std::memcpy(m_at_command_data + m_at_command_size, data, count);
    m_at_command_size += count;
    RunAllPendingATCommands();
    m_regs[Register::AT_COMMAND_SIZE] = static_cast<u8>(m_at_command_size);
  }
  else if ((m_transfer_descriptor & 0x0F000000) == 0x08000000)
  {  // Packet send buffer
    std::size_t count = size;
    if (count > sizeof(m_send_buffer) - m_send_size)
    {
      ERROR_LOG(SP1, "Modem send buffer full; dropped %u bytes",
                (unsigned)(count - (sizeof(m_send_buffer) - m_send_size)));
      count = sizeof(m_send_buffer) - m_send_size;
    }
    std::memcpy(m_send_buffer + m_send_size, data, count);
    m_send_size += count;
    // A more accurate implementation would only set this interrupt if the send
    // FIFO has enough space; however, we can clear the send FIFO "instantly"
    // from the emulated program's perspective, so we always tell it the send
    // FIFO is empty.
    SetInterruptFlag(Interrupt::SEND_BUFFER_BELOW_THRESHOLD, true, true);
    m_network_interface->SendAndRemoveAllHDLCFrames(m_send_buffer, &m_send_size);
  }
  else
  {
    ERROR_LOG(SP1, "Invalid modem write transfer type %x", m_transfer_descriptor);
  }

  m_transfer_descriptor =
      (bytes_expected_after_write == 0) ?
          INVALID_TRANSFER_DESCRIPTOR :
          SetModemTransferSize(m_transfer_descriptor, bytes_expected_after_write);
}

void CEXIModem::DoState(pointer_wrap_t* p)
{
  // There isn't really any state to save. The registers depend on the state of
  // the external connection, which Dolphin doesn't have control over. What
  // should happen when the user saves a state during an online session and
  // loads it later? The remote server presumably doesn't support point-in-time
  // snapshots and reloading thereof.
}

u16 CEXIModem::GetRxThreshold() const
{
  return (m_regs[Register::RX_THRESHOLD_HIGH] << 8) | m_regs[Register::RX_THRESHOLD_LOW];
}

void CEXIModem::SetInterruptFlag(u8 what, bool enabled, bool from_cpu)
{
  if (enabled)
  {
    m_regs[Register::PENDING_INTERRUPT_MASK] |= what;
  }
  else
  {
    m_regs[Register::PENDING_INTERRUPT_MASK] &= (~what);
  }
  exi_schedule_update_interrupts(&m_system.GetExpansionInterface(),
                                 from_cpu ? CT_FROM_CPU : CT_FROM_NON_CPU, 0);
}

void CEXIModem::SyncReceiveState()
{
  const std::size_t received = retro_spsc_read_avail(&m_receive_buffer);
  const u16 bytes_available = static_cast<u16>(received < 0x200 ? received : 0x200);
  m_regs[Register::BYTES_AVAILABLE_HIGH] = (bytes_available >> 8) & 0xFF;
  m_regs[Register::BYTES_AVAILABLE_LOW] = bytes_available & 0xFF;
  const bool above = received >= GetRxThreshold();
  if (above)
    m_regs[Register::PENDING_INTERRUPT_MASK] |= Interrupt::RECEIVE_BUFFER_ABOVE_THRESHOLD;
  else
    m_regs[Register::PENDING_INTERRUPT_MASK] &= ~Interrupt::RECEIVE_BUFFER_ABOVE_THRESHOLD;
  // TODO: There is a second interrupt here, which the GameCube modem library
  // expects to be used when large frames are received. However, the correct
  // semantics for this interrupt aren't obvious. Reverse-engineering some games
  // that use the modem adapter makes it look like this interrupt should trigger
  // when there's any data at all in the receive buffer, but implementing the
  // interrupt this way causes them to crash. Further research is needed.
  // SetInterruptFlag(Interrupt::RECEIVE_BUFFER_NOT_EMPTY, !m_receive_buffer.empty(), from_cpu);
}

void CEXIModem::SendComplete()
{
  // See comment in HandleWriteModemTransfer about why this is always true.
  SetInterruptFlag(Interrupt::SEND_BUFFER_BELOW_THRESHOLD, true, true);
}

void CEXIModem::AddToReceiveBuffer(const u8* data, std::size_t size)
{
  // Network thread: hand the bytes over and have the CPU thread look at the interrupt.
  if (retro_spsc_write(&m_receive_buffer, data, size) != size)
    ERROR_LOG(SP1, "Modem receive ring full; dropped part of a frame");
  exi_schedule_update_interrupts(&m_system.GetExpansionInterface(), CT_FROM_NON_CPU, 0);
}

void CEXIModem::AddATReply(const char* reply)
{
  std::size_t count = std::strlen(reply);
  if (count > sizeof(m_at_reply_data) - m_at_reply_size)
  {
    ERROR_LOG(SP1, "Modem AT reply buffer full; dropped part of a reply");
    count = sizeof(m_at_reply_data) - m_at_reply_size;
  }
  std::memcpy(m_at_reply_data + m_at_reply_size, reply, count);
  m_at_reply_size += count;
  m_regs[Register::AT_REPLY_SIZE] = static_cast<u8>(m_at_reply_size);
  SetInterruptFlag(Interrupt::AT_REPLY_DATA_AVAILABLE, m_at_reply_size != 0, true);
}

void CEXIModem::RunAllPendingATCommands()
{
  for (;;)
  {
    std::size_t newline_pos = 0;
    while (newline_pos != m_at_command_size && m_at_command_data[newline_pos] != '\r' &&
           m_at_command_data[newline_pos] != '\n')
    {
      newline_pos++;
    }
    if (newline_pos == m_at_command_size)
      break;

    // The buffer holds fewer bytes than this, so the command always fits with its terminator.
    char command[MODEM_AT_BUFFER_SIZE + 1];
    std::memcpy(command, m_at_command_data, newline_pos);
    command[newline_pos] = '\0';
    m_at_command_size -= newline_pos + 1;
    std::memmove(m_at_command_data, m_at_command_data + newline_pos + 1, m_at_command_size);

    INFO_LOG(SP1, "Received AT command: %s", command);

    if (std::strncmp(command, "ATZ", 3) == 0 || std::strcmp(command, "ATH0") == 0)
    {
      // Reset (ATZ) or hang up (ATH0)
      m_network_interface->RecvStop();
      m_network_interface->Deactivate();
      AddATReply("OK\r");
    }
    else if (std::strncmp(command, "ATD", 3) == 0)
    {
      // Dial
      if (m_network_interface->Activate())
      {
        m_network_interface->RecvStart();
        AddATReply("OK\rCONNECT 115200\r");  // Maximum baud rate
      }
      else
      {
        AddATReply("OK\rNO ANSWER\r");
      }
    }
    else
    {
      // PSO sends several other AT commands during modem setup, but in our
      // implementation we don't actually have to do anything in response to
      // them, so we just pretend we did.
      AddATReply("OK\r");
    }
  }
}

}  // namespace ExpansionInterface

static ExpansionInterface::CEXIModem* to_modem(exi_device_t* device)
{
  return static_cast<ExpansionInterface::CEXIModem*>(device);
}

exi_device_t* exi_modem_new(core_system_t* system)
{
  return new ExpansionInterface::CEXIModem(*system,
                                           ExpansionInterface::ModemDeviceType::TAPSERVER);
}

void exi_modem_free(exi_device_t* device)
{
  delete to_modem(device);
}

void exi_modem_imm_write(exi_device_t* device, u32 data, u32 size)
{
  to_modem(device)->ImmWrite(data, size);
}

u32 exi_modem_imm_read(exi_device_t* device, u32 size)
{
  return to_modem(device)->ImmRead(size);
}

void exi_modem_dma_write(exi_device_t* device, u32 address, u32 size)
{
  to_modem(device)->DMAWrite(address, size);
}

void exi_modem_dma_read(exi_device_t* device, u32 address, u32 size)
{
  to_modem(device)->DMARead(address, size);
}

void exi_modem_set_cs(exi_device_t* device, u32 cs)
{
  to_modem(device)->SetCS(cs);
}

void exi_modem_do_state(exi_device_t* device, pointer_wrap_t* p)
{
  to_modem(device)->DoState(p);
}

bool exi_modem_is_interrupt_set(exi_device_t* device)
{
  return to_modem(device)->IsInterruptSet();
}
