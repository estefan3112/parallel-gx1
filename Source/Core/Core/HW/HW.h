// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

struct pointer_wrap;
typedef struct sram sram_t;
namespace Core
{
class System;
}

namespace HW
{
void Init(Core::System& system, const sram_t* override_sram);
void Shutdown(Core::System& system);
void DoState(Core::System& system, struct pointer_wrap* p);
}  // namespace HW
