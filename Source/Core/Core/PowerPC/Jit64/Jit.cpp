// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include <cinttypes>
#include <cstring>
#include <map>
#include <string>
#include <utility>

#include <cstdio>

// for the PROFILER stuff
#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Swap.h"
#include "Common/x64ABI.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/Host.h"
#include "Core/MachineContext.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/Jit64/JitAsm.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/Jit64Common/TrampolineCache.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


// Dolphin's PowerPC->x86_64 JIT dynamic recompiler
// Written mostly by ector (hrydgard)
// Features:
// * Basic block linking
// * Fast dispatcher

// Unfeatures:
// * Does not recompile all instructions - sometimes falls back to inserting a CALL to the
// corresponding Interpreter function.

// Open questions
// * Should there be any statically allocated registers? r3, r4, r5, r8, r0 come to mind.. maybe sp
// * Does it make sense to finish off the remaining non-jitted instructions? Seems we are hitting
// diminishing returns.

// Other considerations
//
// We support block linking. Reserve space at the exits of every block for a full 5-byte jmp. Save
// 16-bit offsets
// from the starts of each block, marking the exits so that they can be nicely patched at any time.
//
// Blocks do NOT use call/ret, they only jmp to each other and to the dispatcher when necessary.
//
// All blocks that can be precompiled will be precompiled. Code will be memory protected - any write
// will mark
// the region as non-compilable, and all links to the page will be torn out and replaced with
// dispatcher jmps.
//
// Alternatively, icbi instruction SHOULD mark where we can't compile
//
// Seldom-happening events is handled by adding a decrement of a counter to all blr instructions
// (which are
// expensive anyway since we need to return to dispatcher, except when they can be predicted).

// TODO: SERIOUS synchronization problem with the video backend setting tokens and breakpoints in
// dual core mode!!!
//       Somewhat fixed by disabling idle skipping when certain interrupts are enabled
//       This is no permanent reliable fix
// TODO: Zeldas go whacko when you hang the gfx thread

// Idea - Accurate exception handling
// Compute register state at a certain instruction by running the JIT in "dry mode", and stopping at
// the right place.
// Not likely to be done :P

// Optimization Ideas -
/*
  * Assume SP is in main RAM (in Wii mode too?) - partly done
  * Assume all floating point loads and double precision loads+stores are to/from main ram
    (single precision stores can be used in write gather pipe, specialized fast check added)
  * AMD only - use movaps instead of movapd when loading ps from memory?
  * HLE functions like floorf, sin, memcpy, etc - they can be much faster
  * ABI optimizations - drop F0-F13 on blr, for example. Watch out for context switching.
    CR2-CR4 are non-volatile, rest of CR is volatile -> dropped on blr.
  R5-R12 are volatile -> dropped on blr.
  * classic inlining across calls.
  * Track which registers a block clobbers without using, then take advantage of this knowledge
    when compiling a block that links to that block.
  * Track more dependencies between instructions, e.g. avoiding PPC_FP code, single/double
    conversion, movddup on non-paired singles, etc where possible.
  * Support loads/stores directly from xmm registers in jit_util and the backpatcher; this might
    help AMD a lot since gpr/xmm transfers are slower there.
  * Smarter register allocation in general; maybe learn to drop values once we know they won't be
    used again before being overwritten?
  * More flexible reordering; there's limits to how far we can go because of exception handling
    and such, but it's currently limited to integer ops only. This can definitely be made better.
*/

Jit64::Jit64(Core::System& system) : emu_code_block_t{}
{
  jit_base_construct(this, &system, CPU_CORE_JIT64);
  routines = &m_routines;
  jit64_block_init(this, this, true);
  jit64_block_init(&m_trampolines, this, false);
  jit64_block_init(&m_asm, this, false);
}

Jit64::~Jit64()
{
  free_range_set_free(&m_free_ranges_near);
  free_range_set_free(&m_free_ranges_far);
  jit64_block_free(&m_asm);
  jit64_block_free(&m_trampolines);
  jit64_block_free(this);
  if (m_code.region)
    common_x64_block_free_code_space(&m_code);
  jit_base_destroy(this);
}

bool Jit64::HandleFault(uintptr_t access_address, SContext* ctx)
{
  // This generates some fairly heavy trampolines, but it doesn't really hurt.
  // Only instructions that access I/O will get these, and there won't be that
  // many of them in a typical program/game.

  auto& memory = m_system->GetMemory();
  bool missing = false;

  if (mem_is_address_in_fastmem_area(&memory, reinterpret_cast<u8*>(access_address)))
  {
    auto& ppc_state = m_system->GetPPCState();
    const uintptr_t memory_base =
        reinterpret_cast<uintptr_t>(ppc_state.msr.DR ? memory.logical_base : memory.physical_base);

    if (access_address < memory_base || access_address >= memory_base + 0x1'0000'0000)
    {
      WARN_LOG(DYNA_REC,
               "Jit64 address calculation overflowed! Please report if this happens a lot. "
               "PC %#018" PRIx64 ", access address %#018" PRIx64 ", memory base %#018" PRIx64
               ", MSR.DR %u",
               (u64)ctx->CTX_PC, (u64)access_address, (u64)memory_base, ppc_state.msr.DR);
    }
    // a page the game's page table maps, not mapped on the host yet: mapped now, the access runs
    // again and stays fast
    else if (ppc_state.msr.DR &&
             common_x64_block_is_in_space(&m_code, reinterpret_cast<u8*>(ctx->CTX_PC)) &&
             mmu_map_page_for_fastmem_fault(m_mmu, static_cast<u32>(access_address - memory_base),
                                            &missing))
    {
      return true;
    }

    return BackPatch(ctx, missing);
  }

  return false;
}

