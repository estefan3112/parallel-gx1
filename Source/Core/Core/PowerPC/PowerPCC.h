/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_POWERPC_C_H
#define CORE_POWERPC_POWERPC_C_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/PowerPC/CPUCoreBase.h"

RETRO_BEGIN_DECLS

/* The emulated CPU (PowerPC.h), for C */
typedef struct power_pc power_pc_t;
struct pointer_wrap;
struct symbol_db;

/* What runs the CPU: every JIT, the cached interpreter among them, or the interpreter */
enum ppc_core_mode
{
   PPC_CORE_MODE_INTERPRETER = 0,
   PPC_CORE_MODE_JIT
};

/* The BATs' translations, a table entry for each 128 KiB of the address space: the physical
 * address and these bits, whether there is one, whether it is RAM that the host can map, and
 * whether W or I of WIMG is set */
#define PPC_BAT_INDEX_SHIFT 17
#define PPC_BAT_PAGE_SIZE (1u << PPC_BAT_INDEX_SHIFT)
#define PPC_BAT_PAGE_COUNT (1u << (32 - PPC_BAT_INDEX_SHIFT))
#define PPC_BAT_MAPPED_BIT 0x1u
#define PPC_BAT_PHYSICAL_BIT 0x2u
#define PPC_BAT_WI_BIT 0x4u
#define PPC_BAT_RESULT_MASK (~0x7u)

/* The page table's pages */
#define PPC_HW_PAGE_SIZE 4096u
#define PPC_HW_PAGE_INDEX_SHIFT 12

/* Exceptions */
enum
{
   EXCEPTION_DECREMENTER = 0x00000001,
   EXCEPTION_SYSCALL = 0x00000002,
   EXCEPTION_EXTERNAL_INT = 0x00000004,
   EXCEPTION_DSI = 0x00000008,
   EXCEPTION_ISI = 0x00000010,
   EXCEPTION_ALIGNMENT = 0x00000020,
   EXCEPTION_FPU_UNAVAILABLE = 0x00000040,
   EXCEPTION_PROGRAM = 0x00000080,
   EXCEPTION_PERFORMANCE_MONITOR = 0x00000100,

   EXCEPTION_FAKE_MEMCHECK_HIT = 0x00000200
};

void ppc_init(power_pc_t *ppc, enum cpu_core_kind cpu_core);
void ppc_shutdown(power_pc_t *ppc);
void ppc_do_state(power_pc_t *ppc, struct pointer_wrap *p);
void ppc_reset(power_pc_t *ppc);
/* Where it goes on from */
void ppc_set_pc(power_pc_t *ppc, uint32_t pc);
uint32_t ppc_get_pc(const power_pc_t *ppc);
uint32_t ppc_get_lr(const power_pc_t *ppc);

/* Its registers, on the CPU thread. The next instruction is where a function that is emulated
 * leaves for. */
uint32_t *ppc_gprs(power_pc_t *ppc);
void ppc_set_lr(power_pc_t *ppc, uint32_t lr);
void ppc_set_npc(power_pc_t *ppc, uint32_t npc);
void ppc_set_msr(power_pc_t *ppc, uint32_t msr);
uint32_t ppc_get_cr(const power_pc_t *ppc);
void ppc_set_cr(power_pc_t *ppc, uint32_t cr);
/* Of a paired single, the first is the FPR */
double ppc_get_ps0(const power_pc_t *ppc, unsigned index);
void ppc_get_ps(const power_pc_t *ppc, unsigned index, uint64_t values[2]);
void ppc_set_ps(power_pc_t *ppc, unsigned index, uint64_t ps0, uint64_t ps1);
bool ppc_is_dcache_enabled(const power_pc_t *ppc);
/* Whether both its data and its instructions are at translated addresses, as the game's are but in
 * an exception's first instructions */
bool ppc_is_translating(const power_pc_t *ppc);

/* Has the instruction at address, or every one, read and compiled again */
void ppc_invalidate_instruction(power_pc_t *ppc, uint32_t address);
void ppc_invalidate_instructions(power_pc_t *ppc);

struct symbol_db *ppc_symbols(power_pc_t *ppc);

enum ppc_core_mode ppc_mode(const power_pc_t *ppc);
/* [NOT THREADSAFE] CPU Thread or Core::State::Uninitialized */
void ppc_set_mode(power_pc_t *ppc, enum ppc_core_mode new_mode);
/* CPU Thread only. It's not threadsafe otherwise. */
void ppc_single_step(power_pc_t *ppc);

uint64_t ppc_read_full_time_base_value(const power_pc_t *ppc);

/* The CPU thread: until the state is not CPU_STATE_RUNNING */
void ppc_run_loop(power_pc_t *ppc);
/* The CPU thread, which the JITs call too */
void ppc_check_external_exceptions(power_pc_t *ppc);
/* The performance monitor counts cycles in which nothing ran */
void ppc_count_idle_cycles(power_pc_t *ppc, uint32_t cycles);

RETRO_END_DECLS

#endif
