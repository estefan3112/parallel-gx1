/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_EMULATOR_H
#define CORE_DSP_EMULATOR_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

/* The DSP is emulated by one of two made on this, the HLE's dsp_hle_t (HW/DSPHLE/DSPHLE.h) and
 * the LLE's dsp_lle_t (HW/DSPLLE/DSPLLE.h), which hold it first. Which one is noted when it is
 * made, and each call goes to it through a branch on that. One is made by dsp_emu_create and
 * destroyed by dsp_emu_destroy, which deletes it as what it is. */
typedef struct dsp_emulator
{
   bool is_lle;
   bool wii;
} dsp_emulator_t;

#ifdef __cplusplus
namespace Core
{
class System;
}
struct pointer_wrap;

dsp_emulator_t* dsp_emu_create(Core::System& system, bool hle);
void dsp_emu_destroy(dsp_emulator_t* emulator);

bool dsp_emu_initialize(dsp_emulator_t* emulator, bool wii, bool dsp_thread);
void dsp_emu_shutdown(dsp_emulator_t* emulator);
void dsp_emu_do_state(dsp_emulator_t* emulator, struct pointer_wrap* p);

void dsp_emu_write_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox, uint16_t value);
void dsp_emu_write_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox, uint16_t value);
uint16_t dsp_emu_read_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox);
uint16_t dsp_emu_read_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox);
uint16_t dsp_emu_read_control_register(dsp_emulator_t* emulator);
uint16_t dsp_emu_write_control_register(dsp_emulator_t* emulator, uint16_t value);
void dsp_emu_update(dsp_emulator_t* emulator, int cycles);
void dsp_emu_stop_sound_stream(dsp_emulator_t* emulator);
#endif

RETRO_BEGIN_DECLS
/* The cycles from one update to the next */
uint32_t dsp_emu_update_rate(dsp_emulator_t *emulator);
RETRO_END_DECLS

#endif
