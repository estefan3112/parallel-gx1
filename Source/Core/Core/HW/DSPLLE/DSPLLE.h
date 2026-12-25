/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DSPLLE_DSPLLE_H
#define CORE_HW_DSPLLE_DSPLLE_H

#include <stdint.h>

#include <boolean.h>

#include "Core/DSP/DSPCoreAPI.h"
#include "Core/DSPEmulator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The DSP emulated at the instruction level, by the DSP core's interpreter or JIT, on the CPU
 * thread or on a thread of its own. It holds its dsp_emulator_t first. */
typedef struct dsp_lle dsp_lle_t;

/* NULL when out of memory; made with its core, not yet initialized */
dsp_lle_t *dsp_lle_new(void);
void dsp_lle_delete(dsp_lle_t *lle);

bool dsp_lle_initialize(dsp_lle_t *lle, bool is_wii, bool dsp_thread);
void dsp_lle_shutdown(dsp_lle_t *lle);

void dsp_lle_write_mailbox_high(dsp_lle_t *lle, bool cpu_mailbox, uint16_t value);
void dsp_lle_write_mailbox_low(dsp_lle_t *lle, bool cpu_mailbox, uint16_t value);
uint16_t dsp_lle_read_mailbox_high(dsp_lle_t *lle, bool cpu_mailbox);
uint16_t dsp_lle_read_mailbox_low(dsp_lle_t *lle, bool cpu_mailbox);
uint16_t dsp_lle_read_control_register(dsp_lle_t *lle);
uint16_t dsp_lle_write_control_register(dsp_lle_t *lle, uint16_t value);
void dsp_lle_update(dsp_lle_t *lle, int cycles);
void dsp_lle_stop_sound_stream(dsp_lle_t *lle);

/* TO BE TWEAKED */
#define DSP_LLE_UPDATE_RATE 12600

/* For its state: its core, and the cycles the DSP thread has yet to run */
dsp_core_t *dsp_lle_core(dsp_lle_t *lle);
int dsp_lle_cycle_count(const dsp_lle_t *lle);
void dsp_lle_set_cycle_count(dsp_lle_t *lle, int cycles);

/* What the LLE needs of its host (DSPHost.cpp): the core initialized with the ROMs and the
 * configured engine (false when they could not be loaded), the instruction table, and the DSP
 * thread turned off in the configuration. */
bool dsp_lle_host_initialize_core(dsp_core_t *core);
void dsp_lle_host_init_instruction_table(void);
void dsp_lle_host_disable_dsp_thread(void);

/* Its state (DSPHost.cpp) */
struct pointer_wrap;
void dsp_lle_do_state(dsp_lle_t *lle, struct pointer_wrap *p);

#ifdef __cplusplus
}
#endif

#endif
