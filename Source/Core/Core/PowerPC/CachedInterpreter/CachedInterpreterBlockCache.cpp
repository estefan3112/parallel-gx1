// Copyright 2024 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/CachedInterpreter/CachedInterpreterBlockCache.h"

#include "Core/PowerPC/CachedInterpreter/CachedInterpreterEmitter.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

CachedInterpreterBlockCache::CachedInterpreterBlockCache(JitBase& jit) : JitBaseBlockCache{jit}
{
  code_range_list_init(&m_ranges_to_free_on_next_codegen);
}

CachedInterpreterBlockCache::~CachedInterpreterBlockCache()
{
  code_range_list_free(&m_ranges_to_free_on_next_codegen);
}

void CachedInterpreterBlockCache::Init()
{
  JitBaseBlockCache::Init();
  ClearRangesToFree();
}

void CachedInterpreterBlockCache::DestroyBlock(JitBlock& block)
{
  JitBaseBlockCache::DestroyBlockCommon(block);

  if (block.near_begin != block.near_end)
    code_range_list_push_joined(&m_ranges_to_free_on_next_codegen, block.near_begin,
                                block.near_end);
}

void CachedInterpreterBlockCache::ClearRangesToFree()
{
  m_ranges_to_free_on_next_codegen.count = 0;
}

void CachedInterpreterBlockCache::WriteLinkBlock(const JitBlock::LinkData& source,
                                                 const JitBlock* dest)
{
}

void CachedInterpreterBlockCache::WriteDestroyBlock(const JitBlock& block)
{
  cached_emitter_t emit;
  cached_emitter_set_code_ptr(&emit, block.normalEntry, block.near_end);
  cached_emitter_write(&emit, cached_poison_callback, 0);
}
