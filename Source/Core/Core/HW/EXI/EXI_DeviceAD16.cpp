// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceAD16.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

namespace ExpansionInterface
{
CEXIAD16::CEXIAD16(Core::System& system) : IEXIDevice(system, EXIDeviceClass::AD16)
{
}

void CEXIAD16::SetCS(int cs)
{
  if (cs)
    m_position = 0;
}

bool CEXIAD16::IsPresent() const
{
  return true;
}

void CEXIAD16::TransferByte(u8& byte)
{
  if (m_position == 0)
  {
    m_command = byte;
  }
  else
  {
    switch (m_command)
    {
    case init:
    {
      m_ad16_register.U32 = common_swap32(0x04120000);
      switch (m_position)
      {
      case 1:
        DEBUG_ASSERT(byte == 0x00);
        break;  // just skip
      case 2:
        byte = m_ad16_register.U8[0];
        break;
      case 3:
        byte = m_ad16_register.U8[1];
        break;
      case 4:
        byte = m_ad16_register.U8[2];
        break;
      case 5:
        byte = m_ad16_register.U8[3];
        break;
      }
    }
    break;

    case write:
    {
      switch (m_position)
      {
      case 1:
        m_ad16_register.U8[0] = byte;
        break;
      case 2:
        m_ad16_register.U8[1] = byte;
        break;
      case 3:
        m_ad16_register.U8[2] = byte;
        break;
      case 4:
        m_ad16_register.U8[3] = byte;
        INFO_LOG(EXPANSIONINTERFACE, "AD16 received: 0x%08X", m_ad16_register.U32);
        break;
      }
    }
    break;

    case read:
    {
      switch (m_position)
      {
      case 1:
        byte = m_ad16_register.U8[0];
        break;
      case 2:
        byte = m_ad16_register.U8[1];
        break;
      case 3:
        byte = m_ad16_register.U8[2];
        break;
      case 4:
        byte = m_ad16_register.U8[3];
        break;
      }
    }
    break;
    }
  }

  m_position++;
}

void CEXIAD16::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_position);
  POINTER_WRAP_DO(p, m_command);
  POINTER_WRAP_DO(p, m_ad16_register);
}
}  // namespace ExpansionInterface
