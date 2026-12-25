/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitInterface.h"

#include "Common/PointerWrap.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"

void jiti_construct(jit_interface_t *jiti, core_system_t *system)
{
   jiti->jit    = NULL;
   jiti->system = system;
}

void jiti_destroy(jit_interface_t *jiti)
{
   jit_base_t *jit = jiti->jit;
   jiti->jit       = NULL;
   switch (jit ? jit->core.kind : CPU_CORE_INTERPRETER)
   {
#ifdef _M_X86_64
      case CPU_CORE_JIT64:
         jit64_destroy(jit);
         break;
#endif
#ifdef _M_ARM_64
      case CPU_CORE_JITARM64:
         jit_arm64_destroy(jit);
         break;
#endif
      case CPU_CORE_CACHED_INTERPRETER:
         cached_interp_destroy(jit);
         break;
   }
}

void jiti_do_state(jit_interface_t *jiti, pointer_wrap_t *p)
{
   /* A loaded state may hold other code: the blocks are suspended, not thrown away, and each is
    * taken back where a fetch of its code gives what it was made from, the fetches made as a
    * compile would make them. What runs after a load is then what a cleared cache would have
    * compiled from the state, and nothing of what was compiled before it shows. A frontend that
    * runs ahead or rolls back loads a state a frame old every frame, and nearly all of the
    * code is the same. */
   if (jiti->jit && pointer_wrap_is_read(p))
      jit_blocks_suspend_all(&jiti->jit->blocks, true);
}

cpu_core_t *jiti_init_core(jit_interface_t *jiti, enum cpu_core_kind core)
{
   jiti_destroy(jiti);
   switch (core)
   {
#ifdef _M_X86_64
      case CPU_CORE_JIT64:
         jiti->jit = jit64_create(jiti->system);
         break;
#endif
#ifdef _M_ARM_64
      case CPU_CORE_JITARM64:
         jiti->jit = jit_arm64_create(jiti->system);
         break;
#endif
      case CPU_CORE_CACHED_INTERPRETER:
         jiti->jit = cached_interp_create(jiti->system);
         break;
      default:
         /* Under this case the caller overrides the CPU core to the default and logs that
          * it performed the override. */
         return NULL;
   }
   cpu_core_init(&jiti->jit->core);
   return &jiti->jit->core;
}

cpu_core_t *jiti_core(const jit_interface_t *jiti)
{
   return jiti->jit ? &jiti->jit->core : NULL;
}

bool jiti_wants_page_table_mappings(const jit_interface_t *jiti)
{
#ifdef _ARCH_32
   (void)jiti;
   return false;
#else
   return jiti->jit && jit_base_wants_page_table_mappings(jiti->jit);
#endif
}

void jiti_update_membase(jit_interface_t *jiti)
{
   memory_manager_t *memory;
   ppc_state_t *state;
   bool fastmem_arena;
   if (!jiti->jit)
      return;

   memory = core_system_memory(jiti->system);
   state  = jiti->jit->m_ppc_state;
#ifdef _M_ARM_64
   /* JitArm64 is currently using the no fastmem arena code path even when only fastmem is off. */
   fastmem_arena = jiti->jit->jo.fastmem;
#else
   fastmem_arena = jiti->jit->jo.fastmem_arena;
#endif
   if (state->msr.DR)
      state->mem_ptr = fastmem_arena ? memory->logical_base
         : (u8*)memory->logical_page_mappings_base;
   else
      state->mem_ptr = fastmem_arena ? memory->physical_base
         : (u8*)memory->physical_page_mappings_base;
}

bool jiti_handle_fault(jit_interface_t *jiti, uintptr_t access_address, void *context)
{
   /* No JIT to have faulted, on a crash without one */
   switch (jiti->jit ? jiti->jit->core.kind : CPU_CORE_INTERPRETER)
   {
#ifdef _M_X86_64
      case CPU_CORE_JIT64:
         return jit64_handle_fault(jiti->jit, access_address, context);
#endif
#ifdef _M_ARM_64
      case CPU_CORE_JITARM64:
         return jit_arm64_handle_fault(jiti->jit, access_address, context);
#endif
   }
   return false;
}

