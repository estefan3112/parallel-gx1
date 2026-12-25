/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the CPU cores that compile blocks start with, the cached interpreter included */

#ifndef CORE_POWERPC_JITCOMMON_JIT_BASE_H
#define CORE_POWERPC_JITCOMMON_JIT_BASE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/AddressSet.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#if defined(_M_X86_64)
#include "Common/x64Emitter.h"
#elif defined(_M_ARM_64)
#include "Common/Arm64Emitter.h"
#endif
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* Use these to control the instruction selection
 * #define INSTRUCTION_START FallBackToInterpreter(inst); return; */
#define INSTRUCTION_START

#define FALLBACK_IF(cond) \
   do \
   { \
      if (cond) \
      { \
         FallBackToInterpreter(inst); \
         return; \
      } \
   } while (0)

#define JITDISABLE(setting) FALLBACK_IF(bJITOff || setting)

/* The host stack the guest's unreturned calls may keep */
#define JIT_BLR_STACK_BUDGET (64 * 1024)

/* The instructions of a block, at most */
#define JIT_CODE_BUFFER_SIZE 32000

RETRO_BEGIN_DECLS

/* Where the carry is as an instruction is compiled */
enum jit_carry
{
   JIT_CARRY_IN_PPC_STATE,
#if defined(_M_X86_64)
   JIT_CARRY_IN_HOST_INVERTED,
#elif defined(_M_ARM_64)
   JIT_CARRY_TRUE,
   JIT_CARRY_FALSE,
#endif
   JIT_CARRY_IN_HOST
};

/* The code made for running blocks, until the state is not CPU_STATE_RUNNING */
typedef void (*CompiledCode)(void);

typedef struct jit_options
{
   bool enableBlocklink;
   bool optimizeGatherPipe;
   bool accurateSinglePrecision;
   bool fastmem;
   bool fastmem_arena;
   bool memcheck;
   bool fp_exceptions;
   bool div_by_zero_exceptions;
} jit_options_t;

typedef struct jit_state
{
   u32 compilerPC;
   u32 blockStart;
   int instructionsLeft;
   u32 downcountAmount;
   u32 numLoadStoreInst;
   u32 numFloatingPointInst;
   /* If this is set, we need to generate an exception handler for the fastmem load. */
   u8 *fastmemLoadStore;
   /* If this is set, a load or store already prepared a jump to the exception handler for us,
    * so just fixup that branch instead of testing for a DSI again. */
   bool fixupExceptionHandler;
#if defined(_M_X86_64)
   x64_fixup_branch_t exceptionHandler;
#endif

   bool assumeNoPairedQuantize;
   u8 constantGqrValid;
   u32 constantGqr[8];
   bool firstFPInstructionFound;
   bool isLastInstruction;
   int skipInstructions;
   enum jit_carry carryFlag;

   bool generatingTrampoline;
   u8 *trampolineExceptionHandler;

   bool mustCheckFifo;
   u32 fifoBytesSinceCheck;

   ppc_code_op_t *op;
   u32 fpr_is_store_safe;

   jit_block_t *curBlock;

   /* made with the JIT, so adding an address while running allocates nothing */
   address_set_t fifoWriteAddresses;
   address_set_t pairedQuantizeAddresses;
   address_set_t noSpeculativeConstantsAddresses;
} jit_state_t;

typedef struct jit_base
{
   cpu_core_t core; /* first: the core it is */

   jit_options_t jo;
   jit_state_t js;

   ppc_code_block_t code_block;
   ppc_code_op_t *m_code_buffer; /* JIT_CODE_BUFFER_SIZE of them */
   ppc_analyzer_t analyzer;

   size_t m_registered_config_callback_id;
   bool bJITOff;
   bool bJITLoadStoreOff;
   bool bJITLoadStorelXzOff;
   bool bJITLoadStorelwzOff;
   bool bJITLoadStorelbzxOff;
   bool bJITLoadStoreFloatingOff;
   bool bJITLoadStorePairedOff;
   bool bJITFloatingPointOff;
   bool bJITIntegerOff;
   bool bJITPairedOff;
   bool bJITSystemRegistersOff;
   bool bJITBranchOff;
   bool bJITRegisterCacheOff;
   bool m_enable_branch_following;
   bool m_enable_float_exceptions;
   bool m_enable_div_by_zero_exceptions;
   bool m_low_dcbz_hack;
   bool m_fprf;
   bool m_accurate_nans;
   bool m_accurate_fmadds;
   bool m_fastmem_enabled;
   bool m_page_table_fastmem_enabled;
   bool m_accurate_cpu_cache_enabled;

   bool m_enable_blr_optimization;
   /* Each call checks the budget: the stack is the frontend's */
   bool m_check_blr_stack;

   /* The last block that did not fit in an empty code cache, which is not tried again; no block is
    * at the initial value. */
   u32 m_no_space_address;

   core_system_t *m_system;
   ppc_state_t *m_ppc_state;
   mmu_t *m_mmu;
   symbol_db_t *m_ppc_symbol_db;

   /* The JIT's own, which its exits go through; NULL for the cached interpreter */
   const CommonAsmRoutinesBase *routines;
#if defined(_M_ARM_64)
   /* What it writes code with, whose writable_region_diff holds for all of it */
   const arm64_emitter_t *code_emitter;
#endif

   jit_block_cache_t blocks;
} jit_base_t;

