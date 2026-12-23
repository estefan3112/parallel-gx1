// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/UCodes/ROM.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/DSP/DSPCodeUtil.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/MailHandler.h"
#include "Core/HW/DSPHLE/UCodes/UCodes.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace DSP::HLE
{
ROMUCode::ROMUCode(dsp_hle_t* dsphle, u32 crc)
    : UCodeInterface(dsphle, crc), m_current_ucode(), m_boot_task_num_steps(0), m_next_parameter(0)
{
  INFO_LOG(DSPHLE, "UCode_Rom - initialized");
}

void ROMUCode::Initialize()
{
  dsp_mail_push(m_mail_handler, 0x8071FEED, false, 0);
}

void ROMUCode::Update()
{
}

void ROMUCode::HandleMail(u32 mail)
{
  if (m_next_parameter == 0)
  {
    // wait for beginning of UCode
    if ((mail & 0xFFFF0000) != 0x80F30000)
    {
      u32 Message = 0xFEEE0000 | (mail & 0xFFFF);
      dsp_mail_push(m_mail_handler, Message, false, 0);
    }
    else
    {
      m_next_parameter = mail;
    }
  }
  else
  {
    switch (m_next_parameter)
    {
    case 0x80F3A001:
      m_current_ucode.m_ram_address = mail;
      break;

    case 0x80F3A002:
      m_current_ucode.m_length = mail & 0xffff;
      break;

    case 0x80F3B002:
      m_current_ucode.m_dmem_length = mail & 0xffff;
      if (m_current_ucode.m_dmem_length)
      {
        NOTICE_LOG(DSPHLE, "m_current_ucode.m_dmem_length = %#06x.", m_current_ucode.m_dmem_length);
      }
      break;

    case 0x80F3C002:
      m_current_ucode.m_imem_address = mail & 0xffff;
      break;

    case 0x80F3D001:
      m_current_ucode.m_start_pc = mail & 0xffff;
      BootUCode();
      return;  // Important! BootUCode indirectly does "delete this;". Must exit immediately.

    default:
      break;
    }

    // THE GODDAMN OVERWRITE WAS HERE. Without the return above, since BootUCode may delete "this",
    // well ...
    m_next_parameter = 0;
  }
}

void ROMUCode::BootUCode()
{
  auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
  const u8* pointer =
      mem_get_pointer_for_range(&memory, m_current_ucode.m_ram_address, m_current_ucode.m_length);
  // code that is not in emulated memory is not booted: the ROM microcode stays
  if (!pointer)
  {
    ERROR_LOG(DSPHLE, "Ucode at %#010x is not in emulated memory", m_current_ucode.m_ram_address);
    return;
  }
  const u32 ector_crc = common_hash_ector(pointer, m_current_ucode.m_length);

  if (config_get_bool(&Config::MAIN_DUMP_UCODE))
    DumpDSPCode(pointer, m_current_ucode.m_length, ector_crc);

  INFO_LOG(DSPHLE, "CurrentUCode SOURCE Addr: %#010x", m_current_ucode.m_ram_address);
  INFO_LOG(DSPHLE, "CurrentUCode Length:      %#010x", m_current_ucode.m_length);
  INFO_LOG(DSPHLE, "CurrentUCode DEST Addr:   %#010x", m_current_ucode.m_imem_address);
  INFO_LOG(DSPHLE, "CurrentUCode DMEM Length: %#010x", m_current_ucode.m_dmem_length);
  INFO_LOG(DSPHLE, "CurrentUCode init_vector: %#010x", m_current_ucode.m_start_pc);
  INFO_LOG(DSPHLE, "CurrentUCode CRC:         %#010x", ector_crc);
  INFO_LOG(DSPHLE, "BootTask - done");

  dsp_hle_set_ucode(m_dsphle, ector_crc);
}

void ROMUCode::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_current_ucode);
  POINTER_WRAP_DO(p, m_boot_task_num_steps);
  POINTER_WRAP_DO(p, m_next_parameter);

  DoStateShared(p);
}
}  // namespace DSP::HLE
