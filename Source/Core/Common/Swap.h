/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Byte swaps, of values and of the console's big endian values in memory.
 * The host is little endian on every platform the core runs on. */

#ifndef COMMON_SWAP_H
#define COMMON_SWAP_H

#include <stddef.h>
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

static INLINE void common_write_be32(void *data, uint32_t value)
{
   value = common_swap32(value);
   memcpy(data, &value, sizeof(value));
}

/* The value of size bytes at data the other way round, for code written for
 * more than one type of value: with a constant size it is the one swap */
static INLINE void common_swap_bytes(void *data, size_t size)
{
   if (size == 2)
   {
      const uint16_t value = common_read_be16(data);
      memcpy(data, &value, sizeof(value));
   }
   else if (size == 4)
   {
      const uint32_t value = common_read_be32(data);
      memcpy(data, &value, sizeof(value));
   }
   else if (size == 8)
   {
      const uint64_t value = common_read_be64(data);
      memcpy(data, &value, sizeof(value));
   }
}

/* The big endian values of a struct as the console lays it out. Types of
 * their own, so that none is read or set without the swap. */
typedef struct
{
   uint16_t raw;
} common_be16_t;

typedef struct
{
   uint32_t raw;
} common_be32_t;

typedef struct
{
   uint64_t raw;
} common_be64_t;

static INLINE uint16_t common_be16_get(common_be16_t value)
{
   return common_swap16(value.raw);
}

static INLINE uint32_t common_be32_get(common_be32_t value)
{
   return common_swap32(value.raw);
}

static INLINE uint64_t common_be64_get(common_be64_t value)
{
   return common_swap64(value.raw);
}

static INLINE common_be16_t common_be16_make(uint16_t value)
{
   common_be16_t be;
   be.raw = common_swap16(value);
   return be;
}

static INLINE common_be32_t common_be32_make(uint32_t value)
{
   common_be32_t be;
   be.raw = common_swap32(value);
   return be;
}

static INLINE common_be64_t common_be64_make(uint64_t value)
{
   common_be64_t be;
   be.raw = common_swap64(value);
   return be;
}

#endif
