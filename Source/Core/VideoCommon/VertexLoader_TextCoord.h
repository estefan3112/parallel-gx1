// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Inline.h"

#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoader.h"

class VertexLoader_TextCoord
{
public:
  static DOLPHIN_FORCE_INLINE u32 GetSize(VertexComponentFormat type, ComponentFormat format,
                                          TexComponentCount elements)
  {
    return s_table_size[u32(type)][u32(format)][u32(elements)];
  }

  static TPipelineFunction GetFunction(VertexComponentFormat type, ComponentFormat format,
                                       TexComponentCount elements);

  // It is important to synchronize tcIndex, or else the wrong texture coordinate array will be used
  static TPipelineFunction GetDummyFunction();

private:
  // In bytes, by type, then by format, then by element count
  static constexpr u8 s_table_size[4][8][2] = {
      {},
      {{1, 2}, {1, 2}, {2, 4}, {2, 4}, {4, 8}, {4, 8}, {4, 8}, {4, 8}},  // Direct
      {{1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}},  // Index8
      {{2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}},  // Index16
  };
};
