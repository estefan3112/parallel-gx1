// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/PowerPC.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/FPURoundMode.h"
#include "Common/FloatUtils.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/SystemTimers.h"
#include "Core/Host.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/System.h"
#include "Core/SystemC.h"

namespace PowerPC
{
double PairedSingle::PS0AsDouble() const
{
  return std::bit_cast<double>(ps0);
}

double PairedSingle::PS1AsDouble() const
{
  return std::bit_cast<double>(ps1);
}

void PairedSingle::SetPS0(double value)
{
  ps0 = std::bit_cast<u64>(value);
}

void PairedSingle::SetPS1(double value)
{
  ps1 = std::bit_cast<u64>(value);
}

static void InvalidateCacheThreadSafe(Core::System& system, u64 userdata, s64 cyclesLate)
{
  ppc_icache_invalidate(&system.GetPPCState().iCache, system.GetMemory(), system.GetJitInterface(),
                        static_cast<u32>(userdata));
}

void UpdatePerformanceMonitor(u32 cycles, u32 num_load_stores, u32 num_fp_inst,
                              PowerPCState& ppc_state)
{
  switch (MMCR0(ppc_state).PMC1SELECT)
  {
  case 0:  // No change
    break;
  case 1:  // Processor cycles
    ppc_state.spr[SPR_PMC1] += cycles;
    break;
  default:
    break;
  }

  switch (MMCR0(ppc_state).PMC2SELECT)
  {
  case 0:  // No change
    break;
  case 1:  // Processor cycles
    ppc_state.spr[SPR_PMC2] += cycles;
    break;
  case 11:  // Number of loads and stores completed
    ppc_state.spr[SPR_PMC2] += num_load_stores;
    break;
  default:
    break;
  }

  switch (MMCR1(ppc_state).PMC3SELECT)
  {
  case 0:  // No change
    break;
  case 1:  // Processor cycles
    ppc_state.spr[SPR_PMC3] += cycles;
    break;
  case 11:  // Number of FPU instructions completed
    ppc_state.spr[SPR_PMC3] += num_fp_inst;
    break;
  default:
    break;
  }

  switch (MMCR1(ppc_state).PMC4SELECT)
  {
  case 0:  // No change
    break;
  case 1:  // Processor cycles
    ppc_state.spr[SPR_PMC4] += cycles;
    break;
  default:
    break;
  }

  if ((MMCR0(ppc_state).PMC1INTCONTROL && (ppc_state.spr[SPR_PMC1] & 0x80000000) != 0) ||
      (MMCR0(ppc_state).PMCINTCONTROL && (ppc_state.spr[SPR_PMC2] & 0x80000000) != 0) ||
      (MMCR0(ppc_state).PMCINTCONTROL && (ppc_state.spr[SPR_PMC3] & 0x80000000) != 0) ||
      (MMCR0(ppc_state).PMCINTCONTROL && (ppc_state.spr[SPR_PMC4] & 0x80000000) != 0))
  {
    ppc_state.Exceptions |= EXCEPTION_PERFORMANCE_MONITOR;
  }
}

// FPSCR update functions

void PowerPCState::UpdateFPRFDouble(double dvalue)
{
  fpscr.FPRF = common_classify_double(dvalue);
}

void PowerPCState::UpdateFPRFSingle(float fvalue)
{
  fpscr.FPRF = common_classify_float(fvalue);
}

void RoundingModeUpdated(PowerPCState& ppc_state)
{
  // The rounding mode is separate for each thread, so this must run on the CPU thread
  ASSERT(core_is_cpu_thread());

  common_fpu_set_simd_mode(ppc_state.fpscr.RN, ppc_state.fpscr.NI);
}

void MMCRUpdated(PowerPCState& ppc_state)
{
  const bool perfmon = ppc_state.spr[SPR_MMCR0] || ppc_state.spr[SPR_MMCR1];
  ppc_state.feature_flags = static_cast<CPUEmuFeatureFlags>(
      (ppc_state.feature_flags & ~FEATURE_FLAG_PERFMON) | (perfmon ? FEATURE_FLAG_PERFMON : 0));
}

void RecalculateAllFeatureFlags(PowerPCState& ppc_state)
{
  static_assert(MSR_DR_SHIFT == 4);
  static_assert(MSR_IR_SHIFT == 5);
  static_assert(FEATURE_FLAG_MSR_DR == 1 << 0);
  static_assert(FEATURE_FLAG_MSR_IR == 1 << 1);

  const bool perfmon = ppc_state.spr[SPR_MMCR0] || ppc_state.spr[SPR_MMCR1];
  ppc_state.feature_flags = static_cast<CPUEmuFeatureFlags>(((ppc_state.msr.Hex >> 4) & 0x3) |
                                                            (perfmon ? FEATURE_FLAG_PERFMON : 0));
}

}  // namespace PowerPC

