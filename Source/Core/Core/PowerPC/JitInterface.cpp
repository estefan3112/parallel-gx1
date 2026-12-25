// Copyright 2013 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitInterface.h"

#include <string>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"

#include "Core/Core.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/CachedInterpreter/CachedInterpreter.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"

#ifdef _M_X86_64
#include "Core/PowerPC/Jit64/Jit.h"
#endif

#ifdef _M_ARM_64
#include "Core/PowerPC/JitArm64/Jit.h"
#endif

static void jiti_destroy_jit(jit_interface_t* jiti);

void jiti_construct(jit_interface_t* jiti, Core::System* system)
{
  jiti->jit = nullptr;
  jiti->system = system;
}

void jiti_destroy(jit_interface_t* jiti)
{
  jiti_destroy_jit(jiti);
}

void jiti_do_state(jit_interface_t* jiti, pointer_wrap_t* p)
{
  /* A loaded state may hold other code: the blocks are suspended, not thrown away, and each is
   * taken back where a fetch of its code gives what it was made from, the fetches made as a
   * compile would make them. What runs after a load is then what a cleared cache would have
   * compiled from the state, and nothing of what was compiled before it shows. A frontend that
   * runs ahead or rolls back loads a state a frame old every frame, and nearly all of the
   * code is the same. */
  if (jiti->jit && pointer_wrap_is_read(p))
    jiti->jit->GetBlockCache()->SuspendAll(true);
}

cpu_core_t* jiti_init_core(jit_interface_t* jiti, enum cpu_core_kind core)
{
  jiti_destroy_jit(jiti);
  switch (core)
  {
#ifdef _M_X86_64
  case CPU_CORE_JIT64:
    jiti->jit = new Jit64(*jiti->system);
    break;
#endif
#ifdef _M_ARM_64
  case CPU_CORE_JITARM64:
    jiti->jit = new JitArm64(*jiti->system);
    break;
#endif
  case CPU_CORE_CACHED_INTERPRETER:
    jiti->jit = new CachedInterpreter(*jiti->system);
    break;

  default:
    // Under this case the caller overrides the CPU core to the default and logs that
    // it performed the override.
    jiti_destroy_jit(jiti);
    return nullptr;
  }
  cpu_core_init(jiti->jit);
  return jiti->jit;
}

cpu_core_t* jiti_core(const jit_interface_t* jiti)
{
  return jiti->jit;
}

/* Destroyed as the JIT it is */
static void jiti_destroy_jit(jit_interface_t* jiti)
{
  switch (jiti->jit ? jiti->jit->kind : CPU_CORE_INTERPRETER)
  {
#ifdef _M_X86_64
  case CPU_CORE_JIT64:
    delete static_cast<Jit64*>(jiti->jit);
    break;
#endif
#ifdef _M_ARM_64
  case CPU_CORE_JITARM64:
    delete static_cast<JitArm64*>(jiti->jit);
    break;
#endif
  case CPU_CORE_CACHED_INTERPRETER:
    delete static_cast<CachedInterpreter*>(jiti->jit);
    break;
  default:
    break;
  }
  jiti->jit = nullptr;
}

#ifndef _ARCH_32
bool jiti_wants_page_table_mappings(const jit_interface_t* jiti)
{
  if (!jiti->jit)
    return false;

  return jiti->jit->WantsPageTableMappings();
}
#endif

void jiti_update_membase(jit_interface_t* jiti)
{
  if (!jiti->jit)
    return;

  auto& ppc_state = jiti->system->GetPPCState();
  auto& memory = jiti->system->GetMemory();
#ifdef _M_ARM_64
  // JitArm64 is currently using the no fastmem arena code path even when only fastmem is off.
  const bool fastmem_arena = jiti->jit->jo.fastmem;
#else
  const bool fastmem_arena = jiti->jit->jo.fastmem_arena;
#endif
  if (ppc_state.msr.DR)
  {
    ppc_state.mem_ptr = fastmem_arena ? memory.logical_base : memory.logical_page_mappings_base;
  }
  else
  {
    ppc_state.mem_ptr = fastmem_arena ? memory.physical_base : memory.physical_page_mappings_base;
  }
}

