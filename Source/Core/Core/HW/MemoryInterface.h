/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_MEMORY_INTERFACE_H
#define CORE_HW_MEMORY_INTERFACE_H

/* The memory interface's registers: memory protection and its timers, kept and read back but
 * not acted on. A plain struct and functions on it, as everything here is to be. */

#include <retro_common_api.h>
#include <stdint.h>

#include "Core/HW/MMIO.h"

RETRO_BEGIN_DECLS

typedef struct mi_region
{
   uint16_t first_page;
   uint16_t last_page;
} mi_region_t;

typedef struct mi_halves
{
   uint16_t lo;
   uint16_t hi;
} mi_halves_t;

/* Laid out as savestates have it */
typedef struct memory_interface
{
   mi_region_t regions[4];
   uint16_t prot_type;
   uint16_t irq_mask;
   uint16_t irq_flag;
   uint16_t unknown1;
   mi_halves_t prot_addr;
   mi_halves_t timers[10];
   uint16_t unknown2;
   uint16_t padding;
} memory_interface_t;

/* Clears the registers: at init and at shutdown. A state copies them as they are. */
void mi_init(memory_interface_t *mi);
void mi_register_mmio(memory_interface_t *mi, mmio_mapping_t *mmio, uint32_t base);

RETRO_END_DECLS

#endif
