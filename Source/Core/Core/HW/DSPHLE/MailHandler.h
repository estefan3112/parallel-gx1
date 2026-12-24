/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DSPHLE_MAIL_HANDLER_H
#define CORE_HW_DSPHLE_MAIL_HANDLER_H

#include <stdint.h>

#include <boolean.h>
#include <queues/retro_deque.h>
#include <retro_inline.h>

#include "Core/HW/DSPInterface.h"

#ifdef __cplusplus
extern "C" {
#endif


/* A mail the HLE microcode wrote, and whether reading it raises the DSP interrupt */
typedef struct dsp_pending_mail
{
  uint32_t mail;
  bool interrupt; /* when it is read */
} dsp_pending_mail_t;
RETRO_DEQUE_DEFINE(dsp_pending_mails, dsp_pending_mail_t);

/* The mails of an HLE microcode, as the CPU reads them.
 *
 * The actual DSP only has a single pair of mail registers, and doesn't keep track of pending
 * mails. But for HLE, it's a lot easier to write all the mails that will be read ahead of time,
 * and then give them to the CPU in the requested order. One block, made with the handler: a burst
 * of mails is pushed and read back without allocating. */
typedef struct dsp_mail_handler
{
  dsp_pending_mails_t pending_mails;
  /* If no pending mail exists, the last mail that was read is returned, but with the top bit
   * (0x80000000) cleared. */
  uint32_t last_mail;
  /* When halted, the DSP itself is not running, but the last mail can be read. */
  bool halted;
  dsp_interface_t* dsp;
} dsp_mail_handler_t;

void dsp_mail_init(dsp_mail_handler_t* mh, dsp_interface_t* dsp);
void dsp_mail_deinit(dsp_mail_handler_t* mh);

/* A mail for the CPU; with interrupt, the DSP interrupt raised cycles_into_future from now if it
 * is the next to be read, or when the one before it is read.
 * TODO: figure out correct timing for interrupts rather than defaulting to "immediately." */
void dsp_mail_push(dsp_mail_handler_t* mh, uint32_t mail, bool interrupt, int cycles_into_future);

static INLINE void dsp_mail_set_halted(dsp_mail_handler_t* mh, bool halt)
{
  mh->halted = halt;
}

static INLINE bool dsp_mail_has_pending(const dsp_mail_handler_t* mh)
{
  return !dsp_pending_mails_empty(&mh->pending_mails);
}

/* Clear any pending mail from the current uCode. This is called by dsp_hle_set_ucode and
 * dsp_hle_swap_ucode. Since pending mail is an abstraction for DSPHLE and not something that
 * actually exists on real hardware, HLE implementations do not need to call this directly.
 * Note that this function does not reset last_mail, which will continue to read the same value
 * until the new uCode sends mail. */
static INLINE void dsp_mail_clear_pending(dsp_mail_handler_t* mh)
{
  dsp_pending_mails_clear(&mh->pending_mails);
}

uint16_t dsp_mail_read_high(dsp_mail_handler_t* mh);
uint16_t dsp_mail_read_low(dsp_mail_handler_t* mh);

#ifdef __cplusplus
}

struct pointer_wrap;
/* UCodes.cpp */
void dsp_mail_do_state(dsp_mail_handler_t* mh, struct pointer_wrap* p);
#endif

#endif