using namespace PowerPC;

static void ppc_reset_registers(power_pc_t* ppc);
static void ppc_initialize_cpu_core(power_pc_t* ppc, enum cpu_core_kind cpu_core);
static void ppc_refresh_config(power_pc_t* ppc);
static void ppc_apply_mode(power_pc_t* ppc);

void ppc_construct(power_pc_t* ppc, Core::System* system)
{
  ppc->cpu_core_base = NULL;
  ppc->cpu_core_base_is_injected = false;
  ppc->mode = PPC_CORE_MODE_INTERPRETER;
  ppc->invalidate_cache_thread_safe = NULL;
  ppc->system = system;
  ppc_icache_construct(&ppc->ppc_state.iCache);
  ppc_cache_construct(&ppc->ppc_state.dCache);
  symbol_db_init(&ppc->symbol_db);
}

void ppc_destroy(power_pc_t* ppc)
{
  ppc_icache_destroy(&ppc->ppc_state.iCache);
  ppc_cache_destroy(&ppc->ppc_state.dCache);
  symbol_db_deinit(&ppc->symbol_db);
}

void ppc_do_state(power_pc_t* ppc, pointer_wrap_t* p)
{
  // some of this code has been disabled, because
  // it changes registers even in Mode::Measure (which is suspicious and seems like it could cause
  // desyncs)
  // and because the values it's changing have been added to CoreTiming::DoState, so it might
  // conflict to mess with them here.

  // ppc->ppc_state.spr[SPR_DEC] = SystemTimers::GetFakeDecrementer();
  // *((u64 *)&TL(ppc->ppc_state)) = SystemTimers::GetFakeTimeBase(); //works since we are little
  // endian and TL comes first :)

  u32 old_sr[16];
  memcpy(old_sr, ppc->ppc_state.sr, sizeof(old_sr));
  /* what the BAT tables are made of: the eight pairs of each kind, and HID4's SBE */
  u32 old_bats[2 * 16 + 1];
  memcpy(old_bats, &ppc->ppc_state.spr[SPR_IBAT0U], 16 * sizeof(u32));
  memcpy(old_bats + 16, &ppc->ppc_state.spr[SPR_IBAT4U], 16 * sizeof(u32));
  old_bats[32] = ppc->ppc_state.spr[SPR_HID4];

  pointer_wrap_do(p, ppc->ppc_state.gpr, sizeof(ppc->ppc_state.gpr));
  POINTER_WRAP_DO(p, ppc->ppc_state.pc);
  POINTER_WRAP_DO(p, ppc->ppc_state.npc);
  pointer_wrap_do(p, ppc->ppc_state.cr.fields, sizeof(ppc->ppc_state.cr.fields));
  POINTER_WRAP_DO(p, ppc->ppc_state.msr);
  POINTER_WRAP_DO(p, ppc->ppc_state.fpscr);
  POINTER_WRAP_DO(p, ppc->ppc_state.Exceptions);
  POINTER_WRAP_DO(p, ppc->ppc_state.downcount);
  POINTER_WRAP_DO(p, ppc->ppc_state.xer_ca);
  POINTER_WRAP_DO(p, ppc->ppc_state.xer_so_ov);
  POINTER_WRAP_DO(p, ppc->ppc_state.xer_stringctrl);
  pointer_wrap_do(p, ppc->ppc_state.ps, sizeof(ppc->ppc_state.ps));
  pointer_wrap_do(p, ppc->ppc_state.sr, sizeof(ppc->ppc_state.sr));
  pointer_wrap_do(p, ppc->ppc_state.spr, sizeof(ppc->ppc_state.spr));
  pointer_wrap_do(p, ppc->ppc_state.tlb, sizeof(ppc->ppc_state.tlb));
  POINTER_WRAP_DO(p, ppc->ppc_state.pagetable_base);
  POINTER_WRAP_DO(p, ppc->ppc_state.pagetable_mask);
  pointer_wrap_do_bool(p, &ppc->ppc_state.pagetable_update_pending);

  pointer_wrap_do_bool(p, &ppc->ppc_state.reserve);
  POINTER_WRAP_DO(p, ppc->ppc_state.reserve_address);

  auto& memory = ppc->system->GetMemory();
  ppc_cache_do_state(&ppc->ppc_state.iCache.cache, memory, p);
  ppc_cache_do_state(&ppc->ppc_state.dCache, memory, p);

  auto& mmu = ppc->system->GetMMU();
  if (pointer_wrap_is_read(p))
  {
    mmu_do_state(&mmu, p, memcmp(old_sr, ppc->ppc_state.sr, sizeof(old_sr)) != 0);

    if (!ppc->ppc_state.m_enable_dcache)
    {
      INFO_LOG(POWERPC, "Flushing data cache");
      ppc_cache_flush_all(&ppc->ppc_state.dCache, memory);
    }

    RoundingModeUpdated(ppc->ppc_state);
    RecalculateAllFeatureFlags(ppc->ppc_state);

    /* the JIT's blocks were compiled with the BAT mapping: they go where a loaded state has
     * another, and are only suspended (JitInterface::DoState) where it has the same */
    u32 new_bats[2 * 16 + 1];
    memcpy(new_bats, &ppc->ppc_state.spr[SPR_IBAT0U], 16 * sizeof(u32));
    memcpy(new_bats + 16, &ppc->ppc_state.spr[SPR_IBAT4U], 16 * sizeof(u32));
    new_bats[32] = ppc->ppc_state.spr[SPR_HID4];
    const bool bats_changed = memcmp(old_bats, new_bats, sizeof(old_bats)) != 0;
    mmu_ibat_updated(&mmu, bats_changed);
    mmu_dbat_updated(&mmu, bats_changed);
  }
  else
  {
    mmu_do_state(&mmu, p, false);
  }

  // SystemTimers::DecrementerSet();
  // SystemTimers::TimeBaseSet();

  jiti_do_state(ppc->system->GetJitInterface(), p);
}

