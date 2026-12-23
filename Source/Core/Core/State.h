// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Emulator state saving support.

#pragma once

#include "Common/PointerWrap.h"

namespace Core
{
class System;
}

namespace State
{
void DoState(Core::System& system, struct pointer_wrap* p);
}  // namespace State
