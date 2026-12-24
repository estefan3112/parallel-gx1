/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_IC_CARD_READER_H
#define CORE_HW_TRIFORCE_IC_CARD_READER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

#define IC_PAGE_SIZE 8u
#define IC_PAGES 256u

/* FYI: These are more like multiple RFID tags on a single card.
 * Avalon makes use of this for not yet fully understood reasons. */
#define IC_MAX_CARDS 4u

typedef struct ic_card
{
   u8 data[IC_PAGE_SIZE * IC_PAGES];
   u8 uid[IC_PAGE_SIZE];
   u8 is_halted; /* I believe "Halted" cards don't respond in "AntiCollision". */
} ic_card_t;

/* The IC card reader of Gekitou Pro Yakyuu, The Key of Avalon and Virtua Striker 4 (and 2006) */
typedef struct ic_card_reader
{
   tri_serial_t base; /* first */
   tri_queue_t *tx;   /* where the replies go, lent: its own, or the deck reader's it is behind */
   ic_card_t cards[IC_MAX_CARDS];
   u32 num_cards;     /* inserted: the first of cards */
   bool is_field_on;
   u8 slot;
   u8 eject_timer;
   /* Avalon spams InsertCheck when it's waiting for a card to be removed.
    * We listen for that to automatically remove the card. */
   u8 insert_check_count;
   char path[PATH_MAX_LENGTH]; /* scratch, for a file's name */
} ic_card_reader_t;

/* Freed with tri_serial_free */
ic_card_reader_t *ic_card_reader_new(u8 slot);
/* One that is all zero, part of another device, which replies go to the stream of */
void ic_card_reader_init(ic_card_reader_t *reader, u8 slot, tri_queue_t *tx);
void ic_card_reader_update(ic_card_reader_t *reader);
void ic_card_reader_do_state(ic_card_reader_t *reader, struct pointer_wrap *p);

bool ic_card_reader_has_card(const ic_card_reader_t *reader);
bool ic_card_reader_is_ejecting(const ic_card_reader_t *reader);
/* For a card to be inserted */
bool ic_card_reader_is_ready(const ic_card_reader_t *reader);
/* Neither does anything where it is so already */
void ic_card_reader_insert(ic_card_reader_t *reader);
void ic_card_reader_eject(ic_card_reader_t *reader);

RETRO_END_DECLS

#endif
