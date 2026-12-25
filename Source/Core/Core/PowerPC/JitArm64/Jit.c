/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/MachineContext.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"

#ifdef __SWITCH__
/* All of it is taken from the heap at once there */
#define CODE_SIZE_UNIT ((size_t)1024 * 1024 * 16)
#else
#define CODE_SIZE_UNIT ((size_t)1024 * 1024 * 64)
#endif
#define NEAR_CODE_SIZE CODE_SIZE_UNIT
/* We use a bigger farcode size for JitArm64 than Jit64, because JitArm64 always emits farcode
 * for the slow path of each loadstore instruction. Jit64 postpones emitting farcode until the
 * farcode actually is needed, saving it from having to emit farcode for most instructions.
 * TODO: Perhaps implement something similar to Jit64. But using more RAM isn't much of a problem.
 * */
#define FAR_CODE_SIZE CODE_SIZE_UNIT
#define TOTAL_CODE_SIZE (NEAR_CODE_SIZE * 2 + FAR_CODE_SIZE * 2)

/* Free ranges each region has room for from the start, and fastmem accesses */
#define FREE_RANGES_RESERVED 4096
#define FASTMEM_SITES_EXPECTED 131072
/* The longest fast path, in instructions */
#define MAX_FAST_ACCESS_LENGTH 8

/* What the code relies on of the PPC state and of the MSR */
#define LAYOUT_CHECK(name, condition) typedef char layout_check_##name[(condition) ? 1 : -1]
LAYOUT_CHECK(gather_pipe_in_reach, PPCSTATE_OFF(gather_pipe_ptr) <= 504);
LAYOUT_CHECK(
      gather_pipe_pair, PPCSTATE_OFF(gather_pipe_ptr) + 8 == PPCSTATE_OFF(gather_pipe_base_ptr));
LAYOUT_CHECK(pc_in_reach, PPCSTATE_OFF(pc) <= 252);
LAYOUT_CHECK(pc_pair, PPCSTATE_OFF(pc) + 4 == PPCSTATE_OFF(npc));
LAYOUT_CHECK(update_pending_in_reach, PPCSTATE_OFF(pagetable_update_pending) < 0x1000);
LAYOUT_CHECK(msr_dr, MSR_DR_SHIFT == 4 && FEATURE_FLAG_MSR_DR == 1 << 0);
LAYOUT_CHECK(msr_ir, MSR_IR_SHIFT == 5 && FEATURE_FLAG_MSR_IR == 1 << 1);

void jit_arm64_report(const char *what, u32 value, const char *file, int line)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, file, line,
             "JitArm64: %s (%08x)\n\nIgnore and continue?", what, (unsigned)value))
      Crash();
}

jit_base_t *jit_arm64_create(core_system_t *system)
{
   jit_arm64_t *jit = (jit_arm64_t *)calloc(1, sizeof(*jit));
   if (!jit)
      return NULL;
   jit_base_construct(&jit->base, system, CPU_CORE_JITARM64);
   jit->base.routines = &jit->routines;
   jit->base.code_emitter = &jit->code.emit;
   arm64_rc_init(&jit->gpr, jit, false);
   arm64_rc_init(&jit->fpr, jit, true);
   jit_arm64_tables_init();
   return &jit->base;
}

void jit_arm64_destroy(jit_base_t *base)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   u32 i;
   for (i = 0; i < 2; i++)
   {
      free_range_set_free(&jit->regions[i].free_near);
      free_range_set_free(&jit->regions[i].free_far);
   }
   arm64_fastmem_sites_free(&jit->fastmem_sites);
   jit_base_destroy(base);
   free(jit);
}

/* Everything as nothing had been compiled, and the routines generated again */
static void generate_asm_and_reset_free_memory_ranges(jit_arm64_t *jit)
{
   arm64_code_region_t *regions = jit->regions;
   const u8 *near_start;
   const u8 *far_start;
   size_t routines_near_size, routines_far_size;

   common_arm64_block_set_code_ptr(
         &jit->code, regions[1].near_code.emit.code, regions[1].near_code.emit.code_end, false);
   common_arm64_block_set_code_ptr(
         &jit->far_code, regions[1].far_code.emit.code, regions[1].far_code.emit.code_end, false);
   near_start = common_arm64_get_code_ptr(&jit->code.emit);
   far_start = common_arm64_get_code_ptr(&jit->far_code.emit);

   jit_arm64_generate_asm(jit);

   routines_near_size = common_arm64_get_code_ptr(&jit->code.emit) - near_start;
   routines_far_size = common_arm64_get_code_ptr(&jit->far_code.emit) - far_start;

   /* Set the near and far code regions as unused, but for the routines, and for as much of the
    * first far code: its other end has to reach them */
   free_range_set_clear(&regions[0].free_far);
   free_range_set_insert(&regions[0].free_far, regions[0].far_code.emit.code + routines_near_size,
         regions[0].far_code.emit.code_end);
   free_range_set_clear(&regions[0].free_near);
   free_range_set_insert(
         &regions[0].free_near, regions[0].near_code.emit.code, regions[0].near_code.emit.code_end);
   free_range_set_clear(&regions[1].free_near);
   free_range_set_insert(&regions[1].free_near, regions[1].near_code.emit.code + routines_near_size,
         regions[1].near_code.emit.code_end);
   free_range_set_clear(&regions[1].free_far);
   free_range_set_insert(&regions[1].free_far, regions[1].far_code.emit.code + routines_far_size,
         regions[1].far_code.emit.code_end);
}

void jit_arm64_init(jit_base_t *base)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   arm64_code_region_t *regions = jit->regions;
   u32 i;

   jit_base_init_fastmem_arena(base);

   /* room from the start, not found by growing in play */
   for (i = 0; i < 2; i++)
   {
      free_range_set_reserve(&regions[i].free_near, FREE_RANGES_RESERVED);
      free_range_set_reserve(&regions[i].free_far, FREE_RANGES_RESERVED);
   }
   if (!jit->fastmem_sites.keys)
      arm64_fastmem_sites_init(&jit->fastmem_sites, FASTMEM_SITES_EXPECTED);

   jit_base_refresh_config(base);

   /* We want the regions to be laid out in this order in memory: the first's far code, its near
    * code, the second's near code, its far code. Child code space is taken from the end of the
    * parent region, so this is in reverse order. */
   common_arm64_block_alloc_code_space(&jit->code, TOTAL_CODE_SIZE);
   common_arm64_block_add_child_code_space(&jit->code, &regions[1].far_code, FAR_CODE_SIZE);
   common_arm64_block_add_child_code_space(&jit->code, &regions[1].near_code, NEAR_CODE_SIZE);
   common_arm64_block_add_child_code_space(&jit->code, &regions[0].near_code, NEAR_CODE_SIZE);
   common_arm64_block_add_child_code_space(&jit->code, &regions[0].far_code, FAR_CODE_SIZE);
   JIT_ARM64_ASSERT(regions[0].far_code.emit.code_end == regions[0].near_code.emit.code);
   JIT_ARM64_ASSERT(regions[0].near_code.emit.code_end == regions[1].near_code.emit.code);
   JIT_ARM64_ASSERT(regions[1].near_code.emit.code_end == regions[1].far_code.emit.code);

   base->jo.optimizeGatherPipe = true;
   base->jo.enableBlocklink = !g_core_config.jit_no_block_linking;
   base->analyzer.options |=
         PPC_ANALYST_CONDITIONAL_CONTINUE | PPC_ANALYST_CARRY_MERGE | PPC_ANALYST_BRANCH_FOLLOW;
   jit_blocks_init(&base->blocks);

   jit_base_init_blr_optimization(base);

   generate_asm_and_reset_free_memory_ranges(jit);
}

void jit_arm64_shutdown(jit_base_t *base)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   mem_shutdown_fastmem_arena(core_system_memory(base->m_system));
   common_arm64_block_free_code_space(&jit->code);
   jit_blocks_shutdown(&base->blocks);
}

