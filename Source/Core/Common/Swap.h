/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Byte swaps, of values and of the console's big endian values in memory.
 * The host is little endian on every platform the core runs on. */

#ifndef COMMON_SWAP_H
#define COMMON_SWAP_H

#include <stdint.h>
#include <string.h>

#include <retro_endianness.h>
#include <retro_inline.h>

/* The builtins where there are any: a loop of these is made SIMD, which one
 * of shifts is not always */
static INLINE uint16_t common_swap16(uint16_t value)
{
#ifdef __GNUC__
   return __builtin_bswap16(value);
#else
   return SWAP16(value);
#endif
}

static INLINE uint32_t common_swap32(uint32_t value)
{
#ifdef __GNUC__
   return __builtin_bswap32(value);
#else
   return SWAP32(value);
#endif
}

static INLINE uint64_t common_swap64(uint64_t value)
{
#ifdef __GNUC__
   return __builtin_bswap64(value);
#else
   return SWAP64(value);
#endif
}

/* The big endian value at data, which need not be aligned */
static INLINE uint16_t common_read_be16(const void *data)
{
   uint16_t value;
   memcpy(&value, data, sizeof(value));
   return common_swap16(value);
}

static INLINE uint32_t common_read_be24(const void *data)
{
   const uint8_t *bytes = (const uint8_t*)data;
   return ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | bytes[2];
}

static INLINE uint32_t common_read_be32(const void *data)
{
   uint32_t value;
   memcpy(&value, data, sizeof(value));
   return common_swap32(value);
}

static INLINE uint64_t common_read_be64(const void *data)
{
   uint64_t value;
   memcpy(&value, data, sizeof(value));
   return common_swap64(value);
}

static INLINE void common_write_be16(void *data, uint16_t value)
{
   value = common_swap16(value);
   memcpy(data, &value, sizeof(value));
}

#ifdef __cplusplus
#include <type_traits>

namespace Common
{
/* For code written for more than one type of value */
template <typename T>
inline T FromBigEndian(T data)
{
  static_assert(std::is_arithmetic<T>::value, "function only makes sense with arithmetic types");

  if constexpr (sizeof(T) == 2)
  {
    const uint16_t value = common_read_be16(&data);
    memcpy(&data, &value, sizeof(data));
  }
  else if constexpr (sizeof(T) == 4)
  {
    const uint32_t value = common_read_be32(&data);
    memcpy(&data, &value, sizeof(data));
  }
  else if constexpr (sizeof(T) == 8)
  {
    const uint64_t value = common_read_be64(&data);
    memcpy(&data, &value, sizeof(data));
  }
  return data;
}

/* A big endian value of a struct as the console lays it out */
template <typename value_type>
struct BigEndianValue
{
  static_assert(std::is_arithmetic<value_type>(), "value_type must be an arithmetic type");
  BigEndianValue() = default;
  explicit BigEndianValue(value_type val) { *this = val; }
  operator value_type() const { return FromBigEndian(raw); }
  BigEndianValue& operator=(value_type v)
  {
    raw = FromBigEndian(v);
    return *this;
  }

private:
  value_type raw;
};
}  // namespace Common
#endif

#endif