bool Jit64::BackPatch(SContext* ctx, bool restorable)
{
  u8* codePtr = reinterpret_cast<u8*>(ctx->CTX_PC);

  if (!common_x64_block_is_in_space(&m_code, codePtr))
    return false;  // this will become a regular crash real soon after this

  trampoline_info_t* const found = back_patch_infos_find(&m_back_patch_info, codePtr);
  if (!found)
  {
    PanicAlert("BackPatch: no register use entry for address %p",
               static_cast<const void*>(codePtr));
    return false;
  }

  trampoline_info_t& info = *found;

  u8* exceptionHandler = nullptr;
  if (jo.memcheck)
  {
    u8* const* const handler = exception_handlers_find(&m_exception_handler_at_loc, codePtr);
    if (handler)
      exceptionHandler = *handler;
  }

  // In the trampoline code, we jump back into the block at the beginning
  // of the next instruction. The next instruction comes immediately
  // after the backpatched operation, or BACKPATCH_SIZE bytes after the start
  // of the backpatched operation, whichever comes last. (The JIT inserts NOPs
  // into the original code if necessary to ensure there is enough space
  // to insert the backpatch jump.)

  const u8* trampoline = info.trampoline;
  if (!trampoline)
  {
    js.generatingTrampoline = true;
    js.trampolineExceptionHandler = exceptionHandler;
    js.compilerPC = info.pc;

    // Generate the trampoline.
    trampoline = jit64_generate_trampoline(&m_trampolines, &info);
    info.trampoline = trampoline;
    js.generatingTrampoline = false;
    js.trampolineExceptionHandler = nullptr;
  }

  u8* start = info.start;

  if (restorable && info.len <= sizeof(m_fastmem_sites[0].code) &&
      m_num_fastmem_sites < MAX_FASTMEM_SITES)
  {
    FastmemSite& site = m_fastmem_sites[m_num_fastmem_sites++];
    site.start = start;
    site.len = static_cast<u8>(info.len);
    std::memcpy(site.code, start, info.len);
  }

  // Patch the original memory operation.
  x64_emitter_t emitter = {start, start + info.len};
  common_x64_jmp(&emitter, trampoline, false);
  // NOPs become dead code
  const u8* end = info.start + info.len;
  for (const u8* i = common_x64_get_code_ptr(&emitter); i < end; ++i)
    common_x64_int3(&emitter);

  // Rewind time to just before the start of the write block. If we swapped memory
  // before faulting (eg: the store+swap was not an atomic op like MOVBE), let's
  // swap it back so that the swap can happen again (this double swap isn't ideal but
  // only happens the first time we fault).
  if (info.nonAtomicSwapStoreSrc != INVALID_REG)
  {
    u64* ptr = ContextRN(ctx, info.nonAtomicSwapStoreSrc);
    switch (info.accessSize << 3)
    {
    case 8:
      // No need to swap a byte
      break;
    case 16:
      *ptr = common_swap16(static_cast<u16>(*ptr));
      break;
    case 32:
      *ptr = common_swap32(static_cast<u32>(*ptr));
      break;
    case 64:
      *ptr = common_swap64(static_cast<u64>(*ptr));
      break;
    default:
      DEBUG_ASSERT(false);
      break;
    }
  }

  // This is special code to undo the LEA in SafeLoadToReg if it clobbered the address
  // register in the case where reg_value shared the same location as opAddress.
  if (info.offsetAddedToAddress)
  {
    u64* ptr = ContextRN(ctx, common_x64_oparg_get_simple_reg(info.op_arg));
    *ptr = static_cast<u32>(*ptr - info.offset);
  }

  ctx->CTX_PC = reinterpret_cast<u64>(trampoline);

  return true;
}

void Jit64::Init()
{
  jit_base_init_fastmem_arena(this);

  /* blocks destroyed and compiled again leave the free code in pieces: room for them from the
   * start, not found by growing in play */
  free_range_set_reserve(&m_free_ranges_near, FREE_RANGES_RESERVED);
  free_range_set_reserve(&m_free_ranges_far, FREE_RANGES_RESERVED);

  jit_base_refresh_config(this);

  EnableBlockLink();

  jo.optimizeGatherPipe = true;
  jo.accurateSinglePrecision = true;
  js.fastmemLoadStore = nullptr;
  js.compilerPC = 0;

  gpr.SetEmitter(&m_code.emit);
  fpr.SetEmitter(&m_code.emit);

  const size_t routines_size = JIT64_ASM_CODE_SIZE;
  const size_t trampolines_size = jo.memcheck ? TRAMPOLINE_CODE_SIZE_MMU : TRAMPOLINE_CODE_SIZE;
  const size_t farcode_size = jo.memcheck ? FARCODE_SIZE_MMU : FARCODE_SIZE;
  const size_t constpool_size = CONST_POOL_SIZE;
  common_x64_block_alloc_code_space(&m_code, JIT64_CODE_SIZE + routines_size + trampolines_size +
                                                 farcode_size + constpool_size);
  common_x64_block_add_child_code_space(&m_code, &m_asm.m_code, routines_size);
  common_x64_block_add_child_code_space(&m_code, &m_trampolines.m_code, trampolines_size);
  common_x64_block_add_child_code_space(&m_code, &m_far_code, farcode_size);
  constant_pool_init(&m_const_pool,
                     common_x64_block_alloc_child_code_space(&m_code, constpool_size),
                     constpool_size);
  common_x64_block_reset_code_ptr(&m_code);

  jit_base_init_blr_optimization(this);

  jit_blocks_init(&blocks);
  jit64_asm_init(&m_asm, &m_routines);

  // important: do this *after* generating the global asm routines, because we can't use farcode in
  // them.
  // it'll crash because the farcode functions get cleared on JIT clears.
  m_far_code_enabled = true;
  jit64_block_clear(this);

  EnableOptimization();

  ResetFreeMemoryRanges();
}

void Jit64::ClearCache()
{
  m_num_fastmem_sites = 0;
  jit_blocks_clear(&blocks);
  jit_blocks_clear_ranges_to_free(&blocks);
  common_x64_block_clear_code_space(&m_trampolines.m_code);
  common_x64_block_clear_code_space(&m_far_code);
  constant_pool_clear(&m_const_pool);
  common_x64_block_clear_code_space(&m_code);
  jit64_block_clear(this);
  jit_base_refresh_config(this);
  jit64_asm_regenerate(&m_asm, &m_routines);
  ResetFreeMemoryRanges();
}

void Jit64::RestoreFastmemAccesses()
{
  u32 i;
  for (i = 0; i < m_num_fastmem_sites; i++)
    std::memcpy(m_fastmem_sites[i].start, m_fastmem_sites[i].code, m_fastmem_sites[i].len);
  m_num_fastmem_sites = 0;
}

/* What is kept by the address of a load or store in code that is free to be written over goes: the
 * maps would otherwise keep an entry for every address code was ever at, and grow to that. By
 * address where little was freed, by a pass over a map where much was. */
