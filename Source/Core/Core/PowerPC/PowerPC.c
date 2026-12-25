/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/PowerPC.h"

#include "Common/FPURoundMode.h"
#include "Common/FloatUtils.h"
#include "Common/Logging/LogManager.h"
#include "Common/PointerWrap.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"

/* What a build is refused for: the state's layout is part of the JITs' code */
typedef char ppc_ps_is_two_doubles[sizeof(ppc_ps_t) == 16 ? 1 : -1];
typedef char ppc_feature_flags_are_msr_bits[
   MSR_DR_SHIFT == 4 && MSR_IR_SHIFT == 5 && FEATURE_FLAG_MSR_DR == 1 && FEATURE_FLAG_MSR_IR == 2
      ? 1 : -1];
typedef char ppc_spr_is_aligned[offsetof(ppc_state_t, spr) % 8 == 0 ? 1 : -1];
#ifdef _M_X86_64
typedef char ppc_state_top_fits[
   offsetof(ppc_state_t, above_fits_in_first_0x100) <= 0x100 ? 1 : -1];
#endif

/* The MSR bits an exception keeps in SRR1, and those it clears. Clearing 0x04FF36 also clears ME
 * (only for machine check exception). */
#define EXCEPTION_SRR1_MASK 0x87c0ffffu
#define EXCEPTION_MSR_CLEARED 0x04ef36u

#define CR_VALUE(so, eq, gt, lt) \
   (UINT64_C(0x100000000) | (u64)(so) << PPC_CR_EMU_SO_BIT | (u64)!(eq) | (u64)!(gt) << 63 \
      | (u64)(lt) << PPC_CR_EMU_LT_BIT)

const u64 ppc_cr_table[16] = {
   CR_VALUE(0, 0, 0, 0), CR_VALUE(1, 0, 0, 0), CR_VALUE(0, 1, 0, 0), CR_VALUE(1, 1, 0, 0),
   CR_VALUE(0, 0, 1, 0), CR_VALUE(1, 0, 1, 0), CR_VALUE(0, 1, 1, 0), CR_VALUE(1, 1, 1, 0),
   CR_VALUE(0, 0, 0, 1), CR_VALUE(1, 0, 0, 1), CR_VALUE(0, 1, 0, 1), CR_VALUE(1, 1, 0, 1),
   CR_VALUE(0, 0, 1, 1), CR_VALUE(1, 0, 1, 1), CR_VALUE(0, 1, 1, 1), CR_VALUE(1, 1, 1, 1)
};

/* ---- The registers */

u32 ppc_cr(const ppc_state_t *ppc_state)
{
   u32 cr = 0;
   u32 i;
   for (i = 0; i < 8; i++)
      cr = cr << 4 | ppc_cr_field(ppc_state, i);
   return cr;
}

void ppc_set_cr(ppc_state_t *ppc_state, u32 cr)
{
   u32 i;
   for (i = 0; i < 8; i++)
      ppc_set_cr_field(ppc_state, i, cr >> (28 - i * 4) & 0xf);
}

void ppc_update_fprf_double(ppc_state_t *ppc_state, double value)
{
   ppc_state->fpscr.FPRF = common_classify_double(value);
}

void ppc_update_fprf_single(ppc_state_t *ppc_state, float value)
{
   ppc_state->fpscr.FPRF = common_classify_float(value);
}

void ppc_rounding_mode_updated(const ppc_state_t *ppc_state)
{
   common_fpu_set_simd_mode(ppc_state->fpscr.RN, ppc_state->fpscr.NI);
}

/* What of the MSR and the performance monitor the JITs compile for */
static void update_feature_flags(ppc_state_t *ppc_state, bool perfmon)
{
   ppc_state->feature_flags = (ppc_state->msr.Hex >> MSR_DR_SHIFT & 3)
      | (perfmon ? FEATURE_FLAG_PERFMON : 0);
}

void ppc_mmcr_updated(ppc_state_t *ppc_state)
{
   update_feature_flags(ppc_state, ppc_state->spr[SPR_MMCR0] || ppc_state->spr[SPR_MMCR1]);
}

void ppc_msr_updated(power_pc_t *ppc)
{
   ppc_state_t *const state = &ppc->ppc_state;
   update_feature_flags(state, (state->feature_flags & FEATURE_FLAG_PERFMON) != 0);
   if (state->msr.DR && state->pagetable_update_pending)
      mmu_page_table_updated(core_system_mmu(ppc->system));
   jiti_update_membase(core_system_jit_interface(ppc->system));
}

