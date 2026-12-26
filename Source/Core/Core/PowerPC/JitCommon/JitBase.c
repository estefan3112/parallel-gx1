/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/JitBase.h"

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/MemTools.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"

/* The BLR optimization runs the guest's calls and returns as the host's own, so guest code that
 * calls without returning leaves its frames on the host's stack. What bounds them:
 * - The end of every timing slice, which every exit checks for, drops the frames when more than
 *   JIT_BLR_STACK_BUDGET of them are left. A frame is 16 bytes and its call costs a cycle at least,
 *   so a slice of 20000 cycles leaves 320 KiB at most, times the overclock: 2.5 MiB at the 8x that
 *   the clock option and a patch's field rate can reach. The CPU thread's own stack
 *   (CPU_THREAD_STACK_SIZE, Core.c) holds that, and its calls check nothing.
 * - On the frontend's thread (single core), whose stack is not the core's to size, each call checks
 *   the budget first, and past it drops the frames and goes through the dispatcher.
 * A return whose frame was dropped finds no match, and goes through the dispatcher too. */

/* A JIT option and the config setting it is read from */
static const struct
{
   size_t option;
   config_bool_t *setting;
} s_settings[] = {
   {offsetof(jit_base_t, bJITOff), &MAIN_DEBUG_JIT_OFF},
   {offsetof(jit_base_t, bJITLoadStoreOff), &MAIN_DEBUG_JIT_LOAD_STORE_OFF},
   {offsetof(jit_base_t, bJITLoadStorelXzOff), &MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF},
   {offsetof(jit_base_t, bJITLoadStorelwzOff), &MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF},
   {offsetof(jit_base_t, bJITLoadStorelbzxOff), &MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF},
   {offsetof(jit_base_t, bJITLoadStoreFloatingOff), &MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF},
   {offsetof(jit_base_t, bJITLoadStorePairedOff), &MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF},
   {offsetof(jit_base_t, bJITFloatingPointOff), &MAIN_DEBUG_JIT_FLOATING_POINT_OFF},
   {offsetof(jit_base_t, bJITIntegerOff), &MAIN_DEBUG_JIT_INTEGER_OFF},
   {offsetof(jit_base_t, bJITPairedOff), &MAIN_DEBUG_JIT_PAIRED_OFF},
   {offsetof(jit_base_t, bJITSystemRegistersOff), &MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF},
   {offsetof(jit_base_t, bJITBranchOff), &MAIN_DEBUG_JIT_BRANCH_OFF},
   {offsetof(jit_base_t, bJITRegisterCacheOff), &MAIN_DEBUG_JIT_REGISTER_CACHE_OFF},
   {offsetof(jit_base_t, m_enable_branch_following), &MAIN_JIT_FOLLOW_BRANCH},
   {offsetof(jit_base_t, m_enable_float_exceptions), &MAIN_FLOAT_EXCEPTIONS},
   {offsetof(jit_base_t, m_enable_div_by_zero_exceptions), &MAIN_DIVIDE_BY_ZERO_EXCEPTIONS},
   {offsetof(jit_base_t, m_low_dcbz_hack), &MAIN_LOW_DCBZ_HACK},
   {offsetof(jit_base_t, m_fprf), &MAIN_FPRF},
   {offsetof(jit_base_t, m_accurate_nans), &MAIN_ACCURATE_NANS},
   {offsetof(jit_base_t, m_accurate_fmadds), &MAIN_ACCURATE_FMADDS},
   {offsetof(jit_base_t, m_fastmem_enabled), &MAIN_FASTMEM},
   {offsetof(jit_base_t, m_page_table_fastmem_enabled), &MAIN_PAGE_TABLE_FASTMEM},
   {offsetof(jit_base_t, m_accurate_cpu_cache_enabled), &MAIN_ACCURATE_CPU_CACHE}
};

static INLINE bool *get_option(jit_base_t *jit, size_t i)
{
   return (bool*)((u8*)jit + s_settings[i].option);
}

/* A setting that the code was made with changed: it is made again */
static void config_changed(void *user)
{
   jit_base_t *jit = (jit_base_t*)user;
   size_t i;
   for (i = 0; i < ARRAY_SIZE(s_settings); i++)
   {
      if (*get_option(jit, i) != config_get_bool(s_settings[i].setting))
      {
         cpu_core_clear_cache(&jit->core);
         return;
      }
   }
}

