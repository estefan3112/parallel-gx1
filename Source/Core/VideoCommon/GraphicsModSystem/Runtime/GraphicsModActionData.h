// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Matrix.h"
#include "Common/SmallVector.h"

namespace GraphicsModActionData
{
struct DrawStarted
{
  const Common::SmallVector<u32, 8>& texture_units;
  bool* skip;
};

struct PreEFB
{
  u32 texture_width;
  u32 texture_height;
  bool* skip;
  u32* scaled_width;
  u32* scaled_height;
};

struct Projection
{
  common_mat44_t* matrix;
};
struct TextureLoad
{
  const char* texture_name;
};
}  // namespace GraphicsModActionData