void ppc_update_performance_monitor(u32 cycles, u32 num_load_stores, u32 num_fp_inst,
      ppc_state_t *ppc_state)
{
   const UReg_MMCR0 mmcr0 = MMCR0(*ppc_state);
   const UReg_MMCR1 mmcr1 = MMCR1(*ppc_state);
   u32 *const spr         = ppc_state->spr;

   /* 1 counts the processor's cycles */
   if (mmcr0.PMC1SELECT == 1)
      spr[SPR_PMC1] += cycles;

   if (mmcr0.PMC2SELECT == 1)
      spr[SPR_PMC2] += cycles;
   else if (mmcr0.PMC2SELECT == 11) /* Number of loads and stores completed */
      spr[SPR_PMC2] += num_load_stores;

   if (mmcr1.PMC3SELECT == 1)
      spr[SPR_PMC3] += cycles;
   else if (mmcr1.PMC3SELECT == 11) /* Number of FPU instructions completed */
      spr[SPR_PMC3] += num_fp_inst;

   if (mmcr1.PMC4SELECT == 1)
      spr[SPR_PMC4] += cycles;

   if (       (mmcr0.PMC1INTCONTROL && spr[SPR_PMC1] >> 31)
         || (mmcr0.PMCINTCONTROL
               && (spr[SPR_PMC2] | spr[SPR_PMC3] | spr[SPR_PMC4]) >> 31))
      ppc_state->Exceptions |= EXCEPTION_PERFORMANCE_MONITOR;
}

/* ---- The CPU */

void ppc_construct(power_pc_t *ppc, core_system_t *system)
{
   u32 i, j;

   ppc_tables_init();
   memset(ppc, 0, sizeof(*ppc));
   for (i = 0; i < PPC_NUM_TLBS; i++)
   {
      for (j = 0; j < PPC_TLB_SIZE / PPC_TLB_WAYS; j++)
         memset(ppc->ppc_state.tlb[i][j].tag, 0xff, sizeof(ppc->ppc_state.tlb[i][j].tag));
   }
   ppc->mode                          = PPC_CORE_MODE_INTERPRETER;
   ppc->registered_config_callback_id = COMMON_CONFIG_NO_CALLBACK;
   ppc->system                        = system;
   ppc_icache_construct(&ppc->ppc_state.iCache);
   ppc_cache_construct(&ppc->ppc_state.dCache);
   symbol_db_init(&ppc->symbol_db);
}

void ppc_destroy(power_pc_t *ppc)
{
   ppc_icache_destroy(&ppc->ppc_state.iCache);
   ppc_cache_destroy(&ppc->ppc_state.dCache);
   symbol_db_deinit(&ppc->symbol_db);
}

/* What the BAT tables are made of: the eight pairs of each kind, and HID4's SBE */
static void get_bats(const ppc_state_t *ppc_state, u32 bats[2 * 16 + 1])
{
   memcpy(bats, &ppc_state->spr[SPR_IBAT0U], 16 * sizeof(u32));
   memcpy(bats + 16, &ppc_state->spr[SPR_IBAT4U], 16 * sizeof(u32));
   bats[32] = ppc_state->spr[SPR_HID4];
}

