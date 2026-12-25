// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/UCodes/CARD.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/UCodes/UCodes.h"
#include "Core/System.h"

namespace DSP::HLE
{
CARDUCode::CARDUCode(dsp_hle_t* dsphle, u32 crc) : UCodeInterface(dsphle, crc)
{
  INFO_LOG(DSPHLE, "CARDUCode - initialized");
}

void CARDUCode::Initialize()
{
  dsp_mail_push(m_mail_handler, DSP_INIT, false, 0);
}

void CARDUCode::Update()
{
  // check if we have something to send
  if (dsp_mail_has_pending(m_mail_handler))
  {
    dspi_generate_interrupt_from_emu(&dsp_hle_get_system(m_dsphle).GetDSP(), DSP_INT_DSP, 0);
  }
}

void CARDUCode::HandleMail(u32 mail)
{
  if (mail == 0xFF000000)  // unlock card
  {
    //	m_Mails.push(0x00000001); // ACK (actually anything != 0)
  }
  else
  {
    WARN_LOG(DSPHLE, "CARDUCode - unknown command: %x", mail);
  }

  dsp_mail_push(m_mail_handler, DSP_DONE, false, 0);
  dsp_hle_set_ucode(m_dsphle, UCODE_ROM);
}

void CARDUCode::DoState(pointer_wrap_t* p)
{
  DoStateShared(p);
  POINTER_WRAP_DO(p, m_state);
}
}  // namespace DSP::HLE
