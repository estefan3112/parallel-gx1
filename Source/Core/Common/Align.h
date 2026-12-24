/* SPDX-License-Identifier: CC0-1.0 */

/* A value rounded to a multiple of size, which need not be a power of two */

#ifndef COMMON_ALIGN_H
#define COMMON_ALIGN_H

#include <stdint.h>

#include <retro_inline.h>

static INLINE uint32_t common_align_down_u32(uint32_t value, uint32_t size)
{
   return value - value % size;
}

static INLINE uint64_t common_align_down_u64(uint64_t value, uint64_t size)
{
   return value - value % size;
}

static INLINE uint32_t common_align_up_u32(uint32_t value, uint32_t size)
{
   return common_align_down_u32(value + (size - 1), size);
}

static INLINE uint64_t common_align_up_u64(uint64_t value, uint64_t size)
{
   return common_align_down_u64(value + (size - 1), size);
}

#endif
