// Copyright 2012 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <type_traits>

#include "Common/CommonTypes.h"
#include "VideoCommon/GeometryShaderGen.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/UberShaderPixel.h"
#include "VideoCommon/UberShaderVertex.h"
#include "VideoCommon/VertexShaderGen.h"

/* A generator's uid data as a key: compared and ordered by its bytes, and zeroed to begin with.
 * The disk cache reads and writes it as it is in memory. */
template <class uid_data> class ShaderUid
{
public:
  static_assert(std::is_trivially_copyable_v<uid_data>,
                "uid_data must be a trivially copyable type");

  ShaderUid() { memset(&data, 0, sizeof(data)); }

  bool operator==(const ShaderUid& obj) const
  {
    return memcmp(&data, &obj.data, sizeof(data)) == 0;
  }
  bool operator<(const ShaderUid& obj) const { return memcmp(&data, &obj.data, sizeof(data)) < 0; }

  uid_data* GetUidData() { return &data; }
  const uid_data* GetUidData() const { return &data; }

private:
  uid_data data;
};

static_assert(sizeof(LightingUidData) == 8, "the lights should be 8 bytes");
static_assert(sizeof(vertex_shader_texgen) == 2, "a texgen should be 2 bytes");
static_assert(offsetof(vertex_shader_uid_data, lighting) % alignof(u32) == 0);
static_assert(offsetof(vertex_shader_uid_data, texGenInfo) % alignof(u32) == 0);
static_assert(sizeof(vertex_shader_uid_data) == 28, "vertex_shader_uid_data should be 28 bytes");

using VertexShaderUid = ShaderUid<vertex_shader_uid_data>;
using GeometryShaderUid = ShaderUid<geometry_shader_uid_data>;
using PixelShaderUid = ShaderUid<pixel_shader_uid_data>;

namespace UberShader
{
using VertexShaderUid = ShaderUid<vertex_ubershader_uid_data>;
using PixelShaderUid = ShaderUid<pixel_ubershader_uid_data>;
}  // namespace UberShader