#define FORGET_FREED_CODE(name, map)                                                               \
  do                                                                                               \
  {                                                                                                \
    if (!(map).count)                                                                              \
      break;                                                                                       \
    if (freed * 2 <= (map).mask + 1)                                                               \
    {                                                                                              \
      size_t near_range;                                                                           \
      for (near_range = 0; near_range < blocks.free_near.count; near_range++)                      \
      {                                                                                            \
        const u8* at = blocks.free_near.data[near_range].from;                                     \
        for (; at < blocks.free_near.data[near_range].to; at++)                                    \
          name##_erase(&(map), at);                                                                \
      }                                                                                            \
    }                                                                                              \
    else                                                                                           \
    {                                                                                              \
      size_t slot = 0;                                                                             \
      while (slot <= (map).mask)                                                                   \
      {                                                                                            \
        uintptr_t key;                                                                             \
        /* an entry erased leaves another, or none, in its slot */                                 \
        if (name##_slot_key(&(map), slot, &key) &&                                                 \
            free_range_set_contains(&m_free_ranges_near, reinterpret_cast<u8*>(key)))              \
          name##_erase(&(map), reinterpret_cast<const void*>(key));                                \
        else                                                                                       \
          slot++;                                                                                  \
      }                                                                                            \
    }                                                                                              \
  } while (0)

void Jit64::FreeRanges()
{
  size_t freed = 0;
  size_t range;
  // Check if any code blocks have been freed in the block cache and transfer this information to
  // the local rangesets to allow overwriting them with new code.
  for (range = 0; range < blocks.free_near.count; range++)
  {
    u8* const from = blocks.free_near.data[range].from;
    u8* const to = blocks.free_near.data[range].to;
    u32 i = 0;
    freed += to - from;
    // code to be written over is not put back
    while (i < m_num_fastmem_sites)
    {
      if (m_fastmem_sites[i].start >= from && m_fastmem_sites[i].start < to)
        m_fastmem_sites[i] = m_fastmem_sites[--m_num_fastmem_sites];
      else
        i++;
    }
    free_range_set_insert(&m_free_ranges_near, from, to);
  }
  FORGET_FREED_CODE(back_patch_infos, m_back_patch_info);
  FORGET_FREED_CODE(exception_handlers, m_exception_handler_at_loc);
  for (range = 0; range < blocks.free_far.count; range++)
    free_range_set_insert(&m_free_ranges_far, blocks.free_far.data[range].from,
                          blocks.free_far.data[range].to);
  jit_blocks_clear_ranges_to_free(&blocks);
}

void Jit64::ResetFreeMemoryRanges()
{
  // Set the entire near and far code regions as unused.
  free_range_set_clear(&m_free_ranges_near);
  free_range_set_insert(&m_free_ranges_near, m_code.region, m_code.region + m_code.region_size);
  free_range_set_clear(&m_free_ranges_far);
  free_range_set_insert(&m_free_ranges_far, m_far_code.emit.code, m_far_code.emit.code_end);
}

void Jit64::Shutdown()
{
  common_x64_block_free_code_space(&m_code);

  auto& memory = m_system->GetMemory();
  mem_shutdown_fastmem_arena(&memory);

  jit_blocks_shutdown(&blocks);
  m_far_code_enabled = false;
  constant_pool_free(&m_const_pool);
}

void Jit64::FallBackToInterpreter(UGeckoInstruction inst)
{
  FlushCarry();
  gpr.Flush(0xFFFFFFFF, RegCache::FlushMode::Full, RegCache::IgnoreDiscardedRegisters::Yes);
  fpr.Flush(0xFFFFFFFF, RegCache::FlushMode::Full, RegCache::IgnoreDiscardedRegisters::Yes);

  if (js.op->canEndBlock)
  {
    common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.compilerPC));
    common_x64_mov(&m_code.emit, 32, PPCSTATE(npc), common_x64_imm32(js.compilerPC + 4));
  }

  interp_instruction_t instr = ppc_get_op_info(inst)->interpret;
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function_pc(&m_code.emit, (const void*)instr, m_system->GetInterpreter(),
                                  inst.hex);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);

  // If the instruction wrote to any registers which were marked as discarded,
  // we must mark them as no longer discarded
  gpr.Reset(js.op->regsOut);
  fpr.Reset(ppc_code_op_fregs_out(js.op));

  // We must also update constant propagation
  const_prop_forget(&m_constant_propagation, js.op->regsOut);

  if (js.op->opinfo->flags & FL_SET_MSR)
    EmitUpdateMembase();

  if (js.op->canEndBlock)
  {
    if (js.isLastInstruction)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
      common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
      WriteExceptionExit();
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
      common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(js.compilerPC + 4));
      x64_fixup_branch_t c = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
      common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
      WriteExceptionExit();
      common_x64_set_jump_target(&m_code.emit, c);
    }
  }
  else if (jit_base_should_handle_fp_exception(this, js.op))
  {
    common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_PROGRAM));
    x64_fixup_branch_t exception = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);

    jit64_switch_to_far_code(this);
    common_x64_set_jump_target(&m_code.emit, exception);

    RCForkGuard gpr_guard = gpr.Fork();
    RCForkGuard fpr_guard = fpr.Fork();

    gpr.Flush();
    fpr.Flush();

    common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.op->address));
    WriteExceptionExit();
    jit64_switch_to_near_code(this);
  }
}

void Jit64::HLEFunction(u32 hook_index)
{
  gpr.Flush();
  fpr.Flush();
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function_c(&m_code.emit, (const void*)(hle_execute), hook_index);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
}

void Jit64::DoNothing(UGeckoInstruction _inst)
{
  // Yup, just don't do anything.
}

bool Jit64::Cleanup()
{
  bool did_something = false;

  if (jo.optimizeGatherPipe && js.fifoBytesSinceCheck > 0)
  {
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), PPCSTATE(gather_pipe_ptr));
    common_x64_sub(&m_code.emit, 64, common_x64_r(RSCRATCH), PPCSTATE(gather_pipe_base_ptr));
    common_x64_cmp(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm32(GATHER_PIPE_SIZE));
    x64_fixup_branch_t exit = common_x64_j_cc(&m_code.emit, CC_L, X64_JUMP_SHORT);
    common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
    common_x64_abi_call_function_p(&m_code.emit, (const void*)gp_fifo_update_gather_pipe,
                                   &m_system->GetGPFifo());
    common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
    common_x64_set_jump_target(&m_code.emit, exit);
    did_something = true;
  }

  if (m_ppc_state->feature_flags & FEATURE_FLAG_PERFMON)
  {
    common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
    common_x64_abi_call_function_cccp(&m_code.emit, (const void*)(ppc_update_performance_monitor),
                                      js.downcountAmount, js.numLoadStoreInst,
                                      js.numFloatingPointInst, m_ppc_state);
    common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
    did_something = true;
  }

  return did_something;
}