void jit_arm64_clear_cache(jit_base_t *base)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   u32 i;

   arm64_fastmem_sites_clear(&jit->fastmem_sites);

   jit_blocks_clear(&base->blocks);
   jit_blocks_clear_ranges_to_free(&base->blocks);
   common_jit_page_write_enable_execute_disable(jit->code.region);
   for (i = 0; i < 2; i++)
   {
      common_arm64_block_clear_code_space(&jit->regions[i].far_code);
      common_arm64_block_clear_code_space(&jit->regions[i].near_code);
   }
   jit_base_refresh_config(base);

   generate_asm_and_reset_free_memory_ranges(jit);
   common_jit_page_write_disable_execute_enable(jit->code.region);
}

/* The fastmem accesses in code that is free to be written over go: the map would otherwise keep
 * one for every address code was ever at. By address where little was freed, by a pass over the
 * map where much was. */
static void forget_fastmem_sites(jit_arm64_t *jit)
{
   arm64_fastmem_sites_t *sites = &jit->fastmem_sites;
   const jit_code_ranges_t *freed = &jit->base.blocks.free_near;
   size_t freed_instructions = 0;
   size_t range, slot;

   if (!sites->count || !freed->count)
      return;
   for (range = 0; range < freed->count; range++)
      freed_instructions += (freed->data[range].to - freed->data[range].from) / sizeof(u32);

   if (freed_instructions <= sites->mask)
   {
      /* an access is known by where it ends */
      for (range = 0; range < freed->count; range++)
      {
         const u8 *end = freed->data[range].from + sizeof(u32);
         for (; end <= freed->data[range].to; end += sizeof(u32))
            arm64_fastmem_sites_erase(sites, end);
      }
      return;
   }

   slot = 0;
   while (slot <= sites->mask)
   {
      uintptr_t end;
      bool erased = false;
      if (arm64_fastmem_sites_slot_key(sites, slot, &end))
      {
         for (range = 0; range < freed->count && !erased; range++)
            erased = end > (uintptr_t)freed->data[range].from
                  && end <= (uintptr_t)freed->data[range].to;
         if (erased)
            arm64_fastmem_sites_erase(sites, (const void *)end);
      }
      /* an entry erased leaves another, or none, in its slot */
      if (!erased)
         slot++;
   }
}

/* Transfers what the block cache has freed to the free ranges, to allow overwriting it with new
 * code */
static void free_ranges(jit_arm64_t *jit)
{
   jit_block_cache_t *blocks = &jit->base.blocks;
   arm64_code_region_t *regions = jit->regions;
   size_t i;

   forget_fastmem_sites(jit);
   for (i = 0; i < blocks->free_near.count; i++)
   {
      const jit_code_range_t *range = &blocks->free_near.data[i];
      const u32 region = range->from < regions[0].near_code.emit.code_end ? 0 : 1;
      free_range_set_insert(&regions[region].free_near, range->from, range->to);
   }
   for (i = 0; i < blocks->free_far.count; i++)
   {
      const jit_code_range_t *range = &blocks->free_far.data[i];
      const u32 region = range->from < regions[0].far_code.emit.code_end ? 0 : 1;
      free_range_set_insert(&regions[region].free_far, range->from, range->to);
   }
   jit_blocks_clear_ranges_to_free(blocks);
}

/* ---- Faults */

static void log_backtrace(uintptr_t access_address, SContext *ctx)
{
   const u32 *line = (const u32 *)(uintptr_t)(ctx->CTX_PC - 32);
   int i;

   for (i = 0; i < 30; i += 2)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "R%d: %#018" PRIx64 "\tR%d: %#018" PRIx64, i, (u64)ctx->CTX_REG(i), i + 1,
            (u64)ctx->CTX_REG(i + 1));
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
         "R30: %#018" PRIx64 "\tSP: %#018" PRIx64, (u64)ctx->CTX_LR, (u64)ctx->CTX_SP);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
         "Access Address: %#018" PRIx64, (u64)access_address);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__, "PC: %#018" PRIx64,
         (u64)ctx->CTX_PC);

   common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__, "Memory Around PC");
   for (i = 0; i < 4; i++, line += 4)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "%#018" PRIx64 ": %08x %08x %08x %08x", (u64)(uintptr_t)line, (unsigned)line[0],
            (unsigned)line[1], (unsigned)line[2], (unsigned)line[3]);
}

/* The access that faulted calls its slow path, now and whenever the code runs again */
static bool handle_fastmem_fault(jit_arm64_t *jit, SContext *ctx)
{
   const u8 *pc = (const u8 *)(uintptr_t)ctx->CTX_PC;
   const arm64_fastmem_site_t *site = NULL;
   const u8 *end = pc;
   u8 *start;
   arm64_emitter_t emitter;
   u32 i;

   for (i = 0; i < MAX_FAST_ACCESS_LENGTH && !site; i++)
   {
      end += sizeof(u32);
      site = arm64_fastmem_sites_find(&jit->fastmem_sites, end);
   }
   if (!site || pc < end - site->length)
      return false;

   start = (u8 *)(uintptr_t)(end - site->length);
   common_jit_page_write_enable_execute_disable(jit->code.region);
   emitter = common_arm64_emitter(start, start + site->length);
   emitter.writable_region_diff = jit->code.writable_region_diff;

   common_arm64_bl_to(&emitter, site->slow_access_code);
   while (common_arm64_get_code_ptr(&emitter) < end)
      common_arm64_nop(&emitter);

   arm64_fastmem_sites_erase(&jit->fastmem_sites, end);

   common_arm64_flush_icache(&emitter);
   common_jit_page_write_disable_execute_enable(jit->code.region);

   ctx->CTX_PC = (uintptr_t)start;
   return true;
}

bool jit_arm64_handle_fault(jit_base_t *base, uintptr_t access_address, void *context)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   SContext *ctx = (SContext *)context;
   const memory_manager_t *memory = core_system_memory(base->m_system);
   const ppc_state_t *ppc_state = base->m_ppc_state;
   bool success = false;
   bool missing = false;

   /* Ifdef this since the exception handler runs on a separate thread on macOS (ARM) */
#if !(defined(__APPLE__) && defined(_M_ARM_64))
   /* We can't handle any fault from other threads. */
   if (!core_is_cpu_thread())
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Exception handler - Not on CPU thread");
      log_backtrace(access_address, ctx);
      return false;
   }
#endif

   /* If the fault is in JIT code space, look for fastmem areas. */
   if (common_arm64_block_is_in_space_or_child_space(&jit->code, (const u8 *)(uintptr_t)ctx->CTX_PC)
         && mem_is_address_in_fastmem_area(memory, (const u8 *)access_address))
   {
      const uintptr_t memory_base =
            (uintptr_t)(ppc_state->msr.DR ? memory->logical_base : memory->physical_base);

      if (access_address < memory_base || access_address >= memory_base + UINT64_C(0x100000000))
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "JitArm64 address calculation overflowed. This should never happen! "
               "PC %#018" PRIx64 ", access address %#018" PRIx64 ", memory base %#018" PRIx64
               ", MSR.DR %u, mem_ptr %p, pbase %p, lbase %p",
               (u64)ctx->CTX_PC, (u64)access_address, (u64)memory_base, (unsigned)ppc_state->msr.DR,
               (const void *)ppc_state->mem_ptr, (const void *)memory->physical_base,
               (const void *)memory->logical_base);
      /* a page the game's page table maps, not mapped on the host yet: mapped now, the access
       * runs again and stays fast */
      else if (ppc_state->msr.DR
            && mmu_map_page_for_fastmem_fault(
                  base->m_mmu, (u32)(access_address - memory_base), &missing))
         success = true;
      else
         success = handle_fastmem_fault(jit, ctx);
   }

   if (!success)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Exception handler - Unhandled fault");
      log_backtrace(access_address, ctx);
   }
   return success;
}

/* ---- Running */

void jit_arm64_run(jit_base_t *base)
{
   jit_arm64_t *jit = (jit_arm64_t *)base;
   CompiledCode code;
   jiti_update_membase(core_system_jit_interface(base->m_system));
   code = (CompiledCode)(uintptr_t)jit->routines.enter_code;
   code();
}

