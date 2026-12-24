/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCMEMCARD_GCMEMCARDRAW_H
#define CORE_HW_GCMEMCARD_GCMEMCARDRAW_H

/* A memory card kept in one file, as it is */

#include <retro_common_api.h>

#include "Core/HW/GCMemcard/GCMemcard.h"

RETRO_BEGIN_DECLS

/* The card in the slot's file, or a new one with this header, which has no file until something
 * is written to it */
memory_card_t *raw_memcard_new(exi_slot_t slot, const memcard_header_data_t *header_data);
void raw_memcard_free(memory_card_t *card);
void raw_memcard_read(memory_card_t *card, u32 address, u32 length, u8 *dest);
void raw_memcard_write(memory_card_t *card, u32 address, u32 length, const u8 *src);
void raw_memcard_clear_block(memory_card_t *card, u32 address);
void raw_memcard_clear_all(memory_card_t *card);
/* Formats the card with this header, of its size, unless it was written to */
void raw_memcard_take_header(memory_card_t *card, const memcard_header_data_t *header_data);
void raw_memcard_do_state(memory_card_t *card, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