static void ppc_reset_registers(power_pc_t* ppc)
{
  std::ranges::fill(ppc->ppc_state.ps, PairedSingle{});
  memset(ppc->ppc_state.sr, 0, sizeof(ppc->ppc_state.sr));
  std::ranges::fill(ppc->ppc_state.gpr, 0U);
  std::ranges::fill(ppc->ppc_state.spr, 0U);

  // Gamecube:
  // 0x00080200 = lonestar 2.0
  // 0x00088202 = lonestar 2.2
  // 0x70000100 = gekko 1.0
  // 0x00080100 = gekko 2.0
  // 0x00083203 = gekko 2.3a
  // 0x00083213 = gekko 2.3b
  // 0x00083204 = gekko 2.4
  // 0x00083214 = gekko 2.4e (8SE) - retail HW2
  // Wii:
  // 0x00087102 = broadway retail hw
  if (ppc->system->IsWii())
  {
    ppc->ppc_state.spr[SPR_PVR] = 0x00087102;
  }
  else
  {
    ppc->ppc_state.spr[SPR_PVR] = 0x00083214;
  }
  ppc->ppc_state.spr[SPR_HID1] = 0x80000000;  // We're running at 3x the bus clock
  ppc->ppc_state.spr[SPR_ECID_U] = 0x0d96e200;
  ppc->ppc_state.spr[SPR_ECID_M] = 0x1840c00d;
  ppc->ppc_state.spr[SPR_ECID_L] = 0x82bb08e8;

  ppc->ppc_state.fpscr.Hex = 0;
  ppc->ppc_state.pc = 0;
  ppc->ppc_state.npc = 0;
  ppc->ppc_state.Exceptions = 0;

  ppc->ppc_state.reserve = false;
  ppc->ppc_state.reserve_address = 0;

  for (auto& v : ppc->ppc_state.cr.fields)
  {
    v = 0x8000000000000001;
  }
  ppc->ppc_state.SetXER({});

  auto& mmu = ppc->system->GetMMU();
  mmu_dbat_updated(&mmu, true);
  mmu_ibat_updated(&mmu, true);

  system_timers_t* const system_timers = &ppc->system->GetSystemTimers();
  TL(ppc->ppc_state) = 0;
  TU(ppc->ppc_state) = 0;
  st_time_base_set(system_timers);

  // MSR should be 0x40, but we don't emulate BS1, so it would never be turned off :}
  ppc->ppc_state.msr.Hex = 0;
  ppc->ppc_state.spr[SPR_DEC] = 0xFFFFFFFF;
  st_decrementer_set(system_timers);

  RoundingModeUpdated(ppc->ppc_state);
  RecalculateAllFeatureFlags(ppc->ppc_state);
}