void jit_arm64_single_step(jit_base_t *base)
{
   jit_arm64_run(base);
}

/* ---- Compiling */

/* Where the memory accesses are based, with MSR.DR as it will be */
static const void *mem_ptr_with(const jit_arm64_t *jit, bool dr)
{
   const memory_manager_t *memory = core_system_memory(jit->base.m_system);
   if (jit->base.jo.fastmem)
      return dr ? (const void *)memory->logical_base : (const void *)memory->physical_base;
   return dr ? (const void *)memory->logical_page_mappings_base
             : (const void *)memory->physical_page_mappings_base;
}

static void write_conditional_exception_exit(jit_arm64_t *jit, int exception)
{
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg WA = arm64_rc_get_reg(gpr);

   jit_arm64_write_conditional_exception_exit_with(jit, exception, WA, ARM64_REG_INVALID_REG, 0);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_fallback_to_interpreter(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   interp_instruction_t instr;

   jit_arm64_flush_carry(jit);
   arm64_gpr_flush_ignore_discarded(gpr);
   arm64_fpr_flush_ignore_discarded(fpr);

   if (js->op->canEndBlock)
   {
      /* also flush the program counter */
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_movi2r(emit, WA, js->compilerPC);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(pc));
      common_arm64_add_imm(emit, WA, WA, 4, false);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
      arm64_rc_unlock_reg(gpr, WA);
   }

   instr = ppc_get_op_info(inst)->interpret;
   common_arm64_abi_call_function2(emit, (const void *)(instr),
         common_arm64_arg_ptr(core_system_interpreter(jit->base.m_system)),
         common_arm64_arg_imm32(inst.hex));

   /* If the instruction wrote to any registers which were marked as discarded,
    * we must mark them as no longer discarded */
   arm64_rc_reset(gpr, js->op->regsOut);
   arm64_rc_reset(fpr, ppc_code_op_fregs_out(js->op));
   arm64_gpr_reset_crs(gpr, js->op->crOut);

   /* We must also update constant propagation */
   const_prop_forget(&jit->constants, js->op->regsOut);

   if (js->op->opinfo->flags & FL_SET_MSR)
      jit_arm64_emit_update_membase(jit);

   if (js->op->canEndBlock)
   {
      if (js->isLastInstruction)
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
         jit_arm64_write_exception_exit_reg(jit, WA, false, false);
         arm64_rc_unlock_reg(gpr, WA);
      }
      else
      {
         /* only exit if ppcstate.npc was changed */
         ARM64Reg WA = arm64_rc_get_reg(gpr);
         arm64_fixup_branch_t c;

         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
         {
            ARM64Reg WB = arm64_rc_get_reg(gpr);

            common_arm64_movi2r(emit, WB, js->compilerPC + 4);
            common_arm64_cmp(emit, WB, WA);
            arm64_rc_unlock_reg(gpr, WB);
         }
         c = common_arm64_b_cc(emit, CC_EQ);
         jit_arm64_write_exception_exit_reg(jit, WA, false, false);
         common_arm64_set_jump_target(emit, c);
         arm64_rc_unlock_reg(gpr, WA);
      }
   }
   else if (jit_base_should_handle_fp_exception(&jit->base, js->op))
   {
      write_conditional_exception_exit(jit, EXCEPTION_PROGRAM);
   }

   if (jit->base.jo.memcheck && (js->op->opinfo->flags & FL_LOADSTORE))
   {
      write_conditional_exception_exit(jit, EXCEPTION_DSI);
   }
}

static void hle_function(jit_arm64_t *jit, u32 hook_index)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   jit_arm64_flush_carry(jit);
   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   common_arm64_abi_call_function1(
         emit, (const void *)(&hle_execute), common_arm64_arg_imm32(hook_index));
}

void jit_arm64_do_nothing(jit_arm64_t *jit, UGeckoInstruction inst)
{
   /* Yup, just don't do anything. */
}

static void cleanup(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   if (jit->base.jo.optimizeGatherPipe && js->fifoBytesSinceCheck > 0)
   {
      arm64_fixup_branch_t exit;

      common_arm64_ldp(emit, ARM64_INDEX_SIGNED, ARM64_REG_X0, ARM64_REG_X1, PPC_REG,
            PPCSTATE_OFF(gather_pipe_ptr));
      common_arm64_sub(emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1);
      common_arm64_cmp_imm(emit, ARM64_REG_X0, GATHER_PIPE_SIZE, false);
      exit = common_arm64_b_cc(emit, CC_LT);
      common_arm64_abi_call_function1(emit, (const void *)(&gp_fifo_update_gather_pipe),
            common_arm64_arg_ptr(core_system_gp_fifo(jit->base.m_system)));
      common_arm64_set_jump_target(emit, exit);
   }

   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_PERFMON)
   {
      common_arm64_abi_call_function4(emit, (const void *)(&ppc_update_performance_monitor),
            common_arm64_arg_imm32(js->downcountAmount),
            common_arm64_arg_imm32(js->numLoadStoreInst),
            common_arm64_arg_imm32(js->numFloatingPointInst),
            common_arm64_arg_ptr(jit->base.m_ppc_state));
   }
}

static void do_downcount(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG, PPCSTATE_OFF(downcount));
   common_arm64_subsi2r(emit, ARM64_REG_W0, ARM64_REG_W0, js->downcountAmount, ARM64_REG_W1);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG, PPCSTATE_OFF(downcount));
}

void jit_arm64_reset_stack(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   if (!jit->base.m_enable_blr_optimization)
      return;

   common_arm64_ldr(
         emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X0, PPC_REG, PPCSTATE_OFF(stored_stack_pointer));
   common_arm64_add_imm(emit, ARM64_REG_SP, ARM64_REG_X0, 0, false);
}

arm64_fixup_branch_t jit_arm64_check_blr_stack(jit_arm64_t *jit, ARM64Reg scratch)
{
   arm64_emitter_t *emit = &jit->code.emit;
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, scratch, PPC_REG, PPCSTATE_OFF(blr_stack_limit));
   common_arm64_cmp_opt(emit, ARM64_REG_SP, scratch,
         common_arm64_arith_option_extend(scratch, ARM64_EXTEND_UXTX, 0));
   return common_arm64_b_cc(emit, CC_CS);
}

/* Past the budget, drops the frames and goes to the destination (DISPATCHER_PC already, when
 * nullptr) through the dispatcher */
static void write_deep_call_exit(jit_arm64_t *jit, const u32 *destination)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t in_budget = jit_arm64_check_blr_stack(jit, ARM64_REG_X0);
   const bool switch_to_far_code = !jit->in_far_code;

   if (switch_to_far_code)
   {
      arm64_fixup_branch_t too_deep = common_arm64_b(emit);

      jit_arm64_switch_to_far_code(jit);
      common_arm64_set_jump_target(emit, too_deep);
   }
   jit_arm64_reset_stack(jit);
   if (destination)
      common_arm64_movi2r(emit, DISPATCHER_PC, *destination);
   do_downcount(jit);
   common_arm64_b_to(emit, jit->routines.dispatcher);
   if (switch_to_far_code)
      jit_arm64_switch_to_near_code(jit);
   common_arm64_set_jump_target(emit, in_budget);
}

