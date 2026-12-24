// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>
#include <utility>

#include "Core/HW/EXI/EXI_Device.h"

class MemoryCardBase;
struct pointer_wrap;

namespace Core
{
class System;
}
typedef struct core_timing core_timing_t;
namespace Memcard
{
struct HeaderData;
}

namespace ExpansionInterface
{

class CEXIMemoryCard final : public IEXIDevice
{
  // the base branches to its calls, private ones included
  friend class IEXIDevice;

public:
  CEXIMemoryCard(Core::System& system, exi_slot_t slot, bool gci_folder,
                 const Memcard::HeaderData& header_data);
  ~CEXIMemoryCard();
  void SetCS(int cs);
  bool IsInterruptSet();
  bool UseDelayedTransferCompletion() const;
  bool IsPresent() const;
  void DoState(struct pointer_wrap* p);
  void DMARead(u32 addr, u32 size);
  void DMAWrite(u32 addr, u32 size);

  // The card leaves its slot, to be put back later: nothing it was doing goes on, and what it holds
  // stays.
  void TakeOut();
  // The card's own header data, or header_data as it is where the card has none of that size
  void GetHeaderData(Memcard::HeaderData* header_data);
  // Whether the card, taken out, can stay for a state with this header data, which it takes when
  // it is still blank. False where the card is to be made anew: a GCI folder, or a card of another
  // size.
  bool TakeHeader(const Memcard::HeaderData& header_data);

  // CoreTiming events need to be registered during boot since CoreTiming is DoState()-ed
  // before ExpansionInterface so we'll lose the save stated events if the callbacks are
  // not already registered first.
  static void Init(core_timing_t& core_timing);
  static void Shutdown();

  // The folder in path; true when a raw card is to be migrated into it on first use
  static bool GetGCIFolderPath(exi_slot_t card_slot, std::string* path);

private:
  // What a card that is put in starts with
  void Reset();
  void SetupGciFolder(const Memcard::HeaderData& header_data);
  void SetupRawMemcard(const Memcard::HeaderData& header_data);
  // The memory card in the event's slot, or nullptr when the slot holds something else.
  static CEXIMemoryCard* EventCompleteFindInstance(Core::System& system, u64 userdata);

  // Scheduled when a command that required delayed end signaling is done.
  static void CmdDoneCallback(Core::System& system, u64 userdata, s64 cyclesLate);

  // Scheduled when memory card is done transferring data
  static void TransferCompleteCallback(Core::System& system, u64 userdata, s64 cyclesLate);

  // Signals that the command that was previously executed is now done.
  void CmdDone();

  // Signals that the transfer that was previously executed is now done.
  void TransferComplete();

  // Variant of CmdDone which schedules an event later in the future to complete the command.
  void CmdDoneLater(u64 cycles);

  enum class Command
  {
    NintendoID = 0x00,
    ReadArray = 0x52,
    ArrayToBuffer = 0x53,
    SetInterrupt = 0x81,
    WriteBuffer = 0x82,
    ReadStatus = 0x83,
    ReadID = 0x85,
    ReadErrorBuffer = 0x86,
    WakeUp = 0x87,
    Sleep = 0x88,
    ClearStatus = 0x89,
    SectorErase = 0xF1,
    PageProgram = 0xF2,
    ExtraByteProgram = 0xF3,
    ChipErase = 0xF4,
  };

  exi_slot_t m_card_slot;
  //! memory card state

  // STATE_TO_SAVE
  int m_interrupt_switch;
  bool m_interrupt_set;
  Command m_command;
  int m_status;
  u32 m_position;
  u8 m_programming_buffer[128];
  //! memory card parameters
  unsigned int m_card_id;
  unsigned int m_address;
  u32 m_memory_card_size;
  // the card, raw or a GCI folder, made with the device and deleted with it
  MemoryCardBase* m_memory_card = nullptr;

protected:
  void TransferByte(u8& byte);
};
}  // namespace ExpansionInterface
