// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>

#include "Common/CommonTypes.h"
#include "Core/HW/EXI/EXI_Device.h"

struct pointer_wrap;

namespace ExpansionInterface
{
class CEXIIPL final : public IEXIDevice
{
  // the base branches to its calls, private ones included
  friend class IEXIDevice;

public:
  explicit CEXIIPL(Core::System& system);
  ~CEXIIPL();
  CEXIIPL(const CEXIIPL&) = delete;
  CEXIIPL& operator=(const CEXIIPL&) = delete;

  void SetCS(int cs);
  bool IsPresent() const;
  void DoState(struct pointer_wrap* p);

  static constexpr u32 UNIX_EPOCH = 0;         // 1970-01-01 00:00:00
  static constexpr u32 GC_EPOCH = 0x386D4380;  // 2000-01-01 00:00:00

  static u32 GetEmulatedTime(Core::System& system, u32 epoch);

  static void Descrambler(u8* data, u32 size);

private:
  u8* m_rom = nullptr;

  // TODO these ranges are highly suspect
  enum
  {
    ROM_BASE = 0,
    ROM_SIZE = 0x200000,
    SRAM_BASE = 0x800000,
    SRAM_SIZE = 0x44,
    UART_BASE = 0x800400,
    UART_SIZE = 0x50,
    WII_RTC_BASE = 0x840000,
    WII_RTC_SIZE = 0x40,
    EUART_BASE = 0xc00000,
    EUART_SIZE = 8,
  };

  struct
  {
    bool is_write() const { return (value >> 31) & 1; }
    // TODO this is definitely a guess
    // Also, the low 6 bits are completely ignored
    u32 address() const { return (value >> 6) & 0x1ffffff; }
    u32 low_bits() const { return value & 0x3f; }
    u32 value;
  } m_command{};
  u32 m_command_bytes_received{};
  // Technically each device has it's own state, but we assume the selected
  // device will not change without toggling cs, and that each device has at
  // most 1 interesting position to keep track of.
  u32 m_cursor{};

  char m_buffer[1024] = {};  // the OSReport line so far
  bool m_fonts_loaded{};

  void UpdateRTC();

  void TransferByte(u8& data);

  bool LoadFileToIPL(const std::string& filename, u32 offset);
  void LoadFontFile(const std::string& filename, u32 offset);

  static std::string FindIPLDump(const std::string& path_prefix);
};

// Used to indicate disc changes on the Wii, as insane as that sounds.
// However, the name is definitely RTCFlag, as the code that gets it is __OSGetRTCFlags and
// __OSClearRTCFlags in OSRtc.o (based on symbols from Kirby's Dream Collection)
// This may simply be a single byte that gets repeated 4 times by some EXI quirk,
// as reading it gives the value repeated 4 times but code only checks the first bit.
enum class RTCFlag : u32
{
  EjectButton = 0x01010101,
  DiscChanged = 0x02020202,
};

extern u32 g_rtc_flags;  // of RTCFlag
}  // namespace ExpansionInterface
