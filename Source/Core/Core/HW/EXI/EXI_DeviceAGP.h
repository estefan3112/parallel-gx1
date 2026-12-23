// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <vector>

#include "Core/HW/EXI/EXI_Device.h"

struct pointer_wrap;

namespace ExpansionInterface
{
enum class Slot : int;

class CEXIAgp final : public IEXIDevice
{
  // the base branches to its calls, private ones included
  friend class IEXIDevice;

public:
  CEXIAgp(Core::System& system, const Slot slot);
  ~CEXIAgp();
  bool IsPresent() const { return true; }
  void ImmWrite(u32 _uData, u32 _uSize);
  u32 ImmRead(u32 _uSize);
  void DoState(struct pointer_wrap* p);

private:
  enum
  {
    EE_IGNORE_BITS = 0x4,
    EE_DATA_BITS = 0x40,
    EE_READ_FALSE = 0xA,
    EE_READ_TRUE = 0xB,
  };

  Slot m_slot;

  //! ROM
  u32 m_rom_size = 0;
  u32 m_rom_mask = 0;
  u32 m_eeprom_size = 0;
  u32 m_eeprom_mask = 0;
  // Owned; their sizes are those of the data loaded, which the masks above may not cover.
  u8* m_rom = nullptr;
  u32 m_rom_buffer_size = 0;
  u8* m_eeprom = nullptr;
  u32 m_eeprom_buffer_size = 0;

  //! Helper
  u32 m_position = 0;
  u32 m_address = 0;
  u32 m_rw_offset = 0;
  u64 m_eeprom_data = 0;
  u16 m_eeprom_pos = 0;
  u32 m_eeprom_cmd = 0;
  u16 m_eeprom_add_end = 0;
  u16 m_eeprom_add_mask = 0;
  u16 m_eeprom_read_mask = 0;
  u32 m_eeprom_status_mask = 0;
  bool m_eeprom_write_status = false;

  void LoadFileToROM(const char* filename);
  void LoadFileToEEPROM(const char* filename);
  void SaveFileFromEEPROM(const char* filename);
  // The cart path without its extension, where the save sits beside the ROM.
  void GetCartBasePath(char* out, size_t out_size) const;
  void LoadRom();
  void CRC8(const u8* data, u32 size);

  u8 m_hash = 0;
  u32 m_current_cmd = 0;
  u32 m_return_pos = 0;
};
}  // namespace ExpansionInterface