void ppc_do_state(power_pc_t *ppc, pointer_wrap_t *p)
{
   memory_manager_t *const memory = core_system_memory(ppc->system);
   mmu_t *const mmu               = core_system_mmu(ppc->system);
   ppc_state_t *const state       = &ppc->ppc_state;
   u32 old_sr[16];
   u32 old_bats[2 * 16 + 1];

   memcpy(old_sr, state->sr, sizeof(old_sr));
   get_bats(state, old_bats);

   pointer_wrap_do(p, state->gpr, sizeof(state->gpr));
   POINTER_WRAP_DO(p, state->pc);
   POINTER_WRAP_DO(p, state->npc);
   pointer_wrap_do(p, state->cr, sizeof(state->cr));
   POINTER_WRAP_DO(p, state->msr);
   POINTER_WRAP_DO(p, state->fpscr);
   POINTER_WRAP_DO(p, state->Exceptions);
   POINTER_WRAP_DO(p, state->downcount);
   POINTER_WRAP_DO(p, state->xer_ca);
   POINTER_WRAP_DO(p, state->xer_so_ov);
   POINTER_WRAP_DO(p, state->xer_stringctrl);
   pointer_wrap_do(p, state->ps, sizeof(state->ps));
   pointer_wrap_do(p, state->sr, sizeof(state->sr));
   pointer_wrap_do(p, state->spr, sizeof(state->spr));
   pointer_wrap_do(p, state->tlb, sizeof(state->tlb));
   POINTER_WRAP_DO(p, state->pagetable_base);
   POINTER_WRAP_DO(p, state->pagetable_mask);
   pointer_wrap_do_bool(p, &state->pagetable_update_pending);

   pointer_wrap_do_bool(p, &state->reserve);
   POINTER_WRAP_DO(p, state->reserve_address);

   ppc_cache_do_state(&state->iCache.cache, memory, p);
   ppc_cache_do_state(&state->dCache, memory, p);

   if (pointer_wrap_is_read(p))
   {
      u32 bats[2 * 16 + 1];
      bool bats_changed;

      mmu_do_state(mmu, p, memcmp(old_sr, state->sr, sizeof(old_sr)) != 0);

      if (!state->m_enable_dcache)
      {
         common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "Flushing data cache");
         ppc_cache_flush_all(&state->dCache, memory);
      }

      ppc_rounding_mode_updated(state);
      ppc_mmcr_updated(state);

      /* the JIT's blocks were compiled with the BAT mapping: they go where a loaded state has
       * another, and are only suspended (jiti_do_state) where it has the same */
      get_bats(state, bats);
      bats_changed = memcmp(old_bats, bats, sizeof(old_bats)) != 0;
      mmu_ibat_updated(mmu, bats_changed);
      mmu_dbat_updated(mmu, bats_changed);
   }
   else
      mmu_do_state(mmu, p, false);

   jiti_do_state(core_system_jit_interface(ppc->system), p);
}

static void reset_registers(power_pc_t *ppc)
{
   system_timers_t *const timers = core_system_timers(ppc->system);
   mmu_t *const mmu              = core_system_mmu(ppc->system);
   ppc_state_t *const state      = &ppc->ppc_state;
   u32 i;

   memset(state->ps, 0, sizeof(state->ps));
   memset(state->sr, 0, sizeof(state->sr));
   memset(state->gpr, 0, sizeof(state->gpr));
   memset(state->spr, 0, sizeof(state->spr));

   /* Gamecube:
    * 0x00080200 = lonestar 2.0
    * 0x00088202 = lonestar 2.2
    * 0x70000100 = gekko 1.0
    * 0x00080100 = gekko 2.0
    * 0x00083203 = gekko 2.3a
    * 0x00083213 = gekko 2.3b
    * 0x00083204 = gekko 2.4
    * 0x00083214 = gekko 2.4e (8SE) - retail HW2
    * Wii:
    * 0x00087102 = broadway retail hw */
   state->spr[SPR_PVR]    = core_system_is_wii() ? 0x00087102 : 0x00083214;
   state->spr[SPR_HID1]   = 0x80000000; /* We're running at 3x the bus clock */
   state->spr[SPR_ECID_U] = 0x0d96e200;
   state->spr[SPR_ECID_M] = 0x1840c00d;
   state->spr[SPR_ECID_L] = 0x82bb08e8;

   state->fpscr.Hex       = 0;
   state->pc              = 0;
   state->npc             = 0;
   state->Exceptions      = 0;
   state->reserve         = false;
   state->reserve_address = 0;
   for (i = 0; i < 8; i++)
      state->cr[i] = UINT64_C(0x8000000000000001);
   ppc_set_xer(state, 0);

   mmu_dbat_updated(mmu, true);
   mmu_ibat_updated(mmu, true);

   ppc_write_full_time_base_value(ppc, 0);
   st_time_base_set(timers);

   /* MSR should be 0x40, but we don't emulate BS1, so it would never be turned off :} */
   state->msr.Hex      = 0;
   state->spr[SPR_DEC] = 0xffffffff;
   st_decrementer_set(timers);

   ppc_rounding_mode_updated(state);
   ppc_mmcr_updated(state);
}

void ppc_reset(power_pc_t *ppc)
{
   ppc_state_t *const state       = &ppc->ppc_state;
   memory_manager_t *const memory = core_system_memory(ppc->system);
   u32 i, j;

   state->pagetable_base           = 0;
   state->pagetable_mask           = 0;
   state->pagetable_update_pending = false;
   memset(state->tlb, 0, sizeof(state->tlb));
   for (i = 0; i < PPC_NUM_TLBS; i++)
   {
      for (j = 0; j < PPC_TLB_SIZE / PPC_TLB_WAYS; j++)
         memset(state->tlb[i][j].tag, 0xff, sizeof(state->tlb[i][j].tag));
   }

   reset_registers(ppc);
   ppc_icache_reset(&state->iCache, memory, core_system_jit_interface(ppc->system));
   ppc_cache_reset(&state->dCache, memory);
   mmu_reset(core_system_mmu(ppc->system));
}

