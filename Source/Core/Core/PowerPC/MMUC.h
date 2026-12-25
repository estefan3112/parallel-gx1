/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_MMU_C_H
#define CORE_POWERPC_MMU_C_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The CPU's view of memory (MMU.h), for C */
typedef struct mmu mmu_t;

/* Routines for cheats, emulated functions etc. to access emulated memory from the perspective of
 * the CPU. Not for use by core emulation routines.
 *
 * Reads a value from emulated memory using the currently active MMU settings. If the read fails
 * (eg. address does not correspond to a mapped address in the current address space), a
 * PanicAlert will be shown to the user and zero will be returned. */
uint8_t mmu_host_read_u8(uint32_t address);
uint16_t mmu_host_read_u16(uint32_t address);
uint32_t mmu_host_read_u32(uint32_t address);
uint64_t mmu_host_read_u64(uint32_t address);
double mmu_host_read_f64(uint32_t address);

uint32_t mmu_host_read_instruction(uint32_t address);

/* Writes a value to emulated memory using the currently active MMU settings. If the write fails
 * (eg. address does not correspond to a mapped address in the current address space), a
 * PanicAlert will be shown to the user. */
void mmu_host_write_u8(uint32_t var, uint32_t address);
void mmu_host_write_u16(uint32_t var, uint32_t address);
void mmu_host_write_u32(uint32_t var, uint32_t address);
void mmu_host_write_u64(uint64_t var, uint32_t address);

/* Whether a read or write to the given address will resolve to a RAM access with the current
 * MMU settings. */
bool mmu_host_is_ram_address(uint32_t address);

/* Same as mmu_host_is_ram_address, but uses IBAT instead of DBAT. */
bool mmu_host_is_instruction_ram_address(uint32_t address);

void mmu_invalidate_dcache_line(mmu_t *mmu, uint32_t address);

RETRO_END_DECLS

#endif