void Jit64::FakeBLCall(u32 after)
{
  if (!m_enable_blr_optimization)
    return;

  // Past the budget no frame is made: the return goes through the dispatcher.
  x64_fixup_branch_t too_deep;
  if (m_check_blr_stack)
    too_deep = CheckBLRStack();

  // We may need to fake the BLR stack on inlined CALL instructions.
  // Else we can't return to this location any more.
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm64(u64(m_ppc_state->feature_flags) << 32 | after));
  common_x64_push_r(&m_code.emit, RSCRATCH2);
  x64_fixup_branch_t skip_exit = common_x64_call_forward(&m_code.emit);
  common_x64_pop_r(&m_code.emit, RSCRATCH2);
  JustWriteExit(after, false, 0);
  common_x64_set_jump_target(&m_code.emit, skip_exit);
  if (m_check_blr_stack)
    common_x64_set_jump_target(&m_code.emit, too_deep);
}

// Branches when the guest's unreturned calls are past the budget
x64_fixup_branch_t Jit64::CheckBLRStack()
{
  common_x64_cmp(&m_code.emit, 64, common_x64_r(RSP), PPCSTATE(blr_stack_limit));
  return common_x64_j_cc(&m_code.emit, CC_B, X64_JUMP_NEAR);
}

// Past the budget, drops the frames and goes to the destination (pc already, when nullptr)
// through the dispatcher
void Jit64::WriteDeepCallExit(const u32* destination)
{
  x64_fixup_branch_t too_deep = CheckBLRStack();
  jit64_switch_to_far_code(this);
  common_x64_set_jump_target(&m_code.emit, too_deep);
  jit64_reset_stack(&m_code.emit);
  if (destination)
    common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(*destination));
  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));
  common_x64_jmp(&m_code.emit, routines->dispatcher, false);
  jit64_switch_to_near_code(this);
}

void Jit64::EmitUpdateMembase()
{
  common_x64_mov(&m_code.emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));
}

void Jit64::MSRUpdated(const x64_oparg_t& msr, X64Reg scratch_reg)
{
  ASSERT(!common_x64_oparg_is_simple_reg_eq(msr, scratch_reg));

  constexpr u32 dr_bit = 1 << MSR_DR_SHIFT;

  // Update mem_ptr
  auto& memory = m_system->GetMemory();
  if (common_x64_oparg_is_imm(msr))
  {
    common_x64_mov(&m_code.emit, 64, common_x64_r(RMEM),
                   common_x64_imm_ptr((common_x64_oparg_imm32(msr) >> MSR_DR_SHIFT & 1) ?
                                          memory.logical_base :
                                          memory.physical_base));
  }
  else
  {
    common_x64_mov(&m_code.emit, 64, common_x64_r(RMEM), common_x64_imm_ptr(memory.logical_base));
    common_x64_mov(&m_code.emit, 64, common_x64_r(scratch_reg),
                   common_x64_imm_ptr(memory.physical_base));
    common_x64_test(&m_code.emit, 32, msr, common_x64_imm32(dr_bit));
    common_x64_cmovcc(&m_code.emit, 64, RMEM, common_x64_r(scratch_reg), CC_Z);
  }
  common_x64_mov(&m_code.emit, 64, PPCSTATE(mem_ptr), common_x64_r(RMEM));

  // Update feature_flags
  static_assert(MSR_DR_SHIFT == 4);
  static_assert(MSR_IR_SHIFT == 5);
  static_assert(FEATURE_FLAG_MSR_DR == 1 << 0);
  static_assert(FEATURE_FLAG_MSR_IR == 1 << 1);
  const u32 other_feature_flags = m_ppc_state->feature_flags & ~0x3;
  if (common_x64_oparg_is_imm(msr))
  {
    common_x64_mov(
        &m_code.emit, 32, PPCSTATE(feature_flags),
        common_x64_imm32(other_feature_flags | ((common_x64_oparg_imm32(msr) >> 4) & 0x3)));
  }
  else
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(scratch_reg), msr);
    common_x64_shr(&m_code.emit, 32, common_x64_r(scratch_reg), common_x64_imm8(4));
    common_x64_and(&m_code.emit, 32, common_x64_r(scratch_reg), common_x64_imm32(0x3));
    if (other_feature_flags != 0)
      common_x64_or(&m_code.emit, 32, common_x64_r(scratch_reg),
                    common_x64_imm32(other_feature_flags));
    common_x64_mov(&m_code.emit, 32, PPCSTATE(feature_flags), common_x64_r(scratch_reg));
  }

  // Call PageTableUpdatedFromJit if needed
  if (!common_x64_oparg_is_imm(msr) || (common_x64_oparg_imm32(msr) >> MSR_DR_SHIFT & 1))
  {
    gpr.Flush();
    fpr.Flush();
    x64_fixup_branch_t dr_unset;
    if (!common_x64_oparg_is_imm(msr))
    {
      common_x64_test(&m_code.emit, 32, msr, common_x64_imm32(dr_bit));
      dr_unset = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
    }
    common_x64_cmp(&m_code.emit, 8, PPCSTATE(pagetable_update_pending), common_x64_imm8(0));
    x64_fixup_branch_t update_not_pending = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);
    common_x64_abi_call_function_p(&m_code.emit, (const void*)&mmu_page_table_updated,
                                   &m_system->GetMMU());
    common_x64_set_jump_target(&m_code.emit, update_not_pending);
    if (!common_x64_oparg_is_imm(msr))
      common_x64_set_jump_target(&m_code.emit, dr_unset);
  }
}

void Jit64::WriteExit(u32 destination, bool bl, u32 after)
{
  if (!m_enable_blr_optimization)
    bl = false;

  Cleanup();

  if (bl)
  {
    if (m_check_blr_stack)
      WriteDeepCallExit(&destination);
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                   common_x64_imm64(u64(m_ppc_state->feature_flags) << 32 | after));
    common_x64_push_r(&m_code.emit, RSCRATCH2);
  }

  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));

  JustWriteExit(destination, bl, after);
}

