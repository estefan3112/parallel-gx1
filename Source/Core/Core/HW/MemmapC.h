/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_MEMMAP_C_H
#define CORE_HW_MEMMAP_C_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The emulated machine's memory (Memmap.h) */
typedef struct memory_manager memory_manager_t;

/* A part of it, as requests have them */
typedef struct mem_buffer
{
   uint32_t address;
   uint32_t size;
} mem_buffer_t;

struct mmio_mapping;
/* The registers in it (MMIO.h) */
struct mmio_mapping *mem_mmio(const memory_manager_t *mem);

/* As emulated software is told */
uint32_t mem_mem1_size_real(const memory_manager_t *mem);
uint32_t mem_mem2_size_real(const memory_manager_t* mem);

/* Routines to access physically addressed memory, designed for use by emulated hardware outside
 * the CPU. Values are in the host's byte order, unless swapped: those are left as they are. */

/* A fixed size string, potentially null terminated or null padded, into out of size + 1 chars */
void mem_copy_string_from_emu(const memory_manager_t *mem, char *out, uint32_t em_address,
                              size_t size);

/* If the specified guest address is within a valid memory region, returns the host address
 * corresponding to it, lent, and stores how many bytes follow it in that region. Otherwise
 * returns NULL and stores 0. */
uint8_t *mem_get_pointer_and_size(const memory_manager_t *mem, uint32_t address, size_t *size);
/* If the specified range is within a single valid memory region, returns a pointer to the start
 * of the corresponding range in host memory. Otherwise, returns NULL. */
uint8_t *mem_get_pointer_for_range(const memory_manager_t *mem, uint32_t address, size_t size);

void mem_copy_from_emu(const memory_manager_t *mem, void *data, uint32_t address, size_t size);
void mem_copy_to_emu(memory_manager_t *mem, uint32_t address, const void *data, size_t size);
void mem_memset(memory_manager_t *mem, uint32_t address, uint8_t value, size_t size);

uint8_t mem_read_u8(const memory_manager_t *mem, uint32_t address);
uint16_t mem_read_u16(const memory_manager_t *mem, uint32_t address);
uint32_t mem_read_u32(const memory_manager_t *mem, uint32_t address);
uint64_t mem_read_u64(const memory_manager_t *mem, uint32_t address);
uint32_t mem_read_u32_swap(const memory_manager_t *mem, uint32_t address);
void mem_write_u8(memory_manager_t *mem, uint8_t var, uint32_t address);
void mem_write_u16(memory_manager_t *mem, uint16_t var, uint32_t address);
void mem_write_u32(memory_manager_t *mem, uint32_t var, uint32_t address);
void mem_write_u64(memory_manager_t *mem, uint64_t var, uint32_t address);
void mem_write_u32_swap(memory_manager_t *mem, uint32_t var, uint32_t address);
void mem_write_u64_swap(memory_manager_t *mem, uint64_t var, uint32_t address);

/* Byteswapped copies of 16- and 32-bit words, size in bytes */
void mem_copy_from_emu_swapped16(const memory_manager_t *mem, void *data, uint32_t address,
                                 size_t size);
void mem_copy_from_emu_swapped32(const memory_manager_t *mem, void *data, uint32_t address,
                                 size_t size);
void mem_copy_to_emu_swapped16(memory_manager_t *mem, uint32_t address, const void *data,
                               size_t size);
void mem_copy_to_emu_swapped32(memory_manager_t *mem, uint32_t address, const void *data,
                               size_t size);

RETRO_END_DECLS

#endif
