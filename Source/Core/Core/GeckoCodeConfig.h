// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Core/GeckoCode.h"

struct ini_data;

namespace Gecko
{
// The codes of both files into list, whose earlier codes are freed.
void LoadCodes(const ini_data* globalIni, const ini_data* localIni,
               GeckoCodeList* list);
}  // namespace Gecko