void Jit64::JustWriteExit(u32 destination, bool bl, u32 after)
{
  // If nobody has taken care of this yet (this can be removed when all branches are done)
  jit_block_t* b = js.curBlock;
  jit_exit_t exit = {};
  exit.address = destination;
  exit.linked = false;
  exit.call = bl;

  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(destination));

  // Perform downcount flag check, followed by the requested exit
  if (bl)
  {
    x64_fixup_branch_t do_timing = common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_NEAR);
    jit64_switch_to_far_code(this);
    common_x64_set_jump_target(&m_code.emit, do_timing);
    common_x64_call(&m_code.emit, routines->do_timing);
    x64_fixup_branch_t after_fixup = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    jit64_switch_to_near_code(this);

    exit.code = m_code.emit.code;
    common_x64_call(&m_code.emit, routines->dispatcher_no_timing_check);

    common_x64_set_jump_target(&m_code.emit, after_fixup);
    common_x64_pop_r(&m_code.emit, RSCRATCH);
    JustWriteExit(after, false, 0);
  }
  else
  {
    common_x64_j_cc_to(&m_code.emit, CC_LE, routines->do_timing);

    exit.code = m_code.emit.code;
    // Padding required for correctness, as the JMP length might differ between dispatcher and
    // linked block: if this wrote a Short JMP but then JitBlockCache::WriteLinkBlock wrote a Near
    // JMP, the latter would overwrite other instructions.
    common_x64_jmp(&m_code.emit, routines->dispatcher_no_timing_check, true);
  }

  jit_blocks_add_exit(&blocks, b, &exit);
}

void Jit64::WriteExitDestInRSCRATCH(bool bl, u32 after)
{
  if (!m_enable_blr_optimization)
    bl = false;
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
  Cleanup();

  if (bl)
  {
    if (m_check_blr_stack)
      WriteDeepCallExit(nullptr);
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                   common_x64_imm64(u64(m_ppc_state->feature_flags) << 32 | after));
    common_x64_push_r(&m_code.emit, RSCRATCH2);
  }

  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));
  if (bl)
  {
    common_x64_call(&m_code.emit, routines->dispatcher);
    common_x64_pop_r(&m_code.emit, RSCRATCH);
    JustWriteExit(after, false, 0);
  }
  else
  {
    common_x64_jmp(&m_code.emit, routines->dispatcher, false);
  }
}

void Jit64::WriteBLRExit()
{
  if (!m_enable_blr_optimization)
  {
    WriteExitDestInRSCRATCH();
    return;
  }
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
  bool disturbed = Cleanup();
  if (disturbed)
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
  if (m_ppc_state->feature_flags != 0)
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2),
                   common_x64_imm32(m_ppc_state->feature_flags));
    common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
  }
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(js.downcountAmount));
  common_x64_cmp(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_mdisp(RSP, 8));
  common_x64_j_cc_to(&m_code.emit, CC_NE, routines->dispatcher_mispredicted_blr);
  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);
}

void Jit64::WriteRfiExitDestInRSCRATCH()
{
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
  common_x64_mov(&m_code.emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
  Cleanup();
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function_p(&m_code.emit, (const void*)ppc_check_exceptions,
                                 m_system->GetPowerPC());
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  EmitUpdateMembase();
  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));
  common_x64_jmp(&m_code.emit, routines->dispatcher, false);
}

void Jit64::WriteIdleExit(u32 destination)
{
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function(&m_code.emit, (const void*)ct_global_idle);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(destination));
  WriteExceptionExit();
}

void Jit64::WriteExceptionExit()
{
  Cleanup();
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
  common_x64_mov(&m_code.emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function_p(&m_code.emit, (const void*)ppc_check_exceptions,
                                 m_system->GetPowerPC());
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  EmitUpdateMembase();
  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));
  common_x64_jmp(&m_code.emit, routines->dispatcher, false);
}

void Jit64::WriteExternalExceptionExit()
{
  Cleanup();
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
  common_x64_mov(&m_code.emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function_p(&m_code.emit, (const void*)ppc_check_external_exceptions,
                                 m_system->GetPowerPC());
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  EmitUpdateMembase();
  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(js.downcountAmount));
  common_x64_jmp(&m_code.emit, routines->dispatcher, false);
}

void Jit64::Run()
{
  jiti_update_membase(m_system->GetJitInterface());

  CompiledCode pExecAddr = (CompiledCode)routines->enter_code;
  pExecAddr();
}

void Jit64::SingleStep()
{
  jiti_update_membase(m_system->GetJitInterface());

  CompiledCode pExecAddr = (CompiledCode)routines->enter_code;
  pExecAddr();
}

void Jit64::Jit(u32 em_address)
{
  if (em_address == m_no_space_address)
    jit_base_interpret_block(this, em_address);
  else
    Jit(em_address, true);
}

void Jit64::Jit(u32 em_address, bool clear_cache_and_retry_on_failure)
{
  if (common_x64_block_is_almost_full(&m_trampolines.m_code) || g_core_config.jit_no_block_cache)
  {
    if (!g_core_config.jit_no_block_cache)
    {
      WARN_LOG(DYNA_REC, "flushing trampoline code cache, please report if this happens a lot");
    }
    ClearCache();
  }
  else if (jit_blocks_resume(&blocks, em_address, m_ppc_state->feature_flags))
  {
    return;
  }
  FreeRanges();

  std::size_t block_size = JIT_CODE_BUFFER_SIZE;

  // Analyze the block, collect all instructions it is made of (including inlining,
  // if that is enabled), reorder instructions for optimal performance, and join joinable
  // instructions.
  const u32 nextPC = ppc_analyze_block(&analyzer, em_address, &code_block, m_code_buffer, block_size);

  if (code_block.memory_exception)
  {
    // Address of instruction could not be translated
    m_ppc_state->npc = nextPC;
    m_ppc_state->Exceptions |= EXCEPTION_ISI;
    ppc_check_exceptions(m_system->GetPowerPC());
    jiti_update_membase(m_system->GetJitInterface());
    WARN_LOG(POWERPC, "ISI exception at %#010x", nextPC);
    return;
  }

  if (SetEmitterStateToFreeCodeRegion())
  {
    u8* near_start = m_code.emit.code;
    u8* far_start = m_far_code.emit.code;

    jit_block_t* b = jit_blocks_allocate(&blocks, em_address);
    if (DoJit(em_address, b, nextPC))
    {
      // Code generation succeeded.

      // Mark the memory regions that this code block uses as used in the local rangesets.
      u8* near_end = m_code.emit.code;
      if (near_start != near_end)
        free_range_set_erase(&m_free_ranges_near, near_start, near_end);
      u8* far_end = m_far_code.emit.code;
      if (far_start != far_end)
        free_range_set_erase(&m_free_ranges_far, far_start, far_end);

      // Store the used memory regions in the block so we know what to mark as unused when the
      // block gets invalidated.
      b->near_begin = near_start;
      b->near_end = near_end;
      b->far_begin = far_start;
      b->far_end = far_end;

      jit_blocks_finalize(&blocks, b, jo.enableBlocklink, &code_block, m_code_buffer);

      return;
    }
    jit_blocks_abandon(&blocks, b);
  }

  if (clear_cache_and_retry_on_failure)
  {
    // Code generation failed due to not enough free space in either the near or far code regions.
    // Clear the entire JIT cache and retry.
    WARN_LOG(DYNA_REC, "flushing code caches, please report if this happens a lot");
    ClearCache();
    Jit(em_address, false);
    return;
  }

  // With the whole cache free this block does not fit: it runs without being compiled
  jit_base_interpret_block(this, em_address);
}

