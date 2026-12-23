// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI_Types.h"

struct pointer_wrap;
typedef struct sram sram_t;

namespace Core
{
class System;
}
typedef struct ct_event_type ct_event_type_t;
typedef struct mmio_mapping mmio_mapping_t;

namespace ExpansionInterface
{
class CEXIChannel;
class IEXIDevice;

enum
{
  MAX_EXI_CHANNELS = 3
};

u8 SlotToEXIChannel(exi_slot_t slot);
u8 SlotToEXIDevice(exi_slot_t slot);
}  // namespace ExpansionInterface

/* The expansion interface: its three channels, the devices on them made and changed, and their
 * interrupts. A plain struct and functions on it, as everything here is to be; the channels and
 * devices stay C++ (EXI_Channel.h, EXI_Device.h). */
typedef struct exi
{
  Core::System* system;

  ct_event_type_t* event_type_change_device;
  ct_event_type_t* event_type_update_interrupts;

  ExpansionInterface::CEXIChannel* channels[ExpansionInterface::MAX_EXI_CHANNELS]; /* owned */

  bool using_overridden_sram;
} exi_t;

/* Made with the system; gone with it, the channels too */
void exi_construct(exi_t* exi, Core::System* system);
void exi_destroy(exi_t* exi);

void exi_init(exi_t* exi, const sram_t* override_sram);
void exi_shutdown(exi_t* exi);
void exi_do_state(exi_t* exi, struct pointer_wrap* p);
void exi_register_mmio(exi_t* exi, mmio_mapping_t* mmio, u32 base);

void exi_update_interrupts(exi_t* exi);
void exi_schedule_update_interrupts(exi_t* exi, ct_from_t from, int cycles_late);

/* No device seen on the channel for a second, then @device_type */
void exi_change_device(exi_t* exi, u8 channel, u8 device_num, exi_device_type_t device_type,
                       ct_from_t from_thread);

static inline ExpansionInterface::CEXIChannel* exi_channel(const exi_t* exi, u32 index)
{
  return index < ExpansionInterface::MAX_EXI_CHANNELS ? exi->channels[index] : NULL;
}

ExpansionInterface::IEXIDevice* exi_device(const exi_t* exi, exi_slot_t slot);