void jit_base_construct(jit_base_t *jit, core_system_t *system, enum cpu_core_kind kind)
{
   power_pc_t *ppc = core_system_ppc(system);
   memset(jit, 0, sizeof(*jit));
   jit->core.kind          = (u8)kind;
   jit->m_system           = system;
   jit->m_ppc_state        = &ppc->ppc_state;
   jit->m_mmu              = core_system_mmu(system);
   jit->m_ppc_symbol_db    = &ppc->symbol_db;
   jit->m_no_space_address = 0xffffffff;
   jit->m_code_buffer      =
      (ppc_code_op_t*)calloc(JIT_CODE_BUFFER_SIZE, sizeof(*jit->m_code_buffer));
   if (!jit->m_code_buffer)
      abort();
   address_set_init(&jit->js.fifoWriteAddresses, 1024);
   address_set_init(&jit->js.pairedQuantizeAddresses, 1024);
   address_set_init(&jit->js.noSpeculativeConstantsAddresses, 1024);
   jit_blocks_construct(&jit->blocks, jit);
   jit->m_registered_config_callback_id = cpu_config_add_callback(config_changed, jit);
}

void jit_base_destroy(jit_base_t *jit)
{
   cpu_config_remove_callback(jit->m_registered_config_callback_id);
   jit_blocks_destroy(&jit->blocks);
   free(jit->m_code_buffer);
   address_set_free(&jit->js.fifoWriteAddresses);
   address_set_free(&jit->js.pairedQuantizeAddresses);
   address_set_free(&jit->js.noSpeculativeConstantsAddresses);
}

void jit_base_refresh_config(jit_base_t *jit)
{
   const bool wanted_page_table_mappings = jit_base_wants_page_table_mappings(jit);
   size_t i;

   for (i = 0; i < ARRAY_SIZE(s_settings); i++)
      *get_option(jit, i) = config_get_bool(s_settings[i].setting);

   if (jit->m_accurate_cpu_cache_enabled)
   {
      jit->m_fastmem_enabled = false;
      /* This hack is unneeded if the data cache is being emulated. */
      jit->m_low_dcbz_hack = false;
   }

   jit->analyzer.enable_branch_following       = jit->m_enable_branch_following;
   jit->analyzer.enable_float_exceptions       = jit->m_enable_float_exceptions;
   jit->analyzer.enable_div_by_zero_exceptions = jit->m_enable_div_by_zero_exceptions;

   jit->jo.fastmem                = jit->m_fastmem_enabled && jit->jo.fastmem_arena
      && emm_is_exception_handler_supported();
   jit->jo.memcheck               = core_system_is_mmu_enabled(jit->m_system)
      || core_system_is_pause_on_panic(jit->m_system);
   jit->jo.fp_exceptions          = jit->m_enable_float_exceptions;
   jit->jo.div_by_zero_exceptions = jit->m_enable_div_by_zero_exceptions;

   /* Mustn't call this if we're still initializing - it'll cause a crash */
   if (     wanted_page_table_mappings != jit_base_wants_page_table_mappings(jit)
         && core_is_running(jit->m_system))
      mmu_page_table_updated(jit->m_mmu);
}

void jit_base_init_fastmem_arena(jit_base_t *jit)
{
   jit->jo.fastmem_arena = config_get_bool(&MAIN_FASTMEM_ARENA)
      && mem_init_fastmem_arena(core_system_memory(jit->m_system));
}

void jit_base_init_blr_optimization(jit_base_t *jit)
{
   jit->m_enable_blr_optimization = jit->jo.enableBlocklink;
   jit->m_check_blr_stack         = !core_system_is_dual_core(jit->m_system);
}

bool jit_base_can_merge_next_instructions(const jit_base_t *jit, int count)
{
   return !cpu_is_stepping(core_system_cpu(jit->m_system)) && jit->js.instructionsLeft >= count;
}

bool jit_base_should_handle_fp_exception(const jit_base_t *jit, const ppc_code_op_t *op)
{
   if (jit->jo.fp_exceptions)
      return (op->opinfo->flags & FL_FLOAT_EXCEPTION) != 0;
   return jit->jo.div_by_zero_exceptions && (op->opinfo->flags & FL_FLOAT_DIV) != 0;
}

void jit_base_interpret_block(jit_base_t *jit, u32 em_address)
{
   int cycles;
   if (em_address != jit->m_no_space_address)
   {
      jit->m_no_space_address = em_address;
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "No code space for the block at %08x, interpreting it", (unsigned)em_address);
   }
   /* first, as what it runs may change the downcount */
   cycles = interp_run_block(core_system_interpreter(jit->m_system));
   jit->m_ppc_state->downcount -= cycles;
   jiti_update_membase(core_system_jit_interface(jit->m_system));
}

const u8 *jit_base_dispatch(jit_base_t *jit)
{
   return jit_blocks_dispatch(&jit->blocks);
}

void jit_base_compile(jit_base_t *jit, u32 em_address)
{
   switch (jit->core.kind)
   {
      case CPU_CORE_CACHED_INTERPRETER:
         cached_interp_compile(jit, em_address);
         break;
#ifdef _M_X86_64
      case CPU_CORE_JIT64:
         jit64_compile(jit, em_address);
         break;
#endif
#ifdef _M_ARM_64
      case CPU_CORE_JITARM64:
         jit_arm64_compile(jit, em_address);
         break;
#endif
   }
}