bool Jit64::SetEmitterStateToFreeCodeRegion()
{
  // Find the largest free memory blocks and set code emitters to point at them.
  // If we can't find a free block return false instead, which will trigger a JIT cache clear.
  const free_range_t free_near = free_range_set_largest(&m_free_ranges_near);
  if (!free_near.from)
  {
    WARN_LOG(DYNA_REC, "Failed to find free memory region in near code region.");
    return false;
  }
  common_x64_block_set_code_ptr(&m_code, free_near.from, free_near.to, false);

  const free_range_t free_far = free_range_set_largest(&m_free_ranges_far);
  if (!free_far.from)
  {
    WARN_LOG(DYNA_REC, "Failed to find free memory region in far code region.");
    return false;
  }
  common_x64_block_set_code_ptr(&m_far_code, free_far.from, free_far.to, false);

  return true;
}

bool Jit64::DoJit(u32 em_address, jit_block_t* b, u32 nextPC)
{
  js.firstFPInstructionFound = false;
  js.isLastInstruction = false;
  js.blockStart = em_address;
  js.fifoBytesSinceCheck = 0;
  js.mustCheckFifo = false;
  js.curBlock = b;
  js.numLoadStoreInst = 0;
  js.numFloatingPointInst = 0;

  // TODO: Test if this or AlignCode16 make a difference from GetCodePtr
  b->normal_entry = common_x64_align_code4(&m_code.emit);

#if defined(_DEBUG) || defined(DEBUGFAST) || defined(NAN_CHECK)
  // should help logged stack-traces become more accurate
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.blockStart));
#endif

  // Start up the register allocators
  // They use the information in gpa/fpa to preload commonly used registers.
  gpr.Start();
  fpr.Start();

  const_prop_forget(&m_constant_propagation, 0xFFFFFFFF);

  js.downcountAmount = 0;
  js.skipInstructions = 0;
  js.carryFlag = JIT_CARRY_IN_PPC_STATE;
  js.constantGqrValid = 0;

  // Assume that GQR values don't change often at runtime. Many paired-heavy games use largely float
  // loads and stores, which are significantly faster when inlined (especially in MMU mode, where
  // this lets them use fastmem).
  if (!address_set_contains(&js.pairedQuantizeAddresses, js.blockStart))
  {
    // If there are GQRs used but not set, we'll treat those as constant and optimize them
    u8 gqr_static = ComputeStaticGQRs(code_block);
    if (gqr_static)
    {
      jit64_switch_to_far_code(this);
      const u8* target = common_x64_get_code_ptr(&m_code.emit);
      common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.blockStart));
      common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
      common_x64_abi_call_function_pc(&m_code.emit, (const void*)jiti_compile_exception_check,
                                      m_system->GetJitInterface(),
                                      static_cast<u32>(JITI_EXCEPTION_PAIRED_QUANTIZE));
      common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
      common_x64_jmp(&m_code.emit, routines->dispatcher_no_check, false);
      jit64_switch_to_near_code(this);

      // Insert a check that the GQRs are still the value we expect at
      // the start of the block in case our guess turns out wrong.
      for (u32 left = gqr_static; left != 0; left &= left - 1)
      {
        const int gqr = compat_ctz(left);
        u32 value = GQR(*m_ppc_state, gqr);
        js.constantGqr[gqr] = value;
        common_x64_cmp_or_test(&m_code.emit, 32, PPCSTATE_SPR(SPR_GQR0 + gqr),
                               common_x64_imm32(value));
        common_x64_j_cc_to(&m_code.emit, CC_NZ, target);
      }
      js.constantGqrValid = gqr_static;
    }
  }

  if (!address_set_contains(&js.noSpeculativeConstantsAddresses, js.blockStart))
  {
    IntializeSpeculativeConstants();
  }

  // Translate instructions
  for (u32 i = 0; i < code_block.num_instructions; i++)
  {
    ppc_code_op_t& op = m_code_buffer[i];

    js.compilerPC = op.address;
    js.op = &op;
    js.fpr_is_store_safe = op.fprIsStoreSafeBeforeInst;
    js.instructionsLeft = (code_block.num_instructions - 1) - i;
    const ppc_op_info_t* opinfo = op.opinfo;
    js.downcountAmount += opinfo->num_cycles;
    js.fastmemLoadStore = nullptr;
    js.fixupExceptionHandler = false;

    if (i == (code_block.num_instructions - 1))
    {
      js.isLastInstruction = true;
    }

    if (i != 0)
    {
      // Gather pipe writes using a non-immediate address are discovered by profiling.
      const u32 prev_address = m_code_buffer[i - 1].address;
      bool gatherPipeIntCheck = address_set_contains(&js.fifoWriteAddresses, prev_address);
      if (gatherPipeIntCheck)
        js.curBlock->learned_fifo = true;

      // Gather pipe writes using an immediate address are explicitly tracked.
      if (jo.optimizeGatherPipe &&
          (js.fifoBytesSinceCheck >= GATHER_PIPE_SIZE || js.mustCheckFifo))
      {
        js.fifoBytesSinceCheck = 0;
        js.mustCheckFifo = false;
        u32 registersInUse = CallerSavedRegistersInUse();
        common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);
        common_x64_abi_call_function_p(&m_code.emit, (const void*)gp_fifo_fast_check_gather_pipe,
                                       &m_system->GetGPFifo());
        common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);
        gatherPipeIntCheck = true;
      }

      // Gather pipe writes can generate an exception; add an exception check.
      // TODO: This doesn't really match hardware; the CP interrupt is
      // asynchronous.
      if (gatherPipeIntCheck)
      {
        common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions),
                        common_x64_imm32(EXCEPTION_EXTERNAL_INT));
        x64_fixup_branch_t extException = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);

        jit64_switch_to_far_code(this);
        common_x64_set_jump_target(&m_code.emit, extException);
        common_x64_test(&m_code.emit, 32, PPCSTATE(msr), common_x64_imm32(0x0008000));
        x64_fixup_branch_t noExtIntEnable = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
        common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                       common_x64_imm_ptr(&m_system->GetProcessorInterface().interrupt_cause));
        common_x64_test(
            &m_code.emit, 32, common_x64_mat_r(RSCRATCH),
            common_x64_imm32(PI_INT_CAUSE_CP | PI_INT_CAUSE_PE_TOKEN | PI_INT_CAUSE_PE_FINISH));
        x64_fixup_branch_t noCPInt = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

        {
          RCForkGuard gpr_guard = gpr.Fork();
          RCForkGuard fpr_guard = fpr.Fork();

          gpr.Flush();
          fpr.Flush();

          common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(op.address));
          WriteExternalExceptionExit();
        }
        jit64_switch_to_near_code(this);
        common_x64_set_jump_target(&m_code.emit, noCPInt);
        common_x64_set_jump_target(&m_code.emit, noExtIntEnable);
      }
    }

    if (HandleFunctionHooking(op.address))
      break;

    if (!op.skip)
    {
      if ((opinfo->flags & FL_USE_FPU) && !js.firstFPInstructionFound)
      {
        // This instruction uses FPU - needs to add FP exception bailout
        common_x64_test(&m_code.emit, 32, PPCSTATE(msr),
                        common_x64_imm32(1 << 13));  // Test FP enabled bit
        x64_fixup_branch_t b1 = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

        jit64_switch_to_far_code(this);
        common_x64_set_jump_target(&m_code.emit, b1);
        {
          RCForkGuard gpr_guard = gpr.Fork();
          RCForkGuard fpr_guard = fpr.Fork();

          gpr.Flush();
          fpr.Flush();

          // If a FPU exception occurs, the exception handler will read
          // from PC.  Update PC with the latest value in case that happens.
          common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(op.address));
          common_x64_or(&m_code.emit, 32, PPCSTATE(Exceptions),
                        common_x64_imm32(EXCEPTION_FPU_UNAVAILABLE));
          WriteExceptionExit();
        }
        jit64_switch_to_near_code(this);

        js.firstFPInstructionFound = true;
      }

      if (bJITRegisterCacheOff)
      {
        gpr.Flush();
        fpr.Flush();
        const_prop_forget(&m_constant_propagation, 0xFFFFFFFF);

        CompileInstruction(op);
      }
      else
      {
        const const_prop_result_t constant_propagation_result =
            const_prop_evaluate(&m_constant_propagation, op.inst, opinfo->flags);

        if (!constant_propagation_result.instruction_fully_executed)
        {
          if (!bJITRegisterCacheOff)
          {
            // If we have an input register that is going to be used again, load it pre-emptively,
            // even if the instruction doesn't strictly need it in a register, to avoid redundant
            // loads later. Of course, don't do this if we're already out of registers.
            // As a bit of a heuristic, make sure we have at least one register left over for the
            // output, which needs to be bound in the actual instruction compilation.
            // TODO: make this smarter in the case that we're actually register-starved, i.e.
            // prioritize the more important registers.
            gpr.PreloadRegisters(op.regsIn & (op.gprWillBeRead | op.gprWillBeWritten) &
                                 ~op.gprDiscardable);
            fpr.PreloadRegisters(op.fregsIn & op.fprInXmm & ~op.fprDiscardable);
          }

          CompileInstruction(op);
        }

        const_prop_apply(&m_constant_propagation, &constant_propagation_result);

        if (constant_propagation_result.gpr >= 0)
        {
          // Mark the GPR as dirty in the register cache
          gpr.SetImmediate32(constant_propagation_result.gpr,
                             constant_propagation_result.gpr_value);
        }

        if (constant_propagation_result.instruction_fully_executed)
        {
          if (constant_propagation_result.carry != FLAG_UNWRITTEN)
            FinalizeCarry(constant_propagation_result.carry == FLAG_SET);

          if (constant_propagation_result.overflow != FLAG_UNWRITTEN)
            GenerateConstantOverflow(constant_propagation_result.overflow == FLAG_SET);

          // FinalizeImmediateRC is called last, because it may trigger branch merging
          if (constant_propagation_result.compute_rc)
            FinalizeImmediateRC(constant_propagation_result.gpr_value);
        }
      }

      js.fpr_is_store_safe = op.fprIsStoreSafeAfterInst;

      if (jo.memcheck && (opinfo->flags & FL_LOADSTORE))
      {
        // If we have a fastmem loadstore, we can omit the exception check and let fastmem handle
        // it.
        x64_fixup_branch_t memException;
        ASSERT_MSG(DYNA_REC, !(js.fastmemLoadStore && js.fixupExceptionHandler),
                   "Fastmem loadstores shouldn't have exception handler fixups (PC=%x)!",
                   op.address);
        if (!js.fastmemLoadStore && !js.fixupExceptionHandler)
        {
          common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
          memException = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
        }

        jit64_switch_to_far_code(this);
        if (!js.fastmemLoadStore)
        {
          *exception_handlers_get(&m_exception_handler_at_loc, js.fastmemLoadStore) = nullptr;
          common_x64_set_jump_target(&m_code.emit,
                                     js.fixupExceptionHandler ? js.exceptionHandler : memException);
        }
        else
        {
          *exception_handlers_get(&m_exception_handler_at_loc, js.fastmemLoadStore) =
              m_code.emit.code;
        }

        RCForkGuard gpr_guard = gpr.Fork();
        RCForkGuard fpr_guard = fpr.Fork();

        gpr.Revert();
        fpr.Revert();
        gpr.Flush();
        fpr.Flush();

        common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(op.address));
        WriteExceptionExit();
        jit64_switch_to_near_code(this);
      }

      gpr.Commit();
      fpr.Commit();

      // If we have a register that will never be used again, discard or flush it.
      if (!bJITRegisterCacheOff)
      {
        gpr.Discard(op.gprDiscardable);
        fpr.Discard(op.fprDiscardable);
      }
      gpr.Flush(~(op.gprWillBeRead | op.gprWillBeWritten) & (op.regsIn | op.regsOut),
                RegCache::FlushMode::Full);
      fpr.Flush(~(op.fprWillBeRead | op.fprWillBeWritten) & (op.fregsIn | ppc_code_op_fregs_out(&op)),
                RegCache::FlushMode::Full);
      gpr.Flush(~op.gprWillBeWritten & op.regsOut, RegCache::FlushMode::Undirty);
      fpr.Flush(~op.fprWillBeWritten & ppc_code_op_fregs_out(&op), RegCache::FlushMode::Undirty);

      if (opinfo->flags & FL_LOADSTORE)
        ++js.numLoadStoreInst;

      if (opinfo->flags & FL_USE_FPU)
        ++js.numFloatingPointInst;
    }