static void ppc_initialize_cpu_core(power_pc_t* ppc, enum cpu_core_kind cpu_core)
{
  // We initialize the interpreter because
  // it is used on boot and code window independently.
  interpreter_t* const interpreter = ppc->system->GetInterpreter();
  interp_init(interpreter);

  switch (cpu_core)
  {
  case CPU_CORE_INTERPRETER:
    ppc->cpu_core_base = &interpreter->base;
    break;

  default:
    ppc->cpu_core_base = jiti_init_core(ppc->system->GetJitInterface(), cpu_core);
    if (!ppc->cpu_core_base)  // Handle Situations where JIT core isn't available
    {
      WARN_LOG(POWERPC, "CPU core %d not available. Falling back to default.",
               static_cast<int>(cpu_core));
      ppc->cpu_core_base =
          jiti_init_core(ppc->system->GetJitInterface(), CPU_CORE_PLATFORM_DEFAULT);
    }
    break;
  }

  ppc->mode = ppc->cpu_core_base == &interpreter->base ? PPC_CORE_MODE_INTERPRETER : PPC_CORE_MODE_JIT;
}

static void ppc_refresh_config(power_pc_t* ppc)
{
  const bool old_enable_dcache = ppc->ppc_state.m_enable_dcache;

  ppc->ppc_state.m_enable_dcache = config_get_bool(&MAIN_ACCURATE_CPU_CACHE);

  if (old_enable_dcache && !ppc->ppc_state.m_enable_dcache)
  {
    INFO_LOG(POWERPC, "Flushing data cache");
    ppc_cache_flush_all(&ppc->ppc_state.dCache, ppc->system->GetMemory());
  }
}

void ppc_init(power_pc_t* ppc, enum cpu_core_kind cpu_core)
{
  ppc->registered_config_callback_id = cpu_config_add_callback(
      [](void* user) { ppc_refresh_config(static_cast<power_pc_t*>(user)); }, ppc);
  ppc_refresh_config(ppc);

  ppc->invalidate_cache_thread_safe = ct_register_event(
      &ppc->system->GetCoreTiming(), "invalidateEmulatedCache", InvalidateCacheThreadSafe);

  ppc_reset(ppc);

  ppc_initialize_cpu_core(ppc, cpu_core);
  auto& memory = ppc->system->GetMemory();
  ppc_icache_init(&ppc->ppc_state.iCache, memory);
  ppc_cache_init(&ppc->ppc_state.dCache, memory);
}

void ppc_set_pc(power_pc_t* ppc, uint32_t pc)
{
  ppc->ppc_state.pc = pc;
}

uint32_t ppc_get_pc(const power_pc_t* ppc)
{
  return ppc->ppc_state.pc;
}

uint32_t ppc_get_lr(const power_pc_t* ppc)
{
  return LR(ppc->ppc_state);
}

uint32_t* ppc_gprs(power_pc_t* ppc)
{
  return ppc->ppc_state.gpr;
}

void ppc_set_lr(power_pc_t* ppc, uint32_t lr)
{
  LR(ppc->ppc_state) = lr;
}

void ppc_set_npc(power_pc_t* ppc, uint32_t npc)
{
  ppc->ppc_state.npc = npc;
}

void ppc_set_msr(power_pc_t* ppc, uint32_t msr)
{
  ppc->ppc_state.msr.Hex = msr;
  ppc_msr_updated(ppc);
}

uint32_t ppc_get_cr(const power_pc_t* ppc)
{
  return ppc->ppc_state.cr.Get();
}

void ppc_set_cr(power_pc_t* ppc, uint32_t cr)
{
  ppc->ppc_state.cr.Set(cr);
}

double ppc_get_ps0(const power_pc_t* ppc, unsigned index)
{
  return ppc->ppc_state.ps[index].PS0AsDouble();
}

void ppc_set_ps(power_pc_t* ppc, unsigned index, uint64_t ps0, uint64_t ps1)
{
  ppc->ppc_state.ps[index].ps0 = ps0;
  ppc->ppc_state.ps[index].ps1 = ps1;
}

