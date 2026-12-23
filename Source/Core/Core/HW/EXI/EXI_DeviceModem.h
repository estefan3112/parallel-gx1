// Copyright 2024 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once


#include "Core/HW/EXI/BBA/TAPServerConnection.h"
#include "Core/HW/EXI/EXI_Device.h"

#include <retro_spsc.h>

struct pointer_wrap;

namespace ExpansionInterface
{

static constexpr std::size_t MODEM_RECV_SIZE = 0x800;
// The AT buffers' sizes are read back through 8-bit registers.
static constexpr std::size_t MODEM_AT_BUFFER_SIZE = 0x100;
// Holds the unsent part of the outgoing HDLC stream; a frame is far smaller.
static constexpr std::size_t MODEM_SEND_BUFFER_SIZE = 0x10000;

enum
{
  EXI_DEVTYPE_MODEM = 0x02020000,
};

enum class ModemDeviceType
{
  TAPSERVER,
};

class CEXIModem final : public IEXIDevice
{
  // the base branches to its calls, private ones included
  friend class IEXIDevice;

public:
  CEXIModem(Core::System& system, ModemDeviceType type);
  ~CEXIModem();
  void SetCS(int cs);
  bool IsPresent() const;
  bool IsInterruptSet();
  void ImmWrite(u32 data, u32 size);
  u32 ImmRead(u32 size);
  void DMAWrite(u32 addr, u32 size);
  void DMARead(u32 addr, u32 size);
  void DoState(struct pointer_wrap* p);

private:
  // Note: The names in these enums are based on reverse-engineering of PSO and
  // not on any documentation of the GC modem or its chipset. If official
  // documentation is found, any names in there probably will not match these
  // names.

  enum Interrupt
  {
    // Used for Register::INTERRUPT_MASK and Register::PENDING_INTERRUPT_MASK
    AT_REPLY_DATA_AVAILABLE = 0x02,
    SEND_BUFFER_BELOW_THRESHOLD = 0x10,
    RECEIVE_BUFFER_ABOVE_THRESHOLD = 0x20,
    RECEIVE_BUFFER_NOT_EMPTY = 0x40,
  };

  enum Register
  {
    DEVICE_TYPE = 0x00,
    INTERRUPT_MASK = 0x01,
    PENDING_INTERRUPT_MASK = 0x02,
    UNKNOWN_03 = 0x03,
    AT_COMMAND_SIZE = 0x04,
    AT_REPLY_SIZE = 0x05,
    UNKNOWN_06 = 0x06,
    UNKNOWN_07 = 0x07,
    UNKNOWN_08 = 0x08,
    BYTES_SENT_HIGH = 0x09,
    BYTES_SENT_LOW = 0x0A,
    BYTES_AVAILABLE_HIGH = 0x0B,
    BYTES_AVAILABLE_LOW = 0x0C,
    ESR = 0x0D,
    TX_THRESHOLD_HIGH = 0x0E,
    TX_THRESHOLD_LOW = 0x0F,
    RX_THRESHOLD_HIGH = 0x10,
    RX_THRESHOLD_LOW = 0x11,
    STATUS = 0x12,
    FWT = 0x13,
  };

  u16 GetRxThreshold() const;
  void SetInterruptFlag(u8 what, bool enabled, bool from_cpu);
  void HandleReadModemTransfer(void* data, u32 size);
  void HandleWriteModemTransfer(const void* data, u32 size);
  // CPU thread: brings the receive registers and interrupt in line with the ring.
  void SyncReceiveState();
  void SendComplete();
  void AddToReceiveBuffer(const u8* data, std::size_t size);
  void RunAllPendingATCommands();
  void AddATReply(const char* reply);

  static bool TransferIsResetCommand(u32 transfer_descriptor)
  {
    return transfer_descriptor == 0x80000000;
  }

  static bool IsWriteTransfer(u32 transfer_descriptor) { return transfer_descriptor & 0x40000000; }

  static bool IsModemTransfer(u32 transfer_descriptor) { return transfer_descriptor & 0x20000000; }

  static u16 GetModemTransferSize(u32 transfer_descriptor)
  {
    return (transfer_descriptor >> 8) & 0xFFFF;
  }

  static u32 SetModemTransferSize(u32 transfer_descriptor, u16 new_size)
  {
    return (transfer_descriptor & 0xFF000000) | (new_size << 8);
  }

  class NetworkInterface
  {
  protected:
    CEXIModem* m_modem_ref = nullptr;
    explicit NetworkInterface(CEXIModem* modem_ref) : m_modem_ref{modem_ref} {}

  public:
    virtual bool Activate() { return false; }
    virtual void Deactivate() {}
    virtual bool IsActivated() { return false; }
    virtual bool SendAndRemoveAllHDLCFrames(u8*, std::size_t*) { return false; }
    virtual bool RecvInit() { return false; }
    virtual void RecvStart() {}
    virtual void RecvStop() {}

    virtual ~NetworkInterface() = default;
  };

  class TAPServerNetworkInterface : public NetworkInterface
  {
  public:
    TAPServerNetworkInterface(CEXIModem* modem_ref, const char* destination);

  public:
    bool Activate() override;
    void Deactivate() override;
    bool IsActivated() override;
    bool SendAndRemoveAllHDLCFrames(u8* send_buffer, std::size_t* send_size) override;
    bool RecvInit() override;
    void RecvStart() override;
    void RecvStop() override;

  private:
    TAPServerConnection m_tapserver_if;

    static void HandleReceivedFrame(void* user, const u8* data, std::size_t size);
  };

  // made with the device and deleted with it
  NetworkInterface* m_network_interface = nullptr;

  static constexpr u32 INVALID_TRANSFER_DESCRIPTOR = 0xFFFFFFFF;

  u32 m_transfer_descriptor = INVALID_TRANSFER_DESCRIPTOR;

  char m_at_command_data[MODEM_AT_BUFFER_SIZE];
  std::size_t m_at_command_size = 0;
  char m_at_reply_data[MODEM_AT_BUFFER_SIZE];
  std::size_t m_at_reply_size = 0;
  u8 m_send_buffer[MODEM_SEND_BUFFER_SIZE];
  std::size_t m_send_size = 0;
  // Received bytes, written by the network thread and read by the CPU thread, which alone
  // touches m_regs.
  retro_spsc_t m_receive_buffer;
  u8 m_regs[0x20]{};
};
}  // namespace ExpansionInterface