bool jiti_handle_fault(jit_interface_t* jiti, uintptr_t access_address, SContext* ctx)
{
  // Prevent nullptr dereference on a crash with no JIT present
  if (!jiti->jit)
  {
    return false;
  }

  return jiti->jit->HandleFault(access_address, ctx);
}

void jiti_restore_fastmem_accesses(jit_interface_t* jiti)
{
  if (jiti->jit)
    jiti->jit->RestoreFastmemAccesses();
}

void jiti_clear_cache(jit_interface_t* jiti)
{
  if (jiti->jit)
    cpu_core_clear_cache(jiti->jit);
}

void jiti_clear_safe(jit_interface_t* jiti)
{
  if (jiti->jit)
    jiti->jit->GetBlockCache()->Clear();
}

void jiti_suspend_all(jit_interface_t* jiti)
{
  /* As on a loaded state: each block is taken back where the fetches of its code give what it
   * was made from, made as a compile would make them. The game is the one that ran before, so
   * what profiling found of its code stays, and a compile makes what it made before the
   * flush. A game can flush its instruction cache frame after frame, with the code the same
   * each time. */
  if (jiti->jit)
    jiti->jit->GetBlockCache()->SuspendAll(false);
}

void jiti_invalidate_icache(jit_interface_t* jiti, u32 address, u32 size, bool forced)
{
  if (jiti->jit)
    jiti->jit->GetBlockCache()->InvalidateICache(address, size, forced);
}

void jiti_invalidate_icache_line(jit_interface_t* jiti, u32 address)
{
  if (jiti->jit)
    jiti->jit->GetBlockCache()->InvalidateICacheLine(address);
}

void jiti_invalidate_icache_lines(jit_interface_t* jiti, u32 address, u32 count)
{
  // This corresponds to a PPC code loop that:
  // - calls some form of dcb* instruction on 'address'
  // - increments 'address' by the size of a cache line (0x20 bytes)
  // - decrements 'count' by 1
  // - jumps back to the dcb* instruction if 'count' != 0
  // with an extra optimization for the case of a single cache line invalidation
  if (count == 1)
    jiti_invalidate_icache_line(jiti, address);
  else if (count == 0 || count >= static_cast<u32>(0x1'0000'0000 / 32))
    jiti_invalidate_icache(jiti, address & ~0x1f, 0xffffffff, false);
  else
    jiti_invalidate_icache(jiti, address & ~0x1f, 32 * count, false);
}

void jiti_compile_exception_check(jit_interface_t* jiti, enum jiti_exception_type type)
{
  if (!jiti->jit)
    return;

  address_set_t* exception_addresses = nullptr;

  switch (type)
  {
  case JITI_EXCEPTION_FIFO_WRITE:
    exception_addresses = &jiti->jit->js.fifoWriteAddresses;
    break;
  case JITI_EXCEPTION_PAIRED_QUANTIZE:
    exception_addresses = &jiti->jit->js.pairedQuantizeAddresses;
    break;
  case JITI_EXCEPTION_SPECULATIVE_CONSTANTS:
    exception_addresses = &jiti->jit->js.noSpeculativeConstantsAddresses;
    break;
  }

  auto& ppc_state = jiti->system->GetPPCState();
  if (ppc_state.pc != 0 && !address_set_contains(exception_addresses, ppc_state.pc))
  {
    if (type == JITI_EXCEPTION_FIFO_WRITE)
    {
      ASSERT(core_is_cpu_thread());

      // Check in case the code has been replaced since: do we need to do this?
      const OpType optype =
          PPCTables::GetOpInfo(UGeckoInstruction{mmu_host_read_u32(ppc_state.pc)}, ppc_state.pc)
              ->type;
      if (optype != OpType::Store && optype != OpType::StoreFP && optype != OpType::StorePS)
        return;
    }
    address_set_insert(exception_addresses, ppc_state.pc);

    // Invalidate the JIT block so that it gets recompiled with the external exception check
    // included.
    jiti->jit->GetBlockCache()->InvalidateICache(ppc_state.pc, 4, true);
  }
}

void jiti_shutdown(jit_interface_t* jiti)
{
  if (jiti->jit)
  {
    cpu_core_shutdown(jiti->jit);
    jiti_destroy_jit(jiti);
  }
}