bool ppc_is_dcache_enabled(const power_pc_t* ppc)
{
  return ppc->ppc_state.m_enable_dcache;
}

void ppc_invalidate_instruction(power_pc_t* ppc, uint32_t address)
{
  ppc_icache_invalidate(&ppc->ppc_state.iCache, ppc->system->GetMemory(),
                        ppc->system->GetJitInterface(), address);
}

void ppc_invalidate_instructions(power_pc_t* ppc)
{
  ppc_icache_reset(&ppc->ppc_state.iCache, ppc->system->GetJitInterface());
}

symbol_db_t* ppc_symbols(power_pc_t* ppc)
{
  return &ppc->symbol_db;
}

void ppc_count_idle_cycles(power_pc_t* ppc, uint32_t cycles)
{
  PowerPC::UpdatePerformanceMonitor(cycles, 0, 0, ppc->ppc_state);
}

void ppc_reset(power_pc_t* ppc)
{
  ppc->ppc_state.pagetable_base = 0;
  ppc->ppc_state.pagetable_mask = 0;
  ppc->ppc_state.pagetable_update_pending = false;
  for (auto& tlb : ppc->ppc_state.tlb)
  {
    for (TLBEntry& entry : tlb)
      entry = TLBEntry{};
  }

  ppc_reset_registers(ppc);
  ppc_icache_reset(&ppc->ppc_state.iCache, ppc->system->GetJitInterface());
  ppc_cache_reset(&ppc->ppc_state.dCache);
  mmu_reset(&ppc->system->GetMMU());
}

void ppc_schedule_invalidate_cache_thread_safe(power_pc_t* ppc, u32 address)
{
  cpu_manager_t* const cpu = &ppc->system->GetCPU();

  if (cpu_state(cpu) == CPU_STATE_RUNNING && !core_is_cpu_thread())
  {
    ct_schedule_event(&ppc->system->GetCoreTiming(), 0, ppc->invalidate_cache_thread_safe, address,
                      CT_FROM_NON_CPU);
  }
  else
  {
    ppc_icache_invalidate(&ppc->ppc_state.iCache, ppc->system->GetMemory(),
                          ppc->system->GetJitInterface(), static_cast<u32>(address));
  }
}

void ppc_shutdown(power_pc_t* ppc)
{
  cpu_config_remove_callback(ppc->registered_config_callback_id);
  ppc_inject_external_cpu_core(ppc, nullptr);
  jiti_shutdown(ppc->system->GetJitInterface());
  interp_shutdown(ppc->system->GetInterpreter());
  ppc->cpu_core_base = nullptr;
}

enum ppc_core_mode ppc_mode(const power_pc_t* ppc)
{
  return !ppc->cpu_core_base_is_injected ? ppc->mode : PPC_CORE_MODE_INTERPRETER;
}

static void ppc_apply_mode(power_pc_t* ppc)
{
  interpreter_t* const interpreter = ppc->system->GetInterpreter();

  switch (ppc->mode)
  {
  case PPC_CORE_MODE_INTERPRETER:  // Switching from JIT to interpreter
    ppc->cpu_core_base = &interpreter->base;
    break;

  case PPC_CORE_MODE_JIT:  // Switching from interpreter to JIT.
    // Don't really need to do much. It'll work, the cache will refill itself.
    ppc->cpu_core_base = jiti_core(ppc->system->GetJitInterface());
    if (!ppc->cpu_core_base)  // Has a chance to not get a working JIT core if one isn't active on
                              // host
      ppc->cpu_core_base = &interpreter->base;
    break;
  }
}

void ppc_set_mode(power_pc_t* ppc, enum ppc_core_mode new_mode)
{
  if (new_mode == ppc->mode)
    return;  // We don't need to do anything.

  ppc->mode = new_mode;

  // If we're using an external CPU core implementation then don't do anything.
  if (ppc->cpu_core_base_is_injected)
    return;

  ppc_apply_mode(ppc);
}

void ppc_inject_external_cpu_core(power_pc_t* ppc, cpu_core_t* new_cpu)
{
  // Previously injected.
  if (ppc->cpu_core_base_is_injected)
    cpu_core_shutdown(ppc->cpu_core_base);

  // nullptr means just remove
  if (!new_cpu)
  {
    if (ppc->cpu_core_base_is_injected)
    {
      ppc->cpu_core_base_is_injected = false;
      ppc_apply_mode(ppc);
    }
    return;
  }

  cpu_core_init(new_cpu);
  ppc->cpu_core_base = new_cpu;
  ppc->cpu_core_base_is_injected = true;
}