static void initialize_speculative_constants(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   /* If the block depends on an input register which looks like a gather pipe or MMIO related
    * constant, guess that it is actually a constant input, and specialize the block based on this
    * assumption. This happens when there are branches in code writing to the gather pipe, but only
    * the first block loads the constant.
    * Insert a check at the start of the block to verify that the value is actually constant.
    * This can save a lot of backpatching and optimize gather pipe writes in more places. */
   const u8 *fail = NULL;
   u32 left;

   for (left = jit->base.code_block.gpr_inputs; left != 0; left &= left - 1)
   {
      const u32 i = compat_ctz(left);
      u32 compile_time_value = jit->base.m_ppc_state->gpr[i];

      if (mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, compile_time_value)
            || mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, compile_time_value - 0x8000)
            || compile_time_value == 0xCC000000)
      {
         arm64_fixup_branch_t no_fail;

         if (!fail)
         {
            jit_arm64_switch_to_far_code(jit);
            fail = common_arm64_get_code_ptr(emit);
            common_arm64_movi2r(emit, DISPATCHER_PC, js->blockStart);
            common_arm64_str(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));
            common_arm64_abi_call_function2(emit, (const void *)(&jiti_compile_exception_check),
                  common_arm64_arg_ptr(core_system_jit_interface(jit->base.m_system)),
                  common_arm64_arg_imm32((u32)(JITI_EXCEPTION_SPECULATIVE_CONSTANTS)));
            common_arm64_b_to(emit, jit->routines.dispatcher_no_check);
            jit_arm64_switch_to_near_code(jit);
         }

         {
            ARM64Reg tmp = arm64_rc_get_reg(gpr);
            ARM64Reg value = arm64_gpr_r(gpr, i);

            common_arm64_movi2r(emit, tmp, compile_time_value);
            common_arm64_cmp(emit, value, tmp);
            arm64_rc_unlock_reg(gpr, tmp);
         }

         no_fail = common_arm64_b_cc(emit, CC_EQ);
         common_arm64_b_to(emit, fail);
         common_arm64_set_jump_target(emit, no_fail);

         arm64_gpr_set_imm(gpr, i, compile_time_value);
      }
   }
}

void jit_arm64_emit_update_membase(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));
}

void jit_arm64_msr_updated_imm(jit_arm64_t *jit, u32 msr)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 other_feature_flags, feature_flags;

   /* Update mem_ptr */
   common_arm64_movp2r(emit, MEM_REG, mem_ptr_with(jit, (msr >> MSR_DR_SHIFT & 1) != 0));
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));

   /* Update feature_flags */
   other_feature_flags = jit->base.m_ppc_state->feature_flags & ~0x3;
   feature_flags = other_feature_flags | ((msr >> 4) & 0x3);
   if (feature_flags == 0)
   {
      common_arm64_str(
            emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG, PPCSTATE_OFF(feature_flags));
   }
   else
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_movi2r(emit, WA, feature_flags);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(feature_flags));
      arm64_rc_unlock_reg(gpr, WA);
   }

   /* Call PageTableUpdatedFromJit if needed */
   if (msr >> MSR_DR_SHIFT & 1)
   {
      ARM64Reg WA;
      arm64_fixup_branch_t update_not_pending;

      arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

      WA = arm64_rc_get_reg(gpr);
      common_arm64_ldrb(
            emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(pagetable_update_pending));
      update_not_pending = common_arm64_cbz(emit, WA);
      common_arm64_abi_call_function1(emit, (const void *)(&mmu_page_table_updated),
            common_arm64_arg_ptr(core_system_mmu(jit->base.m_system)));
      common_arm64_set_jump_target(emit, update_not_pending);
      arm64_rc_unlock_reg(gpr, WA);
   }
}

void jit_arm64_msr_updated(jit_arm64_t *jit, ARM64Reg msr)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg WA = arm64_rc_get_reg(gpr);
   ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

   u32 other_feature_flags;
   arm64_fixup_branch_t dr_unset, update_not_pending;

   /* Update mem_ptr */
   common_arm64_movp2r(emit, MEM_REG, mem_ptr_with(jit, true));
   common_arm64_movp2r(emit, XA, mem_ptr_with(jit, false));
   common_arm64_tst_imm(
         emit, msr, common_arm64_logical_imm(UINT64_C(1) << MSR_DR_SHIFT, ARM64_GPR_B32));
   common_arm64_csel(emit, MEM_REG, MEM_REG, XA, CC_NEQ);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));

   /* Update feature_flags */
   other_feature_flags = jit->base.m_ppc_state->feature_flags & ~0x3;
   common_arm64_ubfx(emit, WA, msr, 4, 2);
   if (other_feature_flags != 0)
      common_arm64_orr_imm(
            emit, WA, WA, common_arm64_logical_imm(other_feature_flags, ARM64_GPR_B32));
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(feature_flags));

   /* Call PageTableUpdatedFromJit if needed */
   common_arm64_mov(emit, WA, msr);
   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   dr_unset = common_arm64_tbz(emit, WA, (u8)(MSR_DR_SHIFT));
   common_arm64_ldrb(
         emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(pagetable_update_pending));
   update_not_pending = common_arm64_cbz(emit, WA);
   common_arm64_abi_call_function1(emit, (const void *)(&mmu_page_table_updated),
         common_arm64_arg_ptr(core_system_mmu(jit->base.m_system)));
   common_arm64_set_jump_target(emit, update_not_pending);
   common_arm64_set_jump_target(emit, dr_unset);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_write_exit(jit_arm64_t *jit, u32 destination, bool LK, u32 exit_address_after_return,
      ARM64Reg exit_address_after_return_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   const u8 *host_address_after_return = NULL;
   size_t primary_farcode_size;
   bool switch_to_far_code;
   const u8 *primary_farcode_addr;
   const u8 *return_farcode_addr;
   jit_block_t *b;
   jit_exit_t exit;

   cleanup(jit);

   LK &= jit->base.m_enable_blr_optimization;

   if (LK && jit->base.m_check_blr_stack)
      write_deep_call_exit(jit, &destination);

   do_downcount(jit);

   if (LK)
   {
      /* Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack */
      ARM64Reg reg_to_push = ARM64_REG_X1;
      const u64 feature_flags = jit->base.m_ppc_state->feature_flags;
      s32 adr_offset;

      if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
      {
         common_arm64_movi2r(emit, ARM64_REG_X1, feature_flags << 32 | exit_address_after_return);
      }
      else if (feature_flags == 0)
      {
         reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
      }
      else
      {
         common_arm64_orri2r(emit, ARM64_REG_X1,
               common_arm64_encode_reg_to_64(exit_address_after_return_reg), feature_flags << 32,
               ARM64_REG_X1);
      }
      adr_offset = JIT_ARM64_LINK_SIZE + sizeof(u32) * 2;
      host_address_after_return = common_arm64_get_code_ptr(emit) + adr_offset;
      common_arm64_adr(emit, ARM64_REG_X0, adr_offset);
      common_arm64_stp(emit, ARM64_INDEX_PRE, ARM64_REG_X0, reg_to_push, ARM64_REG_SP, -16);
   }

   primary_farcode_size = 3 * sizeof(u32);
   switch_to_far_code = !jit->in_far_code;
   if (switch_to_far_code)
   {
      jit_arm64_switch_to_far_code(jit);
      primary_farcode_addr = common_arm64_get_code_ptr(emit);
      jit_arm64_switch_to_near_code(jit);
   }
   else
   {
      primary_farcode_addr =
            common_arm64_get_code_ptr(emit) + JIT_ARM64_LINK_SIZE + (LK ? JIT_ARM64_LINK_SIZE : 0);
   }
   return_farcode_addr = primary_farcode_addr + primary_farcode_size;

   b = js->curBlock;
   memset(&exit, 0, sizeof(exit));
   exit.address = destination;
   exit.code = emit->code;
   exit.linked = false;
   exit.call = LK;
   exit.far_code = primary_farcode_addr;
   jit_blocks_add_exit(&jit->base.blocks, b, &exit);

   jit_arm64_emit_link(&jit->base, emit, &exit, NULL);

   if (LK)
   {
      JIT_ARM64_ASSERT(
            common_arm64_get_code_ptr(emit) == host_address_after_return || emit->write_failed);

      /* Write the regular exit node after the return. */
      exit.address = exit_address_after_return;
      exit.code = emit->code;
      exit.linked = false;
      exit.call = false;
      exit.far_code = return_farcode_addr;
      jit_blocks_add_exit(&jit->base.blocks, b, &exit);

      jit_arm64_emit_link(&jit->base, emit, &exit, NULL);
   }

   if (switch_to_far_code)
      jit_arm64_switch_to_far_code(jit);
   JIT_ARM64_ASSERT(common_arm64_get_code_ptr(emit) == primary_farcode_addr || emit->write_failed);
   common_arm64_movi2r(emit, DISPATCHER_PC, destination);
   if (LK)
      common_arm64_bl_to(emit, jit->routines.do_timing);
   else
      common_arm64_b_to(emit, jit->routines.do_timing);

   if (LK)
   {
      if (common_arm64_get_code_ptr(emit) == return_farcode_addr - sizeof(u32))
         common_arm64_brk(emit, 101);
      JIT_ARM64_ASSERT(
            common_arm64_get_code_ptr(emit) == return_farcode_addr || emit->write_failed);
      common_arm64_movi2r(emit, DISPATCHER_PC, exit_address_after_return);
      common_arm64_b_to(emit, jit->routines.do_timing);
   }

   if (switch_to_far_code)
      jit_arm64_switch_to_near_code(jit);
}