static void refresh_config(void *user)
{
   power_pc_t *const ppc  = (power_pc_t*)user;
   const bool was_enabled = ppc->ppc_state.m_enable_dcache;

   ppc->ppc_state.m_enable_dcache = config_get_bool(&MAIN_ACCURATE_CPU_CACHE);
   if (was_enabled && !ppc->ppc_state.m_enable_dcache)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__, "Flushing data cache");
      ppc_cache_flush_all(&ppc->ppc_state.dCache, core_system_memory(ppc->system));
   }
}

static void init_cpu_core(power_pc_t *ppc, enum cpu_core_kind cpu_core)
{
   jit_interface_t *const jit       = core_system_jit_interface(ppc->system);
   /* it is used on boot too */
   interpreter_t *const interpreter = core_system_interpreter(ppc->system);
   interp_init(interpreter);

   if (cpu_core == CPU_CORE_INTERPRETER)
      ppc->cpu_core_base = &interpreter->base;
   else
   {
      ppc->cpu_core_base = jiti_init_core(jit, cpu_core);
      if (!ppc->cpu_core_base) /* Handle Situations where JIT core isn't available */
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "CPU core %d not available. Falling back to default.", (int)cpu_core);
         ppc->cpu_core_base = jiti_init_core(jit, CPU_CORE_PLATFORM_DEFAULT);
      }
   }
   ppc->mode = ppc->cpu_core_base == &interpreter->base ? PPC_CORE_MODE_INTERPRETER
      : PPC_CORE_MODE_JIT;
}

void ppc_init(power_pc_t *ppc, enum cpu_core_kind cpu_core)
{
   memory_manager_t *const memory = core_system_memory(ppc->system);

   ppc->registered_config_callback_id = cpu_config_add_callback(refresh_config, ppc);
   refresh_config(ppc);

   ppc_reset(ppc);

   init_cpu_core(ppc, cpu_core);
   ppc_icache_init(&ppc->ppc_state.iCache, memory);
   ppc_cache_init(&ppc->ppc_state.dCache, memory);
}

void ppc_shutdown(power_pc_t *ppc)
{
   cpu_config_remove_callback(ppc->registered_config_callback_id);
   ppc_inject_external_cpu_core(ppc, NULL);
   jiti_shutdown(core_system_jit_interface(ppc->system));
   interp_shutdown(core_system_interpreter(ppc->system));
   ppc->cpu_core_base = NULL;
}

void ppc_invalidate_instruction(power_pc_t *ppc, u32 address)
{
   ppc_icache_invalidate(&ppc->ppc_state.iCache, core_system_memory(ppc->system),
         core_system_jit_interface(ppc->system), address);
}

void ppc_invalidate_instructions(power_pc_t *ppc)
{
   ppc_icache_reset(&ppc->ppc_state.iCache, core_system_memory(ppc->system),
         core_system_jit_interface(ppc->system));
}

enum ppc_core_mode ppc_mode(const power_pc_t *ppc)
{
   return ppc->cpu_core_base_is_injected ? PPC_CORE_MODE_INTERPRETER : ppc->mode;
}

static void apply_mode(power_pc_t *ppc)
{
   /* A JIT's cache will refill itself. There is none if none is active on the host. */
   ppc->cpu_core_base = ppc->mode == PPC_CORE_MODE_JIT
      ? jiti_core(core_system_jit_interface(ppc->system)) : NULL;
   if (!ppc->cpu_core_base)
      ppc->cpu_core_base = &core_system_interpreter(ppc->system)->base;
}

void ppc_set_mode(power_pc_t *ppc, enum ppc_core_mode new_mode)
{
   if (new_mode == ppc->mode)
      return;
   ppc->mode = new_mode;
   /* If we're using an external CPU core implementation then don't do anything. */
   if (!ppc->cpu_core_base_is_injected)
      apply_mode(ppc);
}

void ppc_inject_external_cpu_core(power_pc_t *ppc, cpu_core_t *core)
{
   if (ppc->cpu_core_base_is_injected)
      cpu_core_shutdown(ppc->cpu_core_base);

   if (core)
   {
      cpu_core_init(core);
      ppc->cpu_core_base             = core;
      ppc->cpu_core_base_is_injected = true;
   }
   else if (ppc->cpu_core_base_is_injected)
   {
      ppc->cpu_core_base_is_injected = false;
      apply_mode(ppc);
   }
}

