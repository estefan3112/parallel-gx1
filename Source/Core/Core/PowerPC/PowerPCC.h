/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_POWERPC_C_H
#define CORE_POWERPC_POWERPC_C_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/PowerPC/CPUCoreBase.h"

RETRO_BEGIN_DECLS

/* The emulated CPU (PowerPC.h), for C */
typedef struct power_pc power_pc_t;
struct pointer_wrap;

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

uint64_t ppc_read_full_time_base_value(const power_pc_t *ppc);

/* The CPU thread: until the state is not CPU_STATE_RUNNING */
void ppc_run_loop(power_pc_t *ppc);
/* The CPU thread, which the JITs call too */
void ppc_check_external_exceptions(power_pc_t *ppc);
/* The performance monitor counts cycles in which nothing ran */
void ppc_count_idle_cycles(power_pc_t *ppc, uint32_t cycles);

RETRO_END_DECLS

#endif