void jit_arm64_write_exit_reg(jit_arm64_t *jit, ARM64Reg dest, bool LK,
      u32 exit_address_after_return, ARM64Reg exit_address_after_return_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   if (dest != DISPATCHER_PC)
      common_arm64_mov(emit, DISPATCHER_PC, dest);

   cleanup(jit);

   LK &= jit->base.m_enable_blr_optimization;

   if (LK && jit->base.m_check_blr_stack)
      write_deep_call_exit(jit, NULL);

   do_downcount(jit);

   if (!LK)
   {
      common_arm64_b_to(emit, jit->routines.dispatcher);
   }
   else
   {
      /* Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack */
      ARM64Reg reg_to_push = ARM64_REG_X1;
      const u64 feature_flags = jit->base.m_ppc_state->feature_flags;
      s32 adr_offset;
      const u8 *host_address_after_return;
      jit_block_t *b;
      jit_exit_t exit;
      bool switch_to_far_code;

      if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
      {
         common_arm64_movi2r(emit, ARM64_REG_X1, feature_flags << 32 | exit_address_after_return);
      }
      else if (feature_flags == 0)
      {
         reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
      }
      else
      {
         common_arm64_orri2r(emit, ARM64_REG_X1,
               common_arm64_encode_reg_to_64(exit_address_after_return_reg), feature_flags << 32,
               ARM64_REG_X1);
      }
      adr_offset = sizeof(u32) * 3;
      host_address_after_return = common_arm64_get_code_ptr(emit) + adr_offset;
      common_arm64_adr(emit, ARM64_REG_X0, adr_offset);
      common_arm64_stp(emit, ARM64_INDEX_PRE, ARM64_REG_X0, reg_to_push, ARM64_REG_SP, -16);

      common_arm64_bl_to(emit, jit->routines.dispatcher);
      JIT_ARM64_ASSERT(
            common_arm64_get_code_ptr(emit) == host_address_after_return || emit->write_failed);

      /* Write the regular exit node after the return. */
      b = js->curBlock;
      memset(&exit, 0, sizeof(exit));
      exit.address = exit_address_after_return;
      exit.code = emit->code;
      exit.linked = false;
      exit.call = false;
      switch_to_far_code = !jit->in_far_code;
      if (switch_to_far_code)
      {
         jit_arm64_switch_to_far_code(jit);
         exit.far_code = common_arm64_get_code_ptr(emit);
         jit_arm64_switch_to_near_code(jit);
      }
      else
      {
         exit.far_code = common_arm64_get_code_ptr(emit) + JIT_ARM64_LINK_SIZE;
      }
      jit_blocks_add_exit(&jit->base.blocks, b, &exit);

      jit_arm64_emit_link(&jit->base, emit, &exit, NULL);

      if (switch_to_far_code)
         jit_arm64_switch_to_far_code(jit);
      common_arm64_movi2r(emit, DISPATCHER_PC, exit_address_after_return);
      common_arm64_b_to(emit, jit->routines.do_timing);
      if (switch_to_far_code)
         jit_arm64_switch_to_near_code(jit);
   }
}

void jit_arm64_fake_lk_exit(
      jit_arm64_t *jit, u32 exit_address_after_return, ARM64Reg exit_address_after_return_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u8 *host_address_after_return;
   arm64_fixup_branch_t too_deep, skip_exit;
   jit_block_t *b;
   jit_exit_t exit;
   bool switch_to_far_code;

   if (!jit->base.m_enable_blr_optimization)
      return;

   /* We may need to fake the BLR stack on inlined CALL instructions.
    * Else we can't return to this location any more. */
   if (exit_address_after_return_reg != ARM64_REG_W30)
   {
      /* Do not lock W30 if it is the same as the exit address register, since
       * it's already locked. It'll only get clobbered at the BL (below) where
       * we do not need its value anymore.
       * NOTE: This means W30 won't contain the return address anymore after this
       * function has been called! */
      arm64_rc_lock(gpr, COMMON_BIT(30));
   }

   {
      /* Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack */
      ARM64Reg after_reg = ARM64_REG_INVALID_REG;
      ARM64Reg reg_to_push;
      const u64 feature_flags = jit->base.m_ppc_state->feature_flags;
      ARM64Reg code_reg;
      s32 adr_offset;

      if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
      {
         after_reg = arm64_rc_get_reg(gpr);
         reg_to_push = common_arm64_encode_reg_to_64(after_reg);
         common_arm64_movi2r(emit, reg_to_push, feature_flags << 32 | exit_address_after_return);
      }
      else if (feature_flags == 0)
      {
         reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
      }
      else
      {
         after_reg = arm64_rc_get_reg(gpr);
         reg_to_push = common_arm64_encode_reg_to_64(after_reg);
         common_arm64_orri2r(emit, reg_to_push,
               common_arm64_encode_reg_to_64(exit_address_after_return_reg), feature_flags << 32,
               reg_to_push);
      }

      code_reg = arm64_rc_get_reg(gpr);
      /* Past the budget no frame is made: the return goes through the dispatcher. */
      if (jit->base.m_check_blr_stack)
      {
         arm64_fixup_branch_t in_budget =
               jit_arm64_check_blr_stack(jit, common_arm64_encode_reg_to_64(code_reg));

         too_deep = common_arm64_b(emit);
         common_arm64_set_jump_target(emit, in_budget);
      }
      adr_offset = sizeof(u32) * 3;
      host_address_after_return = common_arm64_get_code_ptr(emit) + adr_offset;
      common_arm64_adr(emit, common_arm64_encode_reg_to_64(code_reg), adr_offset);
      common_arm64_stp(emit, ARM64_INDEX_PRE, common_arm64_encode_reg_to_64(code_reg), reg_to_push,
            ARM64_REG_SP, -16);
      arm64_rc_unlock_reg(gpr, after_reg);
      arm64_rc_unlock_reg(gpr, code_reg);
   }

   skip_exit = common_arm64_bl(emit);
   JIT_ARM64_ASSERT(
         common_arm64_get_code_ptr(emit) == host_address_after_return || emit->write_failed);
   if (exit_address_after_return_reg != ARM64_REG_W30)
   {
      arm64_rc_unlock(gpr, COMMON_BIT(30));
   }

   /* Write the regular exit node after the return. */
   b = js->curBlock;
   memset(&exit, 0, sizeof(exit));
   exit.address = exit_address_after_return;
   exit.code = emit->code;
   exit.linked = false;
   exit.call = false;
   switch_to_far_code = !jit->in_far_code;
   if (switch_to_far_code)
   {
      jit_arm64_switch_to_far_code(jit);
      exit.far_code = common_arm64_get_code_ptr(emit);
      jit_arm64_switch_to_near_code(jit);
   }
   else
   {
      exit.far_code = common_arm64_get_code_ptr(emit) + JIT_ARM64_LINK_SIZE;
   }
   jit_blocks_add_exit(&jit->base.blocks, b, &exit);

   jit_arm64_emit_link(&jit->base, emit, &exit, NULL);

   if (switch_to_far_code)
      jit_arm64_switch_to_far_code(jit);
   common_arm64_movi2r(emit, DISPATCHER_PC, exit_address_after_return);
   common_arm64_b_to(emit, jit->routines.do_timing);
   if (switch_to_far_code)
      jit_arm64_switch_to_near_code(jit);

   common_arm64_set_jump_target(emit, skip_exit);
   if (jit->base.m_check_blr_stack)
      common_arm64_set_jump_target(emit, too_deep);
}