void ppc_single_step(power_pc_t* ppc)
{
  cpu_core_single_step(ppc->cpu_core_base);
}

void ppc_run_loop(power_pc_t* ppc)
{
  cpu_core_run(ppc->cpu_core_base);
}

u64 ppc_read_full_time_base_value(const power_pc_t* ppc)
{
  u64 value;
  std::memcpy(&value, &TL(ppc->ppc_state), sizeof(value));
  return value;
}

void ppc_write_full_time_base_value(power_pc_t* ppc, u64 value)
{
  std::memcpy(&TL(ppc->ppc_state), &value, sizeof(value));
}

void ppc_check_exceptions(power_pc_t* ppc)
{
  u32 exceptions = ppc->ppc_state.Exceptions;

  // Example procedure:
  // Set SRR0 to either PC or NPC
  // SRR0 = NPC;
  //
  // Save specified MSR bits
  // SRR1 = MSR.Hex & 0x87C0FFFF;
  //
  // Copy ILE bit to LE
  // MSR.LE = MSR.ILE;
  //
  // Clear MSR as specified
  // MSR.Hex &= ~0x04EF36; // 0x04FF36 also clears ME (only for machine check exception)
  //
  // Set to exception type entry point
  // NPC = 0x00000x00;

  // TODO(delroth): Exception priority is completely wrong here: depending on
  // the instruction class, exceptions should be executed in a given order,
  // which is very different from the one arbitrarily chosen here. See §6.1.5
  // in 6xx_pem.pdf.

  if (exceptions & EXCEPTION_ISI)
  {
    SRR0(ppc->ppc_state) = ppc->ppc_state.npc;
    // Page fault occurred
    SRR1(ppc->ppc_state) = (ppc->ppc_state.msr.Hex & 0x87C0FFFF) | (1 << 30);
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000400;

    DEBUG_LOG(POWERPC, "EXCEPTION_ISI");
    ppc->ppc_state.Exceptions &= ~EXCEPTION_ISI;
  }
  else if (exceptions & EXCEPTION_PROGRAM)
  {
    SRR0(ppc->ppc_state) = ppc->ppc_state.pc;
    // SRR1 was partially set by GenerateProgramException, so bitwise or is used here
    SRR1(ppc->ppc_state) |= ppc->ppc_state.msr.Hex & 0x87C0FFFF;
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000700;

    DEBUG_LOG(POWERPC, "EXCEPTION_PROGRAM");
    ppc->ppc_state.Exceptions &= ~EXCEPTION_PROGRAM;
  }
  else if (exceptions & EXCEPTION_SYSCALL)
  {
    SRR0(ppc->ppc_state) = ppc->ppc_state.npc;
    SRR1(ppc->ppc_state) = ppc->ppc_state.msr.Hex & 0x87C0FFFF;
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000C00;

    DEBUG_LOG(POWERPC, "EXCEPTION_SYSCALL (PC=%08x)", ppc->ppc_state.pc);
    ppc->ppc_state.Exceptions &= ~EXCEPTION_SYSCALL;
  }
  else if (exceptions & EXCEPTION_FPU_UNAVAILABLE)
  {
    // This happens a lot - GameCube OS uses deferred FPU context switching
    SRR0(ppc->ppc_state) = ppc->ppc_state.pc;  // re-execute the instruction
    SRR1(ppc->ppc_state) = ppc->ppc_state.msr.Hex & 0x87C0FFFF;
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000800;

    DEBUG_LOG(POWERPC, "EXCEPTION_FPU_UNAVAILABLE");
    ppc->ppc_state.Exceptions &= ~EXCEPTION_FPU_UNAVAILABLE;
  }
  else if (exceptions & EXCEPTION_FAKE_MEMCHECK_HIT)
  {
    ppc->ppc_state.Exceptions &= ~EXCEPTION_DSI & ~EXCEPTION_FAKE_MEMCHECK_HIT;
  }
  else if (exceptions & EXCEPTION_DSI)
  {
    SRR0(ppc->ppc_state) = ppc->ppc_state.pc;
    SRR1(ppc->ppc_state) = ppc->ppc_state.msr.Hex & 0x87C0FFFF;
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000300;
    // DSISR and DAR regs are changed in GenerateDSIException()

    DEBUG_LOG(POWERPC, "EXCEPTION_DSI");
    ppc->ppc_state.Exceptions &= ~EXCEPTION_DSI;
  }
  else if (exceptions & EXCEPTION_ALIGNMENT)
  {
    SRR0(ppc->ppc_state) = ppc->ppc_state.pc;
    SRR1(ppc->ppc_state) = ppc->ppc_state.msr.Hex & 0x87C0FFFF;
    ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
    ppc->ppc_state.msr.Hex &= ~0x04EF36;
    ppc->ppc_state.pc = ppc->ppc_state.npc = 0x00000600;

    // TODO crazy amount of DSISR options to check out

    DEBUG_LOG(POWERPC, "EXCEPTION_ALIGNMENT");
    ppc->ppc_state.Exceptions &= ~EXCEPTION_ALIGNMENT;
  }
  else
  {
    // EXTERNAL INTERRUPT
    ppc_check_external_exceptions(ppc);
    return;
  }

  ppc_msr_updated(ppc);
}

