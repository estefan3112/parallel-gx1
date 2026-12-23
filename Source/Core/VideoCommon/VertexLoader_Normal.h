// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Inline.h"

#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoader.h"

class VertexLoader_Normal
{
public:
  static DOLPHIN_FORCE_INLINE u32 GetSize(VertexComponentFormat type, ComponentFormat format,
                                          NormalComponentCount elements, bool index3)
  {
    return s_table_size[u32(type)][index3][u32(elements)][u32(format)];
  }

  static TPipelineFunction GetFunction(VertexComponentFormat type, ComponentFormat format,
                                       NormalComponentCount elements, bool index3);

private:
  // In bytes, by type, then by whether the normal, tangent and binormal each have their own index,
  // then by element count, then by format
  static constexpr u8 s_table_size[4][2][2][8] = {
      {},
      // Direct: the same either way, since there are no indices
      {{{3, 3, 6, 6, 12, 12, 12, 12}, {9, 9, 18, 18, 36, 36, 36, 36}},
       {{3, 3, 6, 6, 12, 12, 12, 12}, {9, 9, 18, 18, 36, 36, 36, 36}}},
      // Index8
      {{{1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 1, 1, 1, 1}},
       {{1, 1, 1, 1, 1, 1, 1, 1}, {3, 3, 3, 3, 3, 3, 3, 3}}},
      // Index16
      {{{2, 2, 2, 2, 2, 2, 2, 2}, {2, 2, 2, 2, 2, 2, 2, 2}},
       {{2, 2, 2, 2, 2, 2, 2, 2}, {6, 6, 6, 6, 6, 6, 6, 6}}},
  };
};