void jit_arm64_write_blr_exit(jit_arm64_t *jit, ARM64Reg dest)
{
   arm64_emitter_t *emit = &jit->code.emit;
   u64 feature_flags;
   arm64_fixup_branch_t no_match;

   if (!jit->base.m_enable_blr_optimization)
   {
      jit_arm64_write_exit_reg(jit, dest, false, 0, ARM64_REG_INVALID_REG);
      return;
   }

   if (dest != DISPATCHER_PC)
      common_arm64_mov(emit, DISPATCHER_PC, dest);

   cleanup(jit);

   /* Check if {PPC_PC, feature_flags} matches the current state, then RET to ARM_PC. */
   common_arm64_ldp(emit, ARM64_INDEX_POST, ARM64_REG_X2, ARM64_REG_X1, ARM64_REG_SP, 16);
   feature_flags = jit->base.m_ppc_state->feature_flags;
   if (feature_flags == 0)
   {
      common_arm64_cmp(emit, ARM64_REG_X1, common_arm64_encode_reg_to_64(DISPATCHER_PC));
   }
   else
   {
      common_arm64_orri2r(emit, ARM64_REG_X0, common_arm64_encode_reg_to_64(DISPATCHER_PC),
            feature_flags << 32, ARM64_REG_X0);
      common_arm64_cmp(emit, ARM64_REG_X1, ARM64_REG_X0);
   }
   no_match = common_arm64_b_cc(emit, CC_NEQ);

   do_downcount(jit); /* overwrites X0 + X1 */

   common_arm64_ret(emit, ARM64_REG_X2);

   common_arm64_set_jump_target(emit, no_match);

   jit_arm64_reset_stack(jit);

   do_downcount(jit);

   common_arm64_b_to(emit, jit->routines.dispatcher);
}

void jit_arm64_write_exception_exit(
      jit_arm64_t *jit, u32 destination, bool only_external, bool always_exception)
{
   arm64_emitter_t *emit = &jit->code.emit;
   common_arm64_movi2r(emit, DISPATCHER_PC, destination);
   jit_arm64_write_exception_exit_reg(jit, DISPATCHER_PC, only_external, always_exception);
}

void jit_arm64_write_exception_exit_reg(
      jit_arm64_t *jit, ARM64Reg dest, bool only_external, bool always_exception)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t no_exceptions;

   if (dest != DISPATCHER_PC)
      common_arm64_mov(emit, DISPATCHER_PC, dest);

   cleanup(jit);

   if (!always_exception)
   {
      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W30, PPC_REG, PPCSTATE_OFF(Exceptions));
      no_exceptions = common_arm64_cbz(emit, ARM64_REG_W30);
   }
   common_arm64_stp(
         emit, ARM64_INDEX_SIGNED, DISPATCHER_PC, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

   common_arm64_abi_call_function1(emit,
         only_external ? (const void *)(ppc_check_external_exceptions)
                       : (const void *)(ppc_check_exceptions),
         common_arm64_arg_ptr(core_system_ppc(jit->base.m_system)));

   jit_arm64_emit_update_membase(jit);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(npc));

   if (!always_exception)
      common_arm64_set_jump_target(emit, no_exceptions);

   do_downcount(jit);

   common_arm64_b_to(emit, jit->routines.dispatcher);
}

void jit_arm64_write_conditional_exception_exit_with(jit_arm64_t *jit, int exception,
      ARM64Reg temp_gpr, ARM64Reg temp_fpr, u64 increment_sp_on_exit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   arm64_fixup_branch_t no_exception;
   bool switch_to_far_code;

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, temp_gpr, PPC_REG, PPCSTATE_OFF(Exceptions));
   no_exception = common_arm64_tbz(emit, temp_gpr, common_int_log2(exception));

   switch_to_far_code = !jit->in_far_code;

   if (switch_to_far_code)
   {
      arm64_fixup_branch_t handle_exception = common_arm64_b(emit);

      jit_arm64_switch_to_far_code(jit);
      common_arm64_set_jump_target(emit, handle_exception);
   }

   if (increment_sp_on_exit != 0)
      common_arm64_addi2r(emit, ARM64_REG_SP, ARM64_REG_SP, increment_sp_on_exit, temp_gpr);

   arm64_gpr_flush(gpr, ARM64_FLUSH_MAINTAIN_STATE, temp_gpr);
   arm64_fpr_flush(fpr, ARM64_FLUSH_MAINTAIN_STATE, temp_fpr);

   jit_arm64_write_exception_exit(jit, js->compilerPC, false, true);

   if (switch_to_far_code)
      jit_arm64_switch_to_near_code(jit);

   common_arm64_set_jump_target(emit, no_exception);
}

static bool handle_function_hooking(jit_arm64_t *jit, u32 address)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   u32 hook_index;
   enum hle_hook_type type = hle_try_replace_function(
         jit->base.m_ppc_symbol_db, address, PPC_CORE_MODE_JIT, &hook_index);

   if (type == HLE_HOOK_NONE)
      return false;

   hle_function(jit, hook_index);

   if (type != HLE_HOOK_REPLACE)
      return false;

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(npc));
   js->downcountAmount += jit->base.code_block.num_cycles;
   jit_arm64_write_exit_reg(jit, DISPATCHER_PC, false, 0, ARM64_REG_INVALID_REG);
   return true;
}

static void try_compile(jit_arm64_t *jit, u32 em_address, bool clear_cache_and_retry_on_failure);

/* Finds a free memory region and sets the near and far code emitters to point at that region.
 * Returns the index of the memory region (either 0 or 1), or -1 if either near code or far
 * code is full, which will trigger a JIT cache clear. */
static int set_emitter_state_to_free_code_region(jit_arm64_t *jit)
{
   free_range_t free_near[2];
   free_range_t free_far[2];
   size_t near_size[2];
   size_t far_size[2];
   size_t smallest[2];
   int i, region;

   for (i = 0; i < 2; i++)
   {
      free_near[i] = free_range_set_largest(&jit->regions[i].free_near);
      free_far[i] = free_range_set_largest(&jit->regions[i].free_far);
      near_size[i] = free_near[i].to - free_near[i].from;
      far_size[i] = free_far[i].to - free_far[i].from;
      smallest[i] = MIN(near_size[i], far_size[i]);
   }

   if (smallest[0] == 0 && smallest[1] == 0)
   {
      if (near_size[0] == 0 && near_size[1] == 0)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "Failed to find free memory region in near code regions.");
      else if (far_size[0] == 0 && far_size[1] == 0)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "Failed to find free memory region in far code regions.");
      return -1;
   }

   /* Don't use region 0 unless region 1 is getting full. This improves cache friendliness. */
   region = smallest[1] < 1024 * 1024 && smallest[0] > smallest[1] ? 0 : 1;
   common_arm64_block_set_code_ptr(&jit->code, free_near[region].from, free_near[region].to, false);
   common_arm64_block_set_code_ptr(
         &jit->far_code, free_far[region].from, free_far[region].to, false);
   return region;
}