void ppc_check_external_exceptions(power_pc_t* ppc)
{
  const u32 exceptions = ppc->ppc_state.Exceptions;

  // EXTERNAL INTERRUPT
  // Handling is delayed until MSR.EE=1.
  if (exceptions == 0 || !ppc->ppc_state.msr.EE)
    return;

  u32 exception_vector = 0;

  if (exceptions & EXCEPTION_EXTERNAL_INT)
  {
    // Pokemon gets this "too early", it hasn't a handler yet

    DEBUG_LOG(POWERPC, "EXCEPTION_EXTERNAL_INT");
    DEBUG_ASSERT_MSG(POWERPC, ppc->ppc_state.msr.RI, "EXTERNAL_INT unrecoverable???");

    exception_vector = 0x00000500;
    ppc->ppc_state.Exceptions &= ~EXCEPTION_EXTERNAL_INT;
  }
  else if (exceptions & EXCEPTION_PERFORMANCE_MONITOR)
  {
    DEBUG_LOG(POWERPC, "EXCEPTION_PERFORMANCE_MONITOR");

    exception_vector = 0x00000F00;
    ppc->ppc_state.Exceptions &= ~EXCEPTION_PERFORMANCE_MONITOR;
  }
  else if (exceptions & EXCEPTION_DECREMENTER)
  {
    DEBUG_LOG(POWERPC, "EXCEPTION_DECREMENTER");

    exception_vector = 0x00000900;
    ppc->ppc_state.Exceptions &= ~EXCEPTION_DECREMENTER;
  }
  else
  {
    DEBUG_ASSERT_MSG(POWERPC, 0, "Unknown EXT interrupt: Exceptions == %08x", exceptions);
    ERROR_LOG(POWERPC, "Unknown EXTERNAL INTERRUPT exception: Exceptions == %08x", exceptions);
    return;
  }

  SRR0(ppc->ppc_state) = ppc->ppc_state.npc;
  SRR1(ppc->ppc_state) = ppc->ppc_state.msr.Hex & 0x87C0FFFF;
  ppc->ppc_state.msr.LE = ppc->ppc_state.msr.ILE;
  ppc->ppc_state.msr.Hex &= ~0x04EF36;
  ppc->ppc_state.pc = ppc->ppc_state.npc = exception_vector;

  ppc_msr_updated(ppc);
}

void ppc_msr_updated(power_pc_t* ppc)
{
  static_assert(MSR_DR_SHIFT == 4);
  static_assert(MSR_IR_SHIFT == 5);
  static_assert(FEATURE_FLAG_MSR_DR == 1 << 0);
  static_assert(FEATURE_FLAG_MSR_IR == 1 << 1);

  ppc->ppc_state.feature_flags =
      static_cast<CPUEmuFeatureFlags>((ppc->ppc_state.feature_flags & FEATURE_FLAG_PERFMON) |
                                      ((ppc->ppc_state.msr.Hex >> 4) & 0x3));

  if (ppc->ppc_state.msr.DR && ppc->ppc_state.pagetable_update_pending)
    mmu_page_table_updated(&ppc->system->GetMMU());

  jiti_update_membase(ppc->system->GetJitInterface());
}