void ppc_single_step(power_pc_t *ppc)
{
   cpu_core_single_step(ppc->cpu_core_base);
}

void ppc_run_loop(power_pc_t *ppc)
{
   cpu_core_run(ppc->cpu_core_base);
}

/* TL comes first, and the host is little endian */
u64 ppc_read_full_time_base_value(const power_pc_t *ppc)
{
   u64 value;
   memcpy(&value, &TL(ppc->ppc_state), sizeof(value));
   return value;
}

void ppc_write_full_time_base_value(power_pc_t *ppc, u64 value)
{
   memcpy(&TL(ppc->ppc_state), &value, sizeof(value));
}

/* ---- Exceptions */

/* Goes on at the exception's vector, from where it is to return to; srr1 is what of SRR1 is not
 * the MSR's */
static void enter_exception(power_pc_t *ppc, u32 exception, u32 vector, u32 return_address,
      u32 srr1)
{
   ppc_state_t *const state = &ppc->ppc_state;

   if (COMMON_LOG_HAS_DEBUG)
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Exception %08x, PC=%08x", (unsigned)exception, (unsigned)state->pc);

   SRR0(*state)       = return_address;
   SRR1(*state)       = (state->msr.Hex & EXCEPTION_SRR1_MASK) | srr1;
   state->msr.LE      = state->msr.ILE;
   state->msr.Hex    &= ~EXCEPTION_MSR_CLEARED;
   state->pc          = vector;
   state->npc         = vector;
   state->Exceptions &= ~exception;
   ppc_msr_updated(ppc);
}

/* TODO(delroth): Exception priority is completely wrong here: depending on
 * the instruction class, exceptions should be executed in a given order,
 * which is very different from the one arbitrarily chosen here. See 6.1.5
 * in 6xx_pem.pdf. */
void ppc_check_exceptions(power_pc_t *ppc)
{
   ppc_state_t *const state = &ppc->ppc_state;
   const u32 exceptions     = state->Exceptions;

   if (exceptions & EXCEPTION_ISI) /* Page fault occurred */
      enter_exception(ppc, EXCEPTION_ISI, 0x400, state->npc, 1u << 30);
   else if (exceptions & EXCEPTION_PROGRAM) /* SRR1 was partially set where it was generated */
      enter_exception(ppc, EXCEPTION_PROGRAM, 0x700, state->pc, SRR1(*state));
   else if (exceptions & EXCEPTION_SYSCALL)
      enter_exception(ppc, EXCEPTION_SYSCALL, 0xc00, state->npc, 0);
   else if (exceptions & EXCEPTION_FPU_UNAVAILABLE)
   {
      /* This happens a lot - GameCube OS uses deferred FPU context switching.
       * It re-executes the instruction. */
      enter_exception(ppc, EXCEPTION_FPU_UNAVAILABLE, 0x800, state->pc, 0);
   }
   else if (exceptions & EXCEPTION_FAKE_MEMCHECK_HIT)
   {
      state->Exceptions &= ~(u32)(EXCEPTION_DSI | EXCEPTION_FAKE_MEMCHECK_HIT);
      ppc_msr_updated(ppc);
   }
   else if (exceptions & EXCEPTION_DSI) /* DSISR and DAR were set where it was generated */
      enter_exception(ppc, EXCEPTION_DSI, 0x300, state->pc, 0);
   else if (exceptions & EXCEPTION_ALIGNMENT) /* TODO crazy amount of DSISR options to check out */
      enter_exception(ppc, EXCEPTION_ALIGNMENT, 0x600, state->pc, 0);
   else
      ppc_check_external_exceptions(ppc);
}

void ppc_check_external_exceptions(power_pc_t *ppc)
{
   const ppc_state_t *const state = &ppc->ppc_state;
   const u32 exceptions           = state->Exceptions;

   /* Handling is delayed until MSR.EE=1. */
   if (exceptions == 0 || !state->msr.EE)
      return;

   if (exceptions & EXCEPTION_EXTERNAL_INT)
      enter_exception(ppc, EXCEPTION_EXTERNAL_INT, 0x500, state->npc, 0);
   else if (exceptions & EXCEPTION_PERFORMANCE_MONITOR)
      enter_exception(ppc, EXCEPTION_PERFORMANCE_MONITOR, 0xf00, state->npc, 0);
   else if (exceptions & EXCEPTION_DECREMENTER)
      enter_exception(ppc, EXCEPTION_DECREMENTER, 0x900, state->npc, 0);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Unknown EXTERNAL INTERRUPT exception: Exceptions == %08x", (unsigned)exceptions);
}
