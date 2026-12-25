/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64Common/ConstantPool.h"

#include <string.h>

#include "Common/MsgHandler.h"

void constant_pool_init(constant_pool_t *pool, void *memory, size_t size)
{
   pool->region      = (u8 *)memory;
   pool->region_size = size;
   if (!pool->infos.keys)
      constant_pool_infos_init(&pool->infos, size / CONST_POOL_ALIGNMENT);
   constant_pool_clear(pool);
}

void constant_pool_free(constant_pool_t *pool)
{
   constant_pool_infos_free(&pool->infos);
   memset(pool, 0, sizeof(*pool));
}

void constant_pool_clear(constant_pool_t *pool)
{
   pool->used = 0;
   constant_pool_infos_clear(&pool->infos);
}

const u8 *constant_pool_get(constant_pool_t *pool, const void *value, size_t size)
{
   constant_pool_info_t *info = constant_pool_infos_get(&pool->infos, value);

   if (info && !info->location)
   {
      const size_t start =
            (pool->used + CONST_POOL_ALIGNMENT - 1) & ~(size_t)(CONST_POOL_ALIGNMENT - 1);
      if (start + size <= pool->region_size)
      {
         info->location = memcpy(pool->region + start, value, size);
         info->size     = size;
         pool->used     = start + size;
      }
   }

   /* a constant is known by its address, and always used whole */
   if (!info || info->size != size)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "No room in the constant pool for a constant of %u bytes",
            (unsigned)size);
      return (const u8 *)value;
   }
   return (const u8 *)info->location;
}
