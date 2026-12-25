// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "Common/CommonTypes.h"

struct pointer_wrap;

namespace Gecko
{
/* A line of a Gecko code: its two words, both 0 when the line is not two hexadecimal numbers,
 * and the line as written. */
struct GeckoCodeLine
{
  u32 address;
  u32 data;
  char* original_line;
};

/* A Gecko code of the game's INI files: its name and its lines. */
struct GeckoCode
{
  char* name;
  GeckoCodeLine* lines;
  u32 num_lines;
  u32 cap_lines;
  bool enabled;
};

/* The codes of the game's INI files, each with its own allocations. */
struct GeckoCodeList
{
  GeckoCode* codes;
  u32 count;
  u32 cap;
};

void FreeCodeList(GeckoCodeList* list);

size_t CountEnabledCodes();
void SetActiveCodes(const GeckoCode* gcodes, size_t count);
// Whether the code handler runs in the game; without it, Gecko codes do not apply
void SetCodeHandlerEnabled(bool enabled);
void RunCodeHandler();
void Shutdown();

}  // namespace Gecko
