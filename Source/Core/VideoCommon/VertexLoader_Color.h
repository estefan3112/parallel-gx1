// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Inline.h"
#include "Common/MsgHandler.h"

#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoader.h"

class VertexLoader_Color
{
public:
  static DOLPHIN_FORCE_INLINE u32 GetSize(VertexComponentFormat type, ColorFormat format)
  {
    if (format > COLOR_FORMAT_RGBA8888)
    {
      PanicAlert("Invalid color format %u", static_cast<unsigned>(format));
      return 0;
    }
    return s_table_size[u32(type)][u32(format)];
  }

  static TPipelineFunction GetFunction(VertexComponentFormat type, ColorFormat format);

  // It is important to synchronize colIndex, or else the wrong color array will be used
  static TPipelineFunction GetDummyFunction();

private:
  // In bytes, by type, then by format
  static constexpr u8 s_table_size[4][6] = {
      {0, 0, 0, 0, 0, 0},
      {2, 3, 4, 2, 3, 4},  // Direct
      {1, 1, 1, 1, 1, 1},  // Index8
      {2, 2, 2, 2, 2, 2},  // Index16
  };
};
