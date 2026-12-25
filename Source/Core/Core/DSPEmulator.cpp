// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSPEmulator.h"

#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"

#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPLLE/DSPLLE.h"
#include "Core/System.h"

/* each holds its dsp_emulator_t first */
static dsp_hle_t* dsp_emu_hle(dsp_emulator_t* emulator)
{
  return reinterpret_cast<dsp_hle_t*>(emulator);
}

static dsp_lle_t* dsp_emu_lle(dsp_emulator_t* emulator)
{
  return reinterpret_cast<dsp_lle_t*>(emulator);
}

dsp_emulator_t* dsp_emu_create(core_system_t* system, bool hle)
{
  if (hle)
    return reinterpret_cast<dsp_emulator_t*>(dsp_hle_new(system, &system->GetDSP()));
  return reinterpret_cast<dsp_emulator_t*>(dsp_lle_new());
}

void dsp_emu_destroy(dsp_emulator_t* emulator)
{
  if (!emulator)
    return;
  if (emulator->is_lle)
    dsp_lle_delete(dsp_emu_lle(emulator));
  else
    dsp_hle_delete(dsp_emu_hle(emulator));
}

bool dsp_emu_initialize(dsp_emulator_t* emulator, bool wii, bool dsp_thread)
{
  return emulator->is_lle ? dsp_lle_initialize(dsp_emu_lle(emulator), wii, dsp_thread) :
                            dsp_hle_initialize(dsp_emu_hle(emulator), wii, dsp_thread);
}

void dsp_emu_shutdown(dsp_emulator_t* emulator)
{
  if (emulator->is_lle)
    dsp_lle_shutdown(dsp_emu_lle(emulator));
  else
    dsp_hle_shutdown(dsp_emu_hle(emulator));
}

void dsp_emu_do_state(dsp_emulator_t* emulator, pointer_wrap_t* p)
{
  if (emulator->is_lle)
    dsp_lle_do_state(dsp_emu_lle(emulator), p);
  else
    dsp_hle_do_state(dsp_emu_hle(emulator), p);
}

void dsp_emu_write_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  if (emulator->is_lle)
    dsp_lle_write_mailbox_high(dsp_emu_lle(emulator), cpu_mailbox, value);
  else
    dsp_hle_write_mailbox_high(dsp_emu_hle(emulator), cpu_mailbox, value);
}

void dsp_emu_write_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  if (emulator->is_lle)
    dsp_lle_write_mailbox_low(dsp_emu_lle(emulator), cpu_mailbox, value);
  else
    dsp_hle_write_mailbox_low(dsp_emu_hle(emulator), cpu_mailbox, value);
}

u16 dsp_emu_read_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return emulator->is_lle ? dsp_lle_read_mailbox_high(dsp_emu_lle(emulator), cpu_mailbox) :
                            dsp_hle_read_mailbox_high(dsp_emu_hle(emulator), cpu_mailbox);
}

u16 dsp_emu_read_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return emulator->is_lle ? dsp_lle_read_mailbox_low(dsp_emu_lle(emulator), cpu_mailbox) :
                            dsp_hle_read_mailbox_low(dsp_emu_hle(emulator), cpu_mailbox);
}

u16 dsp_emu_read_control_register(dsp_emulator_t* emulator)
{
  return emulator->is_lle ? dsp_lle_read_control_register(dsp_emu_lle(emulator)) :
                            dsp_hle_read_control_register(dsp_emu_hle(emulator));
}

u16 dsp_emu_write_control_register(dsp_emulator_t* emulator, u16 value)
{
  return emulator->is_lle ? dsp_lle_write_control_register(dsp_emu_lle(emulator), value) :
                            dsp_hle_write_control_register(dsp_emu_hle(emulator), value);
}

void dsp_emu_update(dsp_emulator_t* emulator, int cycles)
{
  if (emulator->is_lle)
    dsp_lle_update(dsp_emu_lle(emulator), cycles);
  else
    dsp_hle_update(dsp_emu_hle(emulator), cycles);
}

void dsp_emu_stop_sound_stream(dsp_emulator_t* emulator)
{
  if (emulator->is_lle)
    dsp_lle_stop_sound_stream(dsp_emu_lle(emulator));
}

u32 dsp_emu_update_rate(dsp_emulator_t* emulator)
{
  return emulator->is_lle ? DSP_LLE_UPDATE_RATE : dsp_hle_update_rate(dsp_emu_hle(emulator));
}
