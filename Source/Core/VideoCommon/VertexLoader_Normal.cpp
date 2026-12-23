// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexLoader_Normal.h"

#include <type_traits>

#include "Common/CommonTypes.h"

#include "VideoCommon/VertexLoader.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexLoaderUtils.h"

namespace
{
template <typename T>
constexpr float FracAdjust(T val)
{
  // auto const S8FRAC = 1.f / (1u << 6);
  // auto const U8FRAC = 1.f / (1u << 7);
  // auto const S16FRAC = 1.f / (1u << 14);
  // auto const U16FRAC = 1.f / (1u << 15);

  // TODO: is this right?
  return val / float(1u << (sizeof(T) * 8 - std::is_signed_v<T> - 1));
}

template <>
constexpr float FracAdjust(float val)
{
  return val;
}

template <typename T, u32 N, u32 Offset>
void ReadIndirect(VertexLoader* loader, const T* data)
{
  static_assert(3 == N || 9 == N, "N is only sane as 3 or 9!");
  static_assert(!(Offset != 0 && 9 == N), "N == 9 only makes sense if offset == 0");

  for (u32 i = Offset; i < N + Offset; ++i)
  {
    const float value = FracAdjust(Common::FromBigEndian(data[i]));
    if (loader->m_remaining == 0)
    {
      if (i < 3)
        VertexLoaderManager::normal_cache[i] = value;
      else if (i >= 3 && i < 6)
        VertexLoaderManager::tangent_cache[i - 3] = value;
      else if (i >= 6 && i < 9)
        VertexLoaderManager::binormal_cache[i - 6] = value;
    }
    DataWrite(value);
  }
}

template <typename T, u32 N>
void Normal_ReadDirect(VertexLoader* loader)
{
  const auto source = reinterpret_cast<const T*>(DataGetPosition());
  ReadIndirect<T, N * 3, 0>(loader, source);
  DataSkip<N * 3 * sizeof(T)>();
}

template <typename I, typename T, u32 N, u32 Offset>
void Normal_ReadIndex_Offset(VertexLoader* loader)
{
  static_assert(std::is_unsigned_v<I>, "Only unsigned I is sane!");

  const auto index = DataRead<I>();
  const auto data =
      reinterpret_cast<const T*>(VertexLoaderManager::cached_arraybases[u8(CPArray::Normal)] +
                                 (index * g_main_cp_state.array_strides[u8(CPArray::Normal)]));
  ReadIndirect<T, N * 3, Offset * 3>(loader, data);
}

template <typename I, typename T, u32 N>
void Normal_ReadIndex(VertexLoader* loader)
{
  Normal_ReadIndex_Offset<I, T, N, 0>(loader);
}

template <typename I, typename T>
void Normal_ReadIndex_Indices3(VertexLoader* loader)
{
  Normal_ReadIndex_Offset<I, T, 1, 0>(loader);
  Normal_ReadIndex_Offset<I, T, 1, 1>(loader);
  Normal_ReadIndex_Offset<I, T, 1, 2>(loader);
}

// By type, then by whether the normal, tangent and binormal each have their own index, then by
// element count, then by format
constexpr TPipelineFunction s_table_read_normal[4][2][2][8] = {
    {},
    {
        // Direct
        {
            {Normal_ReadDirect<u8, 1>, Normal_ReadDirect<s8, 1>, Normal_ReadDirect<u16, 1>,
             Normal_ReadDirect<s16, 1>, Normal_ReadDirect<float, 1>, Normal_ReadDirect<float, 1>,
             Normal_ReadDirect<float, 1>, Normal_ReadDirect<float, 1>},
            {Normal_ReadDirect<u8, 3>, Normal_ReadDirect<s8, 3>, Normal_ReadDirect<u16, 3>,
             Normal_ReadDirect<s16, 3>, Normal_ReadDirect<float, 3>, Normal_ReadDirect<float, 3>,
             Normal_ReadDirect<float, 3>, Normal_ReadDirect<float, 3>},
        },
        {
            {Normal_ReadDirect<u8, 1>, Normal_ReadDirect<s8, 1>, Normal_ReadDirect<u16, 1>,
             Normal_ReadDirect<s16, 1>, Normal_ReadDirect<float, 1>, Normal_ReadDirect<float, 1>,
             Normal_ReadDirect<float, 1>, Normal_ReadDirect<float, 1>},
            {Normal_ReadDirect<u8, 3>, Normal_ReadDirect<s8, 3>, Normal_ReadDirect<u16, 3>,
             Normal_ReadDirect<s16, 3>, Normal_ReadDirect<float, 3>, Normal_ReadDirect<float, 3>,
             Normal_ReadDirect<float, 3>, Normal_ReadDirect<float, 3>},
        },
    },
    {
        // Index8
        {
            {Normal_ReadIndex<u8, u8, 1>, Normal_ReadIndex<u8, s8, 1>, Normal_ReadIndex<u8, u16, 1>,
             Normal_ReadIndex<u8, s16, 1>, Normal_ReadIndex<u8, float, 1>,
             Normal_ReadIndex<u8, float, 1>, Normal_ReadIndex<u8, float, 1>,
             Normal_ReadIndex<u8, float, 1>},
            {Normal_ReadIndex<u8, u8, 3>, Normal_ReadIndex<u8, s8, 3>, Normal_ReadIndex<u8, u16, 3>,
             Normal_ReadIndex<u8, s16, 3>, Normal_ReadIndex<u8, float, 3>,
             Normal_ReadIndex<u8, float, 3>, Normal_ReadIndex<u8, float, 3>,
             Normal_ReadIndex<u8, float, 3>},
        },
        {
            {Normal_ReadIndex<u8, u8, 1>, Normal_ReadIndex<u8, s8, 1>, Normal_ReadIndex<u8, u16, 1>,
             Normal_ReadIndex<u8, s16, 1>, Normal_ReadIndex<u8, float, 1>,
             Normal_ReadIndex<u8, float, 1>, Normal_ReadIndex<u8, float, 1>,
             Normal_ReadIndex<u8, float, 1>},
            {Normal_ReadIndex_Indices3<u8, u8>, Normal_ReadIndex_Indices3<u8, s8>,
             Normal_ReadIndex_Indices3<u8, u16>, Normal_ReadIndex_Indices3<u8, s16>,
             Normal_ReadIndex_Indices3<u8, float>, Normal_ReadIndex_Indices3<u8, float>,
             Normal_ReadIndex_Indices3<u8, float>, Normal_ReadIndex_Indices3<u8, float>},
        },
    },
    {
        // Index16
        {
            {Normal_ReadIndex<u16, u8, 1>, Normal_ReadIndex<u16, s8, 1>,
             Normal_ReadIndex<u16, u16, 1>, Normal_ReadIndex<u16, s16, 1>,
             Normal_ReadIndex<u16, float, 1>, Normal_ReadIndex<u16, float, 1>,
             Normal_ReadIndex<u16, float, 1>, Normal_ReadIndex<u16, float, 1>},
            {Normal_ReadIndex<u16, u8, 3>, Normal_ReadIndex<u16, s8, 3>,
             Normal_ReadIndex<u16, u16, 3>, Normal_ReadIndex<u16, s16, 3>,
             Normal_ReadIndex<u16, float, 3>, Normal_ReadIndex<u16, float, 3>,
             Normal_ReadIndex<u16, float, 3>, Normal_ReadIndex<u16, float, 3>},
        },
        {
            {Normal_ReadIndex<u16, u8, 1>, Normal_ReadIndex<u16, s8, 1>,
             Normal_ReadIndex<u16, u16, 1>, Normal_ReadIndex<u16, s16, 1>,
             Normal_ReadIndex<u16, float, 1>, Normal_ReadIndex<u16, float, 1>,
             Normal_ReadIndex<u16, float, 1>, Normal_ReadIndex<u16, float, 1>},
            {Normal_ReadIndex_Indices3<u16, u8>, Normal_ReadIndex_Indices3<u16, s8>,
             Normal_ReadIndex_Indices3<u16, u16>, Normal_ReadIndex_Indices3<u16, s16>,
             Normal_ReadIndex_Indices3<u16, float>, Normal_ReadIndex_Indices3<u16, float>,
             Normal_ReadIndex_Indices3<u16, float>, Normal_ReadIndex_Indices3<u16, float>},
        },
    },
};
}  // Anonymous namespace

TPipelineFunction VertexLoader_Normal::GetFunction(VertexComponentFormat type,
                                                   ComponentFormat format,
                                                   NormalComponentCount elements, bool index3)
{
  return s_table_read_normal[u32(type)][index3][u32(elements)][u32(format)];
}
