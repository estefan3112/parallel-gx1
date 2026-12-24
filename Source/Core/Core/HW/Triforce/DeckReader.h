/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_DECK_READER_H
#define CORE_HW_TRIFORCE_DECK_READER_H

#include <retro_common_api.h>
#include <streams/file_stream.h>

#include "Core/HW/Triforce/ICCardReader.h"
#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

/* The serial deck reader of The Key of Avalon games.
 *
 * It seems that the IC Card Reader must be connected through the Deck Reader, which forwards
 * appropriate commands to it. Its responses go back to the baseboard as-is. It can't be the other
 * way around because the firmware's update sends many raw bytes. Unless that temporarily cuts off
 * the IC Card Reader ? */
typedef struct deck_reader
{
   tri_serial_t base; /* first */
   ic_card_reader_t ic_card_reader;
   u8 firmware_update_timeout; /* 0 when there is no update */
   RFILE *firmware_dump;
} deck_reader_t;

/* Freed with tri_serial_free */
deck_reader_t *deck_reader_new(void);
void deck_reader_deinit(deck_reader_t *reader);
void deck_reader_update(deck_reader_t *reader);
void deck_reader_do_state(deck_reader_t *reader, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
