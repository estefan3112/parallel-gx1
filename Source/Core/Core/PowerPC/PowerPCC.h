/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_POWERPC_C_H
#define CORE_POWERPC_POWERPC_C_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The emulated CPU (PowerPC.h), for C */
typedef struct power_pc power_pc_t;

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

void ppc_reset(power_pc_t *ppc);
/* Where it goes on from */
void ppc_set_pc(power_pc_t *ppc, uint32_t pc);
uint32_t ppc_get_pc(const power_pc_t *ppc);
uint32_t ppc_get_lr(const power_pc_t *ppc);

uint64_t ppc_read_full_time_base_value(const power_pc_t *ppc);

/* The CPU thread, which the JITs call too */
void ppc_check_external_exceptions(power_pc_t *ppc);
/* The performance monitor counts cycles in which nothing ran */
void ppc_count_idle_cycles(power_pc_t *ppc, uint32_t cycles);

RETRO_END_DECLS

#endif
