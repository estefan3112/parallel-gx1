/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DSP_INTERFACE_H
#define CORE_HW_DSP_INTERFACE_H

#include <stdint.h>

/* The DSP interface (DSP.h) as the DSP's emulators see it, for C: its interrupts and the ARAM. */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dsp_interface dsp_interface_t;

/* The interrupts the DSP emulator raises */
#define DSP_INT_DSP  0x80
#define DSP_INT_ARAM 0x20
#define DSP_INT_AID  0x08

/* Any thread: the DSP emulator raises type, a DSP_INT_*, cycles_into_future from now */
void dspi_generate_interrupt_from_emu(dsp_interface_t *dspi, int type, int cycles_into_future);

uint8_t dspi_read_aram(const dsp_interface_t *dspi, uint32_t address);
void dspi_write_aram(dsp_interface_t *dspi, uint8_t value, uint32_t address);

#ifdef __cplusplus
}
#endif

#endif
