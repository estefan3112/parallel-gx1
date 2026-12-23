// Copyright 2020 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"

#include "DiscIO/Enums.h"

namespace Config
{
disc_language_t GetDefaultLanguage();
u8 GetDefaultCountry();
disc_region_t GetDefaultRegion();
}  // namespace Config
