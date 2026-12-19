// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "Common/CommonTypes.h"
#include "Common/Matrix.h"

struct InputVertexData
{
  u8 posMtx;
  u8 texMtx[8];

  common_vec3_t position{};
  common_vec3_t normal[3]{};
  u8 color[2][4];
  common_vec2_t texCoords[8]{};
};

struct OutputVertexData
{
  // components in color channels
  enum
  {
    RED_C,
    GRN_C,
    BLU_C,
    ALP_C
  };

  common_vec3_t mvPosition = {};
  common_vec4_t projectedPosition = {};
  common_vec3_t screenPosition = {};
  common_vec3_t normal[3]{};
  u8 color[2][4]{};
  common_vec3_t texCoords[8]{};

  void Lerp(float t, const OutputVertexData* a, const OutputVertexData* b)
  {
#define LINTERP(T, OUT, IN) (OUT) + ((IN - OUT) * T)
#define LINTERP_VEC3(T, OUT, IN) \
  common_vec3_add(OUT, common_vec3_scale(common_vec3_sub(IN, OUT), T))

#define LINTERP_INT(T, OUT, IN) (OUT) + (((IN - OUT) * T) >> 8)

    mvPosition = LINTERP_VEC3(t, a->mvPosition, b->mvPosition);

    projectedPosition.x = LINTERP(t, a->projectedPosition.x, b->projectedPosition.x);
    projectedPosition.y = LINTERP(t, a->projectedPosition.y, b->projectedPosition.y);
    projectedPosition.z = LINTERP(t, a->projectedPosition.z, b->projectedPosition.z);
    projectedPosition.w = LINTERP(t, a->projectedPosition.w, b->projectedPosition.w);

    for (std::size_t i = 0; i < 3; ++i)
    {
      normal[i] = LINTERP_VEC3(t, a->normal[i], b->normal[i]);
    }

    const u16 t_int = static_cast<u16>(t * 256);
    for (std::size_t i = 0; i < 4; ++i)
    {
      color[0][i] = LINTERP_INT(t_int, a->color[0][i], b->color[0][i]);
      color[1][i] = LINTERP_INT(t_int, a->color[1][i], b->color[1][i]);
    }

    for (std::size_t i = 0; i < 8; ++i)
    {
      texCoords[i] = LINTERP_VEC3(t, a->texCoords[i], b->texCoords[i]);
    }

#undef LINTERP
#undef LINTERP_VEC3
#undef LINTERP_INT
  }
};
