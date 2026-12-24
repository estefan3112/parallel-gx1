/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCMEMCARD_GCMEMCARDDIRECTORY_H
#define CORE_HW_GCMEMCARD_GCMEMCARDDIRECTORY_H

/* A memory card kept as a folder of its saves, a .gci file for each */

#include <retro_common_api.h>

#include "Core/HW/GCMemcard/GCMemcard.h"

RETRO_BEGIN_DECLS

/* The card of the saves in the slot's folder, the running game's first. The folder is made if it
 * is not there, with the saves of the slot's raw card if that has a file. */
memory_card_t *gci_memcard_new(exi_slot_t slot, const memcard_header_data_t *header_data);
void gci_memcard_free(memory_card_t *card);
void gci_memcard_read(memory_card_t *card, u32 address, u32 length, u8 *dest);
void gci_memcard_write(memory_card_t *card, u32 address, u32 length, const u8 *src);
void gci_memcard_clear_block(memory_card_t *card, u32 address);
void gci_memcard_do_state(memory_card_t *card, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
