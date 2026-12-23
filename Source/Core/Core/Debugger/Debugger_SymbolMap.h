// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"

namespace Core
{
class System;
}  // namespace Core

namespace Dolphin_Debugger
{
struct CallstackEntry
{
  std::string Name;
  u32 vAddress = 0;
};

void PrintCallstack(int type, int level);
void PrintDataBuffer(const Core::System& system, int type, u32 address, u32 size,
                     std::string_view title);
}  // namespace Dolphin_Debugger
