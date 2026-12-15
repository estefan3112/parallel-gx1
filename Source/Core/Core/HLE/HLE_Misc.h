// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace HLE_Misc
{
void UnimplementedFunction();
void HBReload();
void GeckoCodeHandlerICacheFlush();
void GeckoReturnTrampoline();
// The Patch Manager's trap: a read a patch has the core do at once (PATCH_MANAGER_TRAP)
void PatchManagerTrap();
}  // namespace HLE_Misc
