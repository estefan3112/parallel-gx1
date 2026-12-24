// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/JitArm64Cache.h"

#include "Common/CommonTypes.h"
#include "Core/PowerPC/JitArm64/Jit.h"
#include "Core/PowerPC/JitCommon/JitBase.h"


JitArm64BlockCache::JitArm64BlockCache(JitBase& jit) : JitBaseBlockCache{jit}
{
  code_range_list_init(&m_ranges_to_free_on_next_codegen_near);
  code_range_list_init(&m_ranges_to_free_on_next_codegen_far);
}

JitArm64BlockCache::~JitArm64BlockCache()
{
  code_range_list_free(&m_ranges_to_free_on_next_codegen_near);
  code_range_list_free(&m_ranges_to_free_on_next_codegen_far);
}

void JitArm64BlockCache::Init()
{
  JitBaseBlockCache::Init();
  ClearRangesToFree();
}

void JitArm64BlockCache::WriteLinkBlock(arm64_emitter_t& emit, const JitBlock::LinkData& source,
                                        const JitBlock* dest)
{
  const u8* start = common_arm64_get_code_ptr(&emit);

  if (!dest)
  {
    common_arm64_movi2r(&emit, DISPATCHER_PC, source.exitAddress);
    if (source.call)
    {
      if (common_arm64_get_code_ptr(&emit) == start + BLOCK_LINK_FAST_BL_OFFSET - sizeof(u32))
        common_arm64_nop(&emit);
      DEBUG_ASSERT(common_arm64_get_code_ptr(&emit) == start + BLOCK_LINK_FAST_BL_OFFSET ||
                   emit.write_failed);
      common_arm64_bl_to(&emit, m_jit.GetAsmRoutines()->dispatcher);
    }
    else
    {
      common_arm64_b_to(&emit, m_jit.GetAsmRoutines()->dispatcher);
    }
  }
  else
  {
    if (source.call)
    {
      // The "fast" BL should be the last instruction, so that the return address matches the
      // address that was pushed onto the stack by the function that called WriteLinkBlock
      arm64_fixup_branch_t fast = common_arm64_b_cc(&emit, CC_GT);
      common_arm64_b_to(&emit, source.exitFarcode);
      DEBUG_ASSERT(common_arm64_get_code_ptr(&emit) == start + BLOCK_LINK_FAST_BL_OFFSET ||
                   emit.write_failed);
      common_arm64_set_jump_target(&emit, fast);
      common_arm64_bl_to(&emit, dest->normalEntry);
    }
    else
    {
      // Are we able to jump directly to the block?
      s64 block_distance = ((s64)dest->normalEntry - (s64)common_arm64_get_code_ptr(&emit)) >> 2;
      if (block_distance >= -0x40000 && block_distance <= 0x3FFFF)
      {
        common_arm64_b_cc_to(&emit, CC_GT, dest->normalEntry);
        common_arm64_b_to(&emit, source.exitFarcode);
      }
      else
      {
        arm64_fixup_branch_t slow = common_arm64_b_cc(&emit, CC_LE);
        common_arm64_b_to(&emit, dest->normalEntry);
        common_arm64_set_jump_target(&emit, slow);
        common_arm64_b_to(&emit, source.exitFarcode);
      }
    }
  }

  // Use a fixed number of instructions so we have enough room for any patching needed later.
  const u8* end = start + BLOCK_LINK_SIZE;
  while (common_arm64_get_code_ptr(&emit) < end)
  {
    common_arm64_brk(&emit, 101);
    if (emit.write_failed)
      return;
  }
  ASSERT(common_arm64_get_code_ptr(&emit) == end);
}

void JitArm64BlockCache::WriteLinkBlock(const JitBlock::LinkData& source, const JitBlock* dest)
{
  common_jit_page_write_enable_execute_disable(source.exitPtrs);
  u8* location = source.exitPtrs;
  arm64_emitter_t emit = common_arm64_emitter(location, location + BLOCK_LINK_SIZE);

  auto& jit = static_cast<JitArm64&>(m_jit);
  auto& jit_emitter = jit.m_code.emit;
  emit.writable_region_diff = jit_emitter.writable_region_diff;

  WriteLinkBlock(emit, source, dest);
  common_arm64_flush_icache(&emit);
  common_jit_page_write_disable_execute_enable(source.exitPtrs);
}

void JitArm64BlockCache::WriteDestroyBlock(const JitBlock& block)
{
  // Only clear the entry point as we might still be within this block.
  arm64_emitter_t emit = common_arm64_emitter(block.normalEntry, block.normalEntry + 4);

  auto& jit = static_cast<JitArm64&>(m_jit);
  auto& jit_emitter = jit.m_code.emit;
  emit.writable_region_diff = jit_emitter.writable_region_diff;

  common_jit_page_write_enable_execute_disable(block.normalEntry);
  common_arm64_brk(&emit, 0x123);
  common_arm64_flush_icache(&emit);
  common_jit_page_write_disable_execute_enable(block.normalEntry);
}

void JitArm64BlockCache::DestroyBlock(JitBlock& block)
{
  JitBaseBlockCache::DestroyBlockCommon(block);

  if (block.near_begin != block.near_end)
    code_range_list_push(&m_ranges_to_free_on_next_codegen_near, block.near_begin, block.near_end);
  if (block.far_begin != block.far_end)
    code_range_list_push(&m_ranges_to_free_on_next_codegen_far, block.far_begin, block.far_end);
}

const CodeRangeList& JitArm64BlockCache::GetRangesToFreeNear() const
{
  return m_ranges_to_free_on_next_codegen_near;
}

const CodeRangeList& JitArm64BlockCache::GetRangesToFreeFar() const
{
  return m_ranges_to_free_on_next_codegen_far;
}

void JitArm64BlockCache::ClearRangesToFree()
{
  m_ranges_to_free_on_next_codegen_near.count = 0;
  m_ranges_to_free_on_next_codegen_far.count = 0;
}