#if defined(_DEBUG) || defined(DEBUGFAST)
    if (!gpr.SanityCheck() || !fpr.SanityCheck())
    {
      NOTICE_LOG(DYNA_REC, "Unflushed register: %08x at %08x", op.inst.hex, em_address);
    }
#endif
    i += js.skipInstructions;
    js.skipInstructions = 0;
  }

  if (code_block.broken)
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(nextPC);
  }

  // When linking to an entry point immediately following it in memory, a JIT block's furthest
  // exit can, as a micro-optimization, overwrite the JMP instruction with a multibyte NOP.
  // See: 'JitBlockCache::WriteLinkBlock'
  // In order to do this in a non-sketchy way, a JIT block must own the alignment padding bytes.
  common_x64_align_code4(
      &m_code.emit);  // TODO: Test if this or AlignCode16 make a difference from GetCodePtr

  if (m_code.emit.write_failed || m_far_code.emit.write_failed)
  {
    if (m_code.emit.write_failed)
      WARN_LOG(DYNA_REC, "JIT ran out of space in near code region during code generation.");
    if (m_far_code.emit.write_failed)
      WARN_LOG(DYNA_REC, "JIT ran out of space in far code region during code generation.");

    return false;
  }

  return true;
}

u8 Jit64::ComputeStaticGQRs(const ppc_code_block_t& cb) const
{
  return cb.gqr_used & ~cb.gqr_modified;
}

