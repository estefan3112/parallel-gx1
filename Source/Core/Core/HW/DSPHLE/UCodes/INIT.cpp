// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/UCodes/INIT.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/MailHandler.h"
#include "Core/HW/DSPHLE/UCodes/UCodes.h"

namespace DSP::HLE
{
INITUCode::INITUCode(dsp_hle_t* dsphle, u32 crc) : UCodeInterface(dsphle, crc)
{
  INFO_LOG(DSPHLE, "INITUCode - initialized");
}

void INITUCode::Initialize()
{
  dsp_mail_push(m_mail_handler, 0x80544348, false, 0);
}

void INITUCode::Update()
{
}

void INITUCode::HandleMail(u32 mail)
{
}

void INITUCode::DoState(pointer_wrap_t* p)
{
  // We don't need to call DoStateShared() as the init uCode doesn't support launching new uCode
}
}  // namespace DSP::HLE