static bool do_jit(jit_arm64_t *jit, u32 em_address, jit_block_t *b, u32 nextPC)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 i;

   js->isLastInstruction = false;
   js->firstFPInstructionFound = false;
   js->assumeNoPairedQuantize = false;
   js->blockStart = em_address;
   js->fifoBytesSinceCheck = 0;
   js->mustCheckFifo = false;
   js->downcountAmount = 0;
   js->skipInstructions = 0;
   js->curBlock = b;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
   js->numLoadStoreInst = 0;
   js->numFloatingPointInst = 0;

   b->normal_entry = emit->code;

   /* one GQR and no more */
   if (jit->base.code_block.gqr_used != 0
         && !(jit->base.code_block.gqr_used & (jit->base.code_block.gqr_used - 1))
         && !address_set_contains(&js->pairedQuantizeAddresses, js->blockStart))
   {
      int gqr = compat_ctz(jit->base.code_block.gqr_used);

      if (!(jit->base.code_block.gqr_modified & COMMON_BIT(gqr))
            && !GQR(*jit->base.m_ppc_state, gqr))
      {
         arm64_fixup_branch_t no_fail, fail;

         common_arm64_ldr(
               emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG, PPCSTATE_OFF_SPR(SPR_GQR0 + gqr));
         no_fail = common_arm64_cbz(emit, ARM64_REG_W0);
         fail = common_arm64_b(emit);
         jit_arm64_switch_to_far_code(jit);
         common_arm64_set_jump_target(emit, fail);
         common_arm64_movi2r(emit, DISPATCHER_PC, js->blockStart);
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));
         common_arm64_abi_call_function2(emit, (const void *)(&jiti_compile_exception_check),
               common_arm64_arg_ptr(core_system_jit_interface(jit->base.m_system)),
               common_arm64_arg_imm32((u32)(JITI_EXCEPTION_PAIRED_QUANTIZE)));
         common_arm64_b_to(emit, jit->routines.dispatcher_no_check);
         jit_arm64_switch_to_near_code(jit);
         common_arm64_set_jump_target(emit, no_fail);
         js->assumeNoPairedQuantize = true;
      }
   }

   const_prop_forget(&jit->constants, 0xFFFFFFFF);

   if (!address_set_contains(&js->noSpeculativeConstantsAddresses, js->blockStart))
   {
      initialize_speculative_constants(jit);
   }

   /* Translate instructions */
   for (i = 0; i < jit->base.code_block.num_instructions; i++)
   {
      ppc_code_op_t *op = &jit->base.m_code_buffer[i];

      const ppc_op_info_t *opinfo;
      u32 fpr_used;

      js->compilerPC = op->address;
      js->op = op;
      if (jit->base.bJITRegisterCacheOff)
      {
         /* every instruction finds all of the registers written back */
         op->gprDiscardable = 0;
         op->fprDiscardable = 0;
         op->crDiscardable = 0;
      }
      js->fpr_is_store_safe = op->fprIsStoreSafeBeforeInst;
      js->instructionsLeft = (jit->base.code_block.num_instructions - 1) - i;
      opinfo = op->opinfo;
      js->downcountAmount += opinfo->num_cycles;
      js->isLastInstruction = i == (jit->base.code_block.num_instructions - 1);

      /* Skip calling UpdateLastUsed for lmw/stmw - it usually hurts more than it helps */
      if (op->inst.OPCD != 46 && op->inst.OPCD != 47)
         arm64_rc_update_last_used(gpr, op->regsIn | op->regsOut);

      fpr_used = op->fregsIn;
      if (op->fregOut >= 0)
         fpr_used |= COMMON_BIT(op->fregOut);
      arm64_rc_update_last_used(fpr, fpr_used);

      if (i != 0)
      {
         /* Gather pipe writes using a non-immediate address are discovered by profiling. */
         const u32 prev_address = jit->base.m_code_buffer[i - 1].address;
         bool gatherPipeIntCheck = address_set_contains(&js->fifoWriteAddresses, prev_address);

         if (gatherPipeIntCheck)
            js->curBlock->learned_fifo = true;

         if (jit->base.jo.optimizeGatherPipe
               && (js->fifoBytesSinceCheck >= GATHER_PIPE_SIZE || js->mustCheckFifo))
         {
            u32 regs_in_use, fprs_in_use;

            js->fifoBytesSinceCheck = 0;
            js->mustCheckFifo = false;

            arm64_rc_lock(gpr, COMMON_BIT(30));
            regs_in_use = arm64_rc_caller_saved_used(gpr);
            fprs_in_use = arm64_rc_caller_saved_used(fpr);
            regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));

            common_arm64_abi_push_registers(emit, regs_in_use);
            common_arm64_fp_abi_push_registers(emit, fprs_in_use, ARM64_REG_X30);
            common_arm64_abi_call_function1(emit, (const void *)(&gp_fifo_fast_check_gather_pipe),
                  common_arm64_arg_ptr(core_system_gp_fifo(jit->base.m_system)));
            common_arm64_fp_abi_pop_registers(emit, fprs_in_use, ARM64_REG_X30);
            common_arm64_abi_pop_registers(emit, regs_in_use, 0);

            arm64_rc_unlock(gpr, COMMON_BIT(30));
            gatherPipeIntCheck = true;
         }
         /* Gather pipe writes can generate an exception; add an exception check.
          * TODO: This doesn't really match hardware; the CP interrupt is
          * asynchronous. */
         if (jit->base.jo.optimizeGatherPipe && gatherPipeIntCheck)
         {
            ARM64Reg WA = arm64_rc_get_reg(gpr);
            ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

            arm64_fixup_branch_t no_ext_exception, exception;
            const u8 *done_here;
            arm64_fixup_branch_t exit;
            u32 cause_mask;

            common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
            no_ext_exception = common_arm64_tbz(emit, WA, common_int_log2(EXCEPTION_EXTERNAL_INT));
            exception = common_arm64_b(emit);
            jit_arm64_switch_to_far_code(jit);
            done_here = common_arm64_get_code_ptr(emit);
            exit = common_arm64_b(emit);
            common_arm64_set_jump_target(emit, exception);
            common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(msr));
            common_arm64_tbz_to(emit, WA, 15, done_here); /* MSR.EE */
            common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, XA,
                  common_arm64_movpage2r(emit, XA,
                        &core_system_processor_interface(jit->base.m_system)->interrupt_cause));
            cause_mask = PI_INT_CAUSE_CP | PI_INT_CAUSE_PE_TOKEN | PI_INT_CAUSE_PE_FINISH;
            common_arm64_tst_imm(emit, WA, common_arm64_logical_imm(cause_mask, ARM64_GPR_B32));
            common_arm64_b_cc_to(emit, CC_EQ, done_here);

            arm64_gpr_flush(gpr, ARM64_FLUSH_MAINTAIN_STATE, WA);
            arm64_fpr_flush(fpr, ARM64_FLUSH_MAINTAIN_STATE, ARM64_REG_INVALID_REG);
            jit_arm64_write_exception_exit(jit, js->compilerPC, true, true);
            jit_arm64_switch_to_near_code(jit);
            common_arm64_set_jump_target(emit, no_ext_exception);
            common_arm64_set_jump_target(emit, exit);
            arm64_rc_unlock_reg(gpr, WA);
         }
      }

      if (handle_function_hooking(jit, op->address))
         break;

      if (!op->skip)
      {
         if ((opinfo->flags & FL_USE_FPU) && !js->firstFPInstructionFound)
         {
            arm64_fixup_branch_t b1;

            /* This instruction uses FPU - needs to add FP exception bailout */
            {
               ARM64Reg WA = arm64_rc_get_reg(gpr);
               arm64_fixup_branch_t far_addr;

               common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(msr));
               b1 = common_arm64_tbnz(emit, WA, 13); /* Test FP enabled bit */

               far_addr = common_arm64_b(emit);
               jit_arm64_switch_to_far_code(jit);
               common_arm64_set_jump_target(emit, far_addr);

               arm64_gpr_flush(gpr, ARM64_FLUSH_MAINTAIN_STATE, WA);
               arm64_fpr_flush(fpr, ARM64_FLUSH_MAINTAIN_STATE, ARM64_REG_INVALID_REG);

               common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
               common_arm64_orr_imm(emit, WA, WA,
                     common_arm64_logical_imm(EXCEPTION_FPU_UNAVAILABLE, ARM64_GPR_B32));
               common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
               arm64_rc_unlock_reg(gpr, WA);
            }

            jit_arm64_write_exception_exit(jit, js->compilerPC, false, true);

            jit_arm64_switch_to_near_code(jit);

            common_arm64_set_jump_target(emit, b1);

            js->firstFPInstructionFound = true;
         }

         if (jit->base.bJITRegisterCacheOff)
         {
            jit_arm64_flush_carry(jit);
            arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
            arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
            const_prop_forget(&jit->constants, 0xFFFFFFFF);

            jit_arm64_compile_instruction(jit, op->inst);
         }
         else
         {
            const const_prop_result_t constant_propagation_result =
                  const_prop_evaluate(&jit->constants, op->inst, opinfo->flags);

            if (!constant_propagation_result.instruction_fully_executed)
               jit_arm64_compile_instruction(jit, op->inst);

            const_prop_apply(&jit->constants, &constant_propagation_result);

            if (constant_propagation_result.gpr >= 0)
            {
               /* Mark the GPR as dirty in the register cache */
               arm64_gpr_set_imm(
                     gpr, constant_propagation_result.gpr, constant_propagation_result.gpr_value);
            }

            if (constant_propagation_result.instruction_fully_executed)
            {
               if (constant_propagation_result.carry != FLAG_UNWRITTEN)
                  jit_arm64_compute_carry_const(jit, constant_propagation_result.carry == FLAG_SET);

               if (constant_propagation_result.overflow != FLAG_UNWRITTEN)
                  jit_arm64_generate_constant_overflow(
                        jit, constant_propagation_result.overflow == FLAG_SET);

               if (constant_propagation_result.compute_rc)
                  jit_arm64_compute_rc0_imm(jit, constant_propagation_result.gpr_value);
            }
         }

         js->fpr_is_store_safe = op->fprIsStoreSafeAfterInst;

         if (!jit_base_can_merge_next_instructions(&jit->base, 1)
               || js->op[1].opinfo->type != PPC_OP_INTEGER)
            jit_arm64_flush_carry(jit);

         /* If we have a register that will never be used again, discard or flush it. */
         arm64_rc_discard(gpr, op->gprDiscardable);
         arm64_rc_discard(fpr, op->fprDiscardable);
         arm64_gpr_discard_crs(gpr, op->crDiscardable);
         arm64_gpr_flush_regs(gpr,
               ~(op->gprWillBeRead | op->gprWillBeWritten) & (op->regsIn | op->regsOut),
               ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
         arm64_fpr_flush_regs(fpr,
               ~(op->fprWillBeRead | op->fprWillBeWritten)
                     & (op->fregsIn | ppc_code_op_fregs_out(op)),
               ARM64_FLUSH_FULL);
         arm64_gpr_flush_crs(gpr,
               ~(op->crWillBeRead | op->crWillBeWritten) & (op->crIn | op->crOut), ARM64_FLUSH_FULL,
               ARM64_REG_INVALID_REG);
         arm64_gpr_flush_regs(gpr, ~op->gprWillBeWritten & op->regsOut, ARM64_FLUSH_UNDIRTY,
               ARM64_REG_INVALID_REG);
         arm64_fpr_flush_regs(
               fpr, ~op->fprWillBeWritten & ppc_code_op_fregs_out(op), ARM64_FLUSH_UNDIRTY);
         arm64_gpr_flush_crs(
               gpr, ~op->crWillBeWritten & op->crOut, ARM64_FLUSH_UNDIRTY, ARM64_REG_INVALID_REG);

         if (opinfo->flags & FL_LOADSTORE)
            ++js->numLoadStoreInst;

         if (opinfo->flags & FL_USE_FPU)
            ++js->numFloatingPointInst;
      }

      i += js->skipInstructions;
      js->skipInstructions = 0;
   }

   if (jit->base.code_block.broken)
   {
      arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      jit_arm64_write_exit(jit, nextPC, false, 0, ARM64_REG_INVALID_REG);
   }

   if (emit->write_failed || jit->far_code.emit.write_failed)
   {
      if (emit->write_failed)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "JIT ran out of space in near code region during code generation.");
      if (jit->far_code.emit.write_failed)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "JIT ran out of space in far code region during code generation.");

      return false;
   }

   common_arm64_flush_icache(emit);
   common_arm64_flush_icache(&jit->far_code.emit);

   return true;
}

