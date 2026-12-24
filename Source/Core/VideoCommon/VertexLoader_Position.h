// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Inline.h"

#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoader.h"

class VertexLoader_Position
{
public:
  static DOLPHIN_FORCE_INLINE u32 GetSize(VertexComponentFormat type, ComponentFormat format,
                                          CoordComponentCount elements)
  {
    return s_table_size[u32(type)][u32(format)][u32(elements)];
  }

  static TPipelineFunction GetFunction(VertexComponentFormat type, ComponentFormat format,
                                       CoordComponentCount elements);

private:
  // In bytes, by type, then by format, then by element count
  static constexpr u8 s_table_size[4][8][2] = {
      {},
      {{2, 3}, {2, 3}, {4, 6}, {4, 6}, {8, 12}, {8, 12}, {8, 12}, {8, 12}},  // Direct
      {{1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}},      // Index8
      {{2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}},      // Index16
  };
};
