/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSPEmulator.h"

#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPLLE/DSPLLE.h"

/* each holds its dsp_emulator_t first */
#define HLE(emulator) ((dsp_hle_t*)(emulator))
#define LLE(emulator) ((dsp_lle_t*)(emulator))

dsp_emulator_t *dsp_emu_create(core_system_t *system, bool hle)
{
   if (hle)
      return (dsp_emulator_t*)dsp_hle_new(system, core_system_dsp(system));
   return (dsp_emulator_t*)dsp_lle_new();
}

void dsp_emu_destroy(dsp_emulator_t *emulator)
{
   if (!emulator)
      return;
   if (emulator->is_lle)
      dsp_lle_delete(LLE(emulator));
   else
      dsp_hle_delete(HLE(emulator));
}

bool dsp_emu_initialize(dsp_emulator_t *emulator, bool wii, bool dsp_thread)
{
   if (emulator->is_lle)
      return dsp_lle_initialize(LLE(emulator), wii, dsp_thread);
   return dsp_hle_initialize(HLE(emulator), wii, dsp_thread);
}

void dsp_emu_shutdown(dsp_emulator_t *emulator)
{
   if (emulator->is_lle)
      dsp_lle_shutdown(LLE(emulator));
   else
      dsp_hle_shutdown(HLE(emulator));
}

void dsp_emu_do_state(dsp_emulator_t *emulator, struct pointer_wrap *p)
{
   if (emulator->is_lle)
      dsp_lle_do_state(LLE(emulator), p);
   else
      dsp_hle_do_state(HLE(emulator), p);
}

void dsp_emu_write_mailbox_high(dsp_emulator_t *emulator, bool cpu_mailbox, uint16_t value)
{
   if (emulator->is_lle)
      dsp_lle_write_mailbox_high(LLE(emulator), cpu_mailbox, value);
   else
      dsp_hle_write_mailbox_high(HLE(emulator), cpu_mailbox, value);
}

void dsp_emu_write_mailbox_low(dsp_emulator_t *emulator, bool cpu_mailbox, uint16_t value)
{
   if (emulator->is_lle)
      dsp_lle_write_mailbox_low(LLE(emulator), cpu_mailbox, value);
   else
      dsp_hle_write_mailbox_low(HLE(emulator), cpu_mailbox, value);
}

uint16_t dsp_emu_read_mailbox_high(dsp_emulator_t *emulator, bool cpu_mailbox)
{
   if (emulator->is_lle)
      return dsp_lle_read_mailbox_high(LLE(emulator), cpu_mailbox);
   return dsp_hle_read_mailbox_high(HLE(emulator), cpu_mailbox);
}

uint16_t dsp_emu_read_mailbox_low(dsp_emulator_t *emulator, bool cpu_mailbox)
{
   if (emulator->is_lle)
      return dsp_lle_read_mailbox_low(LLE(emulator), cpu_mailbox);
   return dsp_hle_read_mailbox_low(HLE(emulator), cpu_mailbox);
}

uint16_t dsp_emu_read_control_register(dsp_emulator_t *emulator)
{
   if (emulator->is_lle)
      return dsp_lle_read_control_register(LLE(emulator));
   return dsp_hle_read_control_register(HLE(emulator));
}

uint16_t dsp_emu_write_control_register(dsp_emulator_t *emulator, uint16_t value)
{
   if (emulator->is_lle)
      return dsp_lle_write_control_register(LLE(emulator), value);
   return dsp_hle_write_control_register(HLE(emulator), value);
}

void dsp_emu_update(dsp_emulator_t *emulator, int cycles)
{
   if (emulator->is_lle)
      dsp_lle_update(LLE(emulator), cycles);
   else
      dsp_hle_update(HLE(emulator), cycles);
}

void dsp_emu_stop_sound_stream(dsp_emulator_t *emulator)
{
   if (emulator->is_lle)
      dsp_lle_stop_sound_stream(LLE(emulator));
}

uint32_t dsp_emu_update_rate(dsp_emulator_t *emulator)
{
   if (emulator->is_lle)
      return DSP_LLE_UPDATE_RATE;
   return dsp_hle_update_rate(HLE(emulator));
}