/* The rest of a compile, once the JIT pages can be written */
static void compile_writing_pages(
      jit_arm64_t *jit, u32 em_address, bool clear_cache_and_retry_on_failure)
{
   arm64_emitter_t *emit = &jit->code.emit;
   size_t block_size;
   u32 nextPC;
   int code_region_index;

   if (!g_core_config.jit_no_block_cache
         && jit_blocks_resume(&jit->base.blocks, em_address, jit->base.m_ppc_state->feature_flags))
   {
      return;
   }

   block_size = JIT_CODE_BUFFER_SIZE;

   /* Analyze the block, collect all instructions it is made of (including inlining,
    * if that is enabled), reorder instructions for optimal performance, and join joinable
    * instructions. */
   nextPC = ppc_analyze_block(&jit->base.analyzer, em_address, &jit->base.code_block,
         jit->base.m_code_buffer, block_size);

   if (jit->base.code_block.memory_exception)
   {
      /* Address of instruction could not be translated */
      jit->base.m_ppc_state->npc = nextPC;
      jit->base.m_ppc_state->Exceptions |= EXCEPTION_ISI;
      ppc_check_exceptions(core_system_ppc(jit->base.m_system));
      jiti_update_membase(core_system_jit_interface(jit->base.m_system));
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "ISI exception at %#010x", nextPC);
      return;
   }

   code_region_index = set_emitter_state_to_free_code_region(jit);
   if (code_region_index >= 0)
   {
      u8 *near_start = emit->code;
      u8 *far_start = jit->far_code.emit.code;

      jit_block_t *b = jit_blocks_allocate(&jit->base.blocks, em_address);

      if (do_jit(jit, em_address, b, nextPC))
      {
         /* Code generation succeeded. */

         /* Mark the memory regions that this code block uses as used in the local rangesets. */
         u8 *near_end = emit->code;
         u8 *far_end;

         if (near_start != near_end)
         {
            free_range_set_erase(&jit->regions[code_region_index].free_near, near_start, near_end);
         }
         far_end = jit->far_code.emit.code;
         if (far_start != far_end)
         {
            free_range_set_erase(&jit->regions[code_region_index].free_far, far_start, far_end);
         }

         /* Store the used memory regions in the block so we know what to mark as unused when the
          * block gets invalidated. */
         b->near_begin = near_start;
         b->near_end = near_end;
         b->far_begin = far_start;
         b->far_end = far_end;

         jit_blocks_finalize(&jit->base.blocks, b, jit->base.jo.enableBlocklink,
               &jit->base.code_block, jit->base.m_code_buffer);

         return;
      }
      jit_blocks_abandon(&jit->base.blocks, b);
   }

   if (clear_cache_and_retry_on_failure)
   {
      /* Code generation failed due to not enough free space in either the near or far code regions.
       * Clear the entire JIT cache and retry. */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "flushing code caches, please report if this happens a lot");
      jit_arm64_clear_cache(&jit->base);
      try_compile(jit, em_address, false);
      return;
   }

   /* With the whole cache free this block does not fit: it runs without being compiled. What the
    * map has is of the code given up. */
   arm64_fastmem_sites_clear(&jit->fastmem_sites);
   jit_base_interpret_block(&jit->base, em_address);
}

static void try_compile(jit_arm64_t *jit, u32 em_address, bool clear_cache_and_retry_on_failure)
{
   if (g_core_config.jit_no_block_cache)
      jit_arm64_clear_cache(&jit->base);
   free_ranges(jit);

   common_jit_page_write_enable_execute_disable(jit->code.region);
   compile_writing_pages(jit, em_address, clear_cache_and_retry_on_failure);
   common_jit_page_write_disable_execute_enable(jit->code.region);
}

void jit_arm64_compile(jit_base_t *base, u32 em_address)
{
   if (em_address == base->m_no_space_address)
      jit_base_interpret_block(base, em_address);
   else
      try_compile((jit_arm64_t *)base, em_address, true);
}