void jiti_restore_fastmem_accesses(jit_interface_t *jiti)
{
#ifdef _M_X86_64
   if (jiti->jit && jiti->jit->core.kind == CPU_CORE_JIT64)
      jit64_restore_fastmem_accesses(jiti->jit);
#else
   (void)jiti;
#endif
}

void jiti_clear_cache(jit_interface_t *jiti)
{
   if (jiti->jit)
      cpu_core_clear_cache(&jiti->jit->core);
}

void jiti_clear_safe(jit_interface_t *jiti)
{
   if (jiti->jit)
      jit_blocks_clear(&jiti->jit->blocks);
}

void jiti_suspend_all(jit_interface_t *jiti)
{
   /* As on a loaded state: each block is taken back where the fetches of its code give what it
    * was made from, made as a compile would make them. The game is the one that ran before, so
    * what profiling found of its code stays, and a compile makes what it made before the
    * flush. A game can flush its instruction cache frame after frame, with the code the same
    * each time. */
   if (jiti->jit)
      jit_blocks_suspend_all(&jiti->jit->blocks, false);
}

void jiti_invalidate_icache(jit_interface_t *jiti, u32 address, u32 size, bool forced)
{
   if (jiti->jit)
      jit_blocks_invalidate_icache(&jiti->jit->blocks, address, size, forced);
}

void jiti_invalidate_icache_line(jit_interface_t *jiti, u32 address)
{
   if (jiti->jit)
      jit_blocks_invalidate_icache_line(&jiti->jit->blocks, address);
}

void jiti_invalidate_icache_lines(jit_interface_t *jiti, u32 address, u32 count)
{
   /* This corresponds to a PPC code loop that:
    * - calls some form of dcb* instruction on 'address'
    * - increments 'address' by the size of a cache line (0x20 bytes)
    * - decrements 'count' by 1
    * - jumps back to the dcb* instruction if 'count' != 0
    * with an extra optimization for the case of a single cache line invalidation */
   if (count == 1)
      jiti_invalidate_icache_line(jiti, address);
   else if (count == 0 || count >= 0x08000000)
      jiti_invalidate_icache(jiti, address & ~0x1fu, 0xffffffff, false);
   else
      jiti_invalidate_icache(jiti, address & ~0x1fu, 32 * count, false);
}

void jiti_compile_exception_check(jit_interface_t *jiti, enum jiti_exception_type type)
{
   address_set_t *addresses;
   jit_base_t *jit = jiti->jit;
   u32 pc;
   if (!jit)
      return;

   switch (type)
   {
      case JITI_EXCEPTION_FIFO_WRITE:
         addresses = &jit->js.fifoWriteAddresses;
         break;
      case JITI_EXCEPTION_PAIRED_QUANTIZE:
         addresses = &jit->js.pairedQuantizeAddresses;
         break;
      default:
         addresses = &jit->js.noSpeculativeConstantsAddresses;
         break;
   }

   pc = jit->m_ppc_state->pc;
   if (pc == 0 || address_set_contains(addresses, pc))
      return;

   if (type == JITI_EXCEPTION_FIFO_WRITE)
   {
      /* Check in case the code has been replaced since: do we need to do this? */
      enum ppc_op_type optype;
      UGeckoInstruction inst;
      inst.hex = mmu_host_read_u32(pc);
      optype   = ppc_get_op_info(inst)->type;
      if (optype != PPC_OP_STORE && optype != PPC_OP_STORE_FP && optype != PPC_OP_STORE_PS)
         return;
   }
   address_set_insert(addresses, pc);

   /* Invalidate the JIT block so that it gets recompiled with the external exception check
    * included. */
   jit_blocks_invalidate_icache(&jit->blocks, pc, 4, true);
}

void jiti_shutdown(jit_interface_t *jiti)
{
   if (jiti->jit)
   {
      cpu_core_shutdown(&jiti->jit->core);
      jiti_destroy(jiti);
   }
}
