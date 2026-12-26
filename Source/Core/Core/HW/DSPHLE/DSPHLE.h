/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DSPHLE_DSPHLE_H
#define CORE_HW_DSPHLE_DSPHLE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Core/DSPEmulator.h"
#include "Core/HW/DSPHLE/MailHandler.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A microcode (UCodes/UCodes.h) */
typedef struct dsp_ucode dsp_ucode_t;

/* The ucodes every DSP starts with, and none */
#define UCODE_ROM 0x00000000
#define UCODE_INIT_AUDIO_SYSTEM 0x00000001
#define UCODE_NULL 0xFFFFFFFF

/* The DSP control register's bits the HLE looks at (DSPI_CR_*) */
#define DSP_HLE_CONTROL_RESET     0x0001
#define DSP_HLE_CONTROL_HALT      0x0004
#define DSP_HLE_CONTROL_INIT_CODE 0x0400
#define DSP_HLE_CONTROL_INIT      0x0800

/* The fake mailboxes; a state saves the two in this order */
typedef struct dsp_hle_state
{
   uint32_t cpu_mailbox;
   uint32_t dsp_mailbox;
} dsp_hle_state_t;

/* The DSP emulated at the level of its microcodes, run by the CPU thread. It holds its
 * dsp_emulator_t first.
 *
 * At most two ucodes live at once, the running one and the one swapped out to be resumed; each
 * is built in one of two slots allocated with the HLE, so switching ucodes in game allocates
 * nothing. */
typedef struct dsp_hle
{
   dsp_emulator_t base;
   void *system; /* the core_system_t */
   dsp_hle_state_t dsp_state;
   uint8_t *ucode_storage;
   size_t ucode_slot_size;
   dsp_ucode_t *ucode;
   dsp_ucode_t *last_ucode;
   uint16_t dsp_control;
   uint64_t control_reg_init_code_clear_time;
   dsp_mail_handler_t mail_handler;
} dsp_hle_t;

/* NULL when out of memory; system is the core_system_t, dspi its DSP interface */
dsp_hle_t *dsp_hle_new(void *system, dsp_interface_t *dspi);
void dsp_hle_delete(dsp_hle_t *hle);

bool dsp_hle_initialize(dsp_hle_t *hle, bool is_wii, bool dsp_thread);
void dsp_hle_shutdown(dsp_hle_t *hle);

void dsp_hle_write_mailbox_high(dsp_hle_t *hle, bool cpu_mailbox, uint16_t value);
void dsp_hle_write_mailbox_low(dsp_hle_t *hle, bool cpu_mailbox, uint16_t value);
uint16_t dsp_hle_read_mailbox_high(dsp_hle_t *hle, bool cpu_mailbox);
uint16_t dsp_hle_read_mailbox_low(dsp_hle_t *hle, bool cpu_mailbox);
uint16_t dsp_hle_read_control_register(dsp_hle_t *hle);
uint16_t dsp_hle_write_control_register(dsp_hle_t *hle, uint16_t value);
void dsp_hle_update(dsp_hle_t *hle, int cycles);
/* AX HLE uses 3ms (Wii) or 5ms (GC) timing period. But to be sure, just update the HLE every
 * ms. */
uint32_t dsp_hle_update_rate(dsp_hle_t *hle);

/* The ucode for crc made the running one, in place of the one before */
void dsp_hle_set_ucode(dsp_hle_t *hle, uint32_t crc);
/* TODO do it better? Assumes that every odd call to this func is by the persistent ucode. Even
 * callers are deleted. */
void dsp_hle_swap_ucode(dsp_hle_t *hle, uint32_t crc);

/* The ucode for crc built in the slot neither live ucode is in; NULL for UCODE_NULL */
dsp_ucode_t *dsp_hle_build_ucode(dsp_hle_t *hle, uint32_t crc);
static INLINE dsp_mail_handler_t *dsp_hle_mail_handler(dsp_hle_t *hle)
{
   return &hle->mail_handler;
}

struct pointer_wrap;
void dsp_hle_do_state(dsp_hle_t *hle, struct pointer_wrap *p);

/* ---- The ucodes (UCodes.c) */

/* The bytes one ucode is built in: as many as the largest takes, and a multiple of 16 */
size_t dsp_ucode_storage_size(void);
/* The ucode for crc built in storage of so many bytes; NULL for UCODE_NULL. It holds nothing to be
 * freed. */
dsp_ucode_t *dsp_ucode_build(void *storage, uint32_t crc, dsp_hle_t *hle, bool wii);
void dsp_ucode_initialize(dsp_ucode_t *ucode);
void dsp_ucode_handle_mail(dsp_ucode_t *ucode, uint32_t mail);
void dsp_ucode_update(dsp_ucode_t *ucode);
/* UCODE_NULL for NULL */
uint32_t dsp_ucode_crc(const dsp_ucode_t *ucode);
void dsp_ucode_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p);

#ifdef __cplusplus
}
#endif

#endif
