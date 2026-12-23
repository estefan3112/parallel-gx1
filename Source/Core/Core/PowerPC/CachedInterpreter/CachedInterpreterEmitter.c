/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/CachedInterpreter/CachedInterpreterEmitter.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"

int32_t cached_poison_callback(void *ppc_state, const void *operands)
{
   (void)ppc_state;
   (void)operands;
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "The Cached Interpreter reached a poisoned callback. This should never happen!"))
      Crash();
   return 0;
}

static void cached_block_note_code_ptr(cached_code_block_t *block, const uint8_t *ptr)
{
   if (ptr >= block->region && ptr <= block->region + block->region_size
         && (size_t)(ptr - block->region) > block->dirty_size)
      block->dirty_size = (size_t)(ptr - block->region);
}

void cached_block_alloc(cached_code_block_t *block, size_t size)
{
   block->region      = (uint8_t*)common_allocate_memory_pages(size);
   block->region_size = size;
   block->dirty_size  = 0;
   cached_emitter_set_code_ptr(&block->emit, block->region, block->region + size);
}

void cached_block_free(cached_code_block_t *block)
{
   if (block->region)
      common_free_memory_pages(block->region, block->region_size);
   block->region      = NULL;
   block->region_size = 0;
   block->dirty_size  = 0;
   cached_emitter_set_code_ptr(&block->emit, NULL, NULL);
}

void cached_block_clear(cached_code_block_t *block)
{
   cached_callback_t *callback = (cached_callback_t*)block->region;
   size_t count, i;

   cached_block_note_code_ptr(block, block->emit.code);
   count = (block->dirty_size + sizeof(*callback) - 1) / sizeof(*callback);
   for (i = 0; i < count; i++)
      callback[i] = cached_poison_callback;
   block->dirty_size = 0;
   cached_emitter_set_code_ptr(&block->emit, block->region, block->region + block->region_size);
}

void cached_block_set_code_ptr(cached_code_block_t *block, uint8_t *begin, uint8_t *end)
{
   cached_block_note_code_ptr(block, block->emit.code);
   cached_block_note_code_ptr(block, begin);
   cached_emitter_set_code_ptr(&block->emit, begin, end);
}

bool cached_block_is_almost_full(const cached_code_block_t *block)
{
   return block->region_size - (size_t)(block->emit.code - block->region) < 0x10000;
}