/* The JIT is responsible for calling jit_base_refresh_config when it is initialized or cleared */
void jit_base_construct(jit_base_t *jit, core_system_t *system, enum cpu_core_kind kind);
void jit_base_destroy(jit_base_t *jit);

void jit_base_refresh_config(jit_base_t *jit);
void jit_base_init_fastmem_arena(jit_base_t *jit);
void jit_base_init_blr_optimization(jit_base_t *jit);
bool jit_base_can_merge_next_instructions(const jit_base_t *jit, int count);
bool jit_base_should_handle_fp_exception(const jit_base_t *jit, const ppc_code_op_t *op);

static INLINE bool jit_base_wants_page_table_mappings(const jit_base_t *jit)
{
   return jit->jo.fastmem && jit->m_page_table_fastmem_enabled;
}

/* Runs the block at the PC, this address, on the interpreter, for one there is no code space for.
 * The caller's dispatcher checks the downcount after. */
void jit_base_interpret_block(jit_base_t *jit, u32 em_address);

/* Called by the JITs' code: the entry of the block at the PC, NULL without one, and a compile */
const u8 *jit_base_dispatch(jit_base_t *jit);
void jit_base_compile(jit_base_t *jit, u32 em_address);

/* ---- Each JIT's own part */

jit_base_t *cached_interp_create(core_system_t *system);
void cached_interp_destroy(jit_base_t *jit);
void cached_interp_init(jit_base_t *jit);
void cached_interp_shutdown(jit_base_t *jit);
void cached_interp_clear_cache(jit_base_t *jit);
void cached_interp_run(jit_base_t *jit);
void cached_interp_single_step(jit_base_t *jit);
void cached_interp_compile(jit_base_t *jit, u32 em_address);
void cached_interp_write_destroyed(const jit_block_t *block);

#if defined(_M_X86_64)
jit_base_t *jit64_create(core_system_t *system);
void jit64_destroy(jit_base_t *jit);
void jit64_init(jit_base_t *jit);
void jit64_shutdown(jit_base_t *jit);
void jit64_clear_cache(jit_base_t *jit);
void jit64_run(jit_base_t *jit);
void jit64_single_step(jit_base_t *jit);
void jit64_compile(jit_base_t *jit, u32 em_address);
/* context: an SContext */
bool jit64_handle_fault(jit_base_t *jit, uintptr_t access_address, void *context);
/* The game mapped pages: the accesses sent to their slow path by a page it had yet to map are
 * fast again (one that faults again goes back to the slow path) */
void jit64_restore_fastmem_accesses(jit_base_t *jit);

/* The exit made to go to dest, or for NULL to the dispatcher */
void jit64_write_link(const jit_base_t *jit, const jit_exit_t *exit, const jit_block_t *dest);
void jit64_write_destroyed(const jit_block_t *block);
/* The entry sent to the dispatcher, and as it was again */
void jit64_write_close_entry(const jit_base_t *jit, jit_block_t *block);
void jit64_write_open_entry(const jit_block_t *block);
#endif

#if defined(_M_ARM_64)
jit_base_t *jit_arm64_create(core_system_t *system);
void jit_arm64_destroy(jit_base_t *jit);
void jit_arm64_init(jit_base_t *jit);
void jit_arm64_shutdown(jit_base_t *jit);
void jit_arm64_clear_cache(jit_base_t *jit);
void jit_arm64_run(jit_base_t *jit);
void jit_arm64_single_step(jit_base_t *jit);
void jit_arm64_compile(jit_base_t *jit, u32 em_address);
bool jit_arm64_handle_fault(jit_base_t *jit, uintptr_t access_address, void *context);

/* What an exit takes, whatever it goes to, and where in it a call's BL is */
#define JIT_ARM64_LINK_SIZE (3 * sizeof(u32))
#define JIT_ARM64_LINK_BL_OFFSET (JIT_ARM64_LINK_SIZE - sizeof(u32))
/* An exit to dest, or for NULL to the dispatcher: where emit is, and over one written before */
void jit_arm64_emit_link(const jit_base_t *jit, arm64_emitter_t *emit, const jit_exit_t *exit,
      const jit_block_t *dest);
void jit_arm64_write_link(const jit_base_t *jit, const jit_exit_t *exit, const jit_block_t *dest);
void jit_arm64_write_destroyed(const jit_base_t *jit, const jit_block_t *block);
#endif

RETRO_END_DECLS

#endif