u32 Jit64::CallerSavedRegistersInUse(u32 additional_registers) const
{
  u32 in_use = gpr.RegistersInUse() | (fpr.RegistersInUse() << 16) | additional_registers;
  return in_use & ABI_ALL_CALLER_SAVED;
}

void Jit64::EnableBlockLink()
{
  jo.enableBlocklink = true;
  if (g_core_config.jit_no_block_linking)
    jo.enableBlocklink = false;
}

void Jit64::EnableOptimization()
{
  analyzer.options |= PPC_ANALYST_CONDITIONAL_CONTINUE;
  analyzer.options |= PPC_ANALYST_BRANCH_MERGE;
  analyzer.options |= PPC_ANALYST_CROR_MERGE;
  analyzer.options |= PPC_ANALYST_CARRY_MERGE;
  analyzer.options |= PPC_ANALYST_BRANCH_FOLLOW;
}

void Jit64::IntializeSpeculativeConstants()
{
  // If the block depends on an input register which looks like a gather pipe or MMIO related
  // constant, guess that it is actually a constant input, and specialize the block based on this
  // assumption. This happens when there are branches in code writing to the gather pipe, but only
  // the first block loads the constant.
  // Insert a check at the start of the block to verify that the value is actually constant.
  // This can save a lot of backpatching and optimize gather pipe writes in more places.
  const u8* target = nullptr;
  for (u32 left = code_block.gpr_inputs; left != 0; left &= left - 1)
  {
    const u32 i = compat_ctz(left);
    u32 compileTimeValue = m_ppc_state->gpr[i];
    if (mmu_is_optimizable_gather_pipe_write(m_mmu, compileTimeValue) ||
        mmu_is_optimizable_gather_pipe_write(m_mmu, compileTimeValue - 0x8000) ||
        compileTimeValue == 0xCC000000)
    {
      if (!target)
      {
        jit64_switch_to_far_code(this);
        target = common_x64_get_code_ptr(&m_code.emit);
        common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.blockStart));
        common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
        common_x64_abi_call_function_pc(&m_code.emit, (const void*)jiti_compile_exception_check,
                                        m_system->GetJitInterface(),
                                        static_cast<u32>(JITI_EXCEPTION_SPECULATIVE_CONSTANTS));
        common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
        common_x64_jmp(&m_code.emit, routines->dispatcher_no_check, false);
        jit64_switch_to_near_code(this);
      }
      common_x64_cmp(&m_code.emit, 32, PPCSTATE_GPR(i), common_x64_imm32(compileTimeValue));
      common_x64_j_cc_to(&m_code.emit, CC_NZ, target);
      gpr.SetImmediate32(i, compileTimeValue, false);
    }
  }
}

bool Jit64::HandleFunctionHooking(u32 address)
{
  u32 hook_index;
  const enum hle_hook_type type =
      hle_try_replace_function(m_ppc_symbol_db, address, PPC_CORE_MODE_JIT, &hook_index);
  if (type == HLE_HOOK_NONE)
    return false;

  HLEFunction(hook_index);

  if (type != HLE_HOOK_REPLACE)
    return false;

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
  js.downcountAmount += code_block.num_cycles;
  WriteExitDestInRSCRATCH();
  return true;
}

/* ---- For JitBase.h */

jit_base_t* jit64_create(core_system_t* system)
{
  return new Jit64(*system);
}

void jit64_destroy(jit_base_t* jit)
{
  delete static_cast<Jit64*>(jit);
}

void jit64_init(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->Init();
}

void jit64_shutdown(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->Shutdown();
}

void jit64_clear_cache(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->ClearCache();
}

void jit64_run(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->Run();
}

void jit64_single_step(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->SingleStep();
}

void jit64_compile(jit_base_t* jit, u32 em_address)
{
  static_cast<Jit64*>(jit)->Jit(em_address);
}

bool jit64_handle_fault(jit_base_t* jit, uintptr_t access_address, void* context)
{
  return static_cast<Jit64*>(jit)->HandleFault(access_address, static_cast<SContext*>(context));
}

void jit64_restore_fastmem_accesses(jit_base_t* jit)
{
  static_cast<Jit64*>(jit)->RestoreFastmemAccesses();
}
