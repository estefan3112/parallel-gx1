/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_H
#define CORE_HW_EXI_EXI_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_Types.h"
#include "Core/HW/Sram.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct mmio_mapping;
struct pointer_wrap;

#define EXI_MAX_CHANNELS 3

/* The expansion interface: its three channels, the devices on them made and changed, and their
 * interrupts. A plain struct and functions on it, as everything here is to be. */
typedef struct exi
{
   core_system_t *system;

   ct_event_type_t *event_type_change_device;
   ct_event_type_t *event_type_update_interrupts;

   exi_channel_t channels[EXI_MAX_CHANNELS];

   bool using_overridden_sram;
} exi_t;

/* Made with the system; gone with it, the devices too */
void exi_construct(exi_t *exi, core_system_t *system);
void exi_destroy(exi_t *exi);

void exi_init(exi_t *exi, const sram_t *override_sram);
void exi_shutdown(exi_t *exi);
void exi_do_state(exi_t *exi, struct pointer_wrap *p);
void exi_register_mmio(exi_t *exi, struct mmio_mapping *mmio, u32 base);

void exi_update_interrupts(exi_t *exi);
void exi_schedule_update_interrupts(exi_t *exi, ct_from_t from, int cycles_late);

/* No device seen on the channel for a second, then one of type */
void exi_change_device(exi_t *exi, u8 channel, u8 device_num, exi_device_type_t type,
      ct_from_t from);

/* What is in a slot; NULL while the emulated machine is off */
exi_device_t *exi_slot_device(const exi_t *exi, exi_slot_t slot);
/* The device in the slot is done with a transfer it delayed the completion of */
void exi_send_transfer_complete(exi_t *exi, exi_slot_t slot);

RETRO_END_DECLS

#endif
