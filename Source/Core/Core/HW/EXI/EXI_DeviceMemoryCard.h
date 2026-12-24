/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_MEMORY_CARD_H
#define CORE_HW_EXI_EXI_DEVICE_MEMORY_CARD_H

/* A memory card in its slot, as a program talks to it; the card itself is GCMemcard.h's */

#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"

RETRO_BEGIN_DECLS

struct core_timing;

/* The events have to be registered at boot: a state has those of CoreTiming before the expansion
 * interface's, and loses the ones not registered by then */
void exi_memory_card_register_events(struct core_timing *timing);
void exi_memory_card_forget_events(void);

/* The calls of EXI_Device.h */
exi_device_t *exi_memory_card_new(core_system_t *system, exi_slot_t slot, bool gci_folder,
      const memcard_header_data_t *header_data);
void exi_memory_card_free(exi_device_t *device);
void exi_memory_card_set_cs(exi_device_t *device, u32 cs);
bool exi_memory_card_is_interrupt_set(exi_device_t *device);
void exi_memory_card_transfer_byte(exi_device_t *device, u8 *byte);
void exi_memory_card_do_state(exi_device_t *device, struct pointer_wrap *p);
/* These have all the setup they need from the immediate writes before them, and are done whole
 * instead of a byte at a time */
void exi_memory_card_dma_read(exi_device_t *device, u32 address, u32 size);
void exi_memory_card_dma_write(exi_device_t *device, u32 address, u32 size);

/* The card leaves its slot, to be put back later: nothing it was doing goes on, and what it holds
 * stays */
void exi_memory_card_take_out(exi_device_t *device);
/* The card's own header data, or *header_data as it is where the card has none of that size */
void exi_memory_card_get_header(exi_device_t *device, memcard_header_data_t *header_data);
/* Whether the card, taken out, can stay for a state with this header data, which it takes when
 * it is still blank. False where the card is to be made anew: a GCI folder, or a card of another
 * size. */
bool exi_memory_card_take_header(exi_device_t *device, const memcard_header_data_t *header_data);

RETRO_END_DECLS

#endif
