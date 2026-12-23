// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/RFile.h"

#include "Core/HW/Triforce/ICCardReader.h"
#include "Core/HW/Triforce/SerialDevice.h"

struct pointer_wrap;

namespace Triforce
{

// Serial deck reader used by The Key of Avalon games.
class DeckReader final : public SerialDevice
{
public:
  DeckReader() = default;
  ~DeckReader() override;
  DeckReader(const DeckReader&) = delete;
  DeckReader& operator=(const DeckReader&) = delete;

  void Update() override;

  void DoState(struct pointer_wrap* p) override;

  auto* GetICCardReader() { return &m_ic_card_reader; }

private:
  // It seems that the IC Card Reader must be connected through the Deck Reader.
  // The Deck Reader forwards appropriate commands to the IC Card Reader.
  // IC Card Reader responses are passed through back to the baseboard as-is.
  // It can't be the other way around because FirmwareUpdate sends many raw bytes.
  // Unless FirmwareUpdate temporarily cuts off the IC Card Reader ?
  ICCardReader m_ic_card_reader{0};

  void HandleCommand();
  void HandleFirmwareUpdate();
  void WriteTxU32BE(u32 value);

  u8 m_firmware_update_timeout = 0;

  RFILE* m_firmware_dump_file = nullptr;

  void CloseFirmwareDump();
};

}  // namespace Triforce
