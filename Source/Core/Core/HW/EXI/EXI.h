// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <initializer_list>
#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Core/CoreTiming.h"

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
enum class EXIDeviceType : int;

enum
{
  MAX_EXI_CHANNELS = 3
};

enum class Slot : int
{
  A,
  B,
  SP1,
  SP2,
};
// Note: using auto here results in a false warning on GCC
// See https://gcc.gnu.org/bugzilla/show_bug.cgi?id=80351
constexpr std::initializer_list<Slot> SLOTS = {Slot::A, Slot::B, Slot::SP1, Slot::SP2};
constexpr auto MAX_SLOT = Slot::SP2;
constexpr std::initializer_list<Slot> MEMCARD_SLOTS = {Slot::A, Slot::B};
constexpr auto MAX_MEMCARD_SLOT = Slot::B;
constexpr bool IsMemcardSlot(Slot slot)
{
  return slot == Slot::A || slot == Slot::B;
}

u8 SlotToEXIChannel(Slot slot);
u8 SlotToEXIDevice(Slot slot);

// The slot's name, as messages print it.
constexpr const char* SlotName(Slot slot)
{
  constexpr const char* names[] = {"Slot A", "Slot B", "Serial Port 1", "Serial Port 2"};
  return static_cast<unsigned>(slot) < 4 ? names[static_cast<unsigned>(slot)] : "Invalid";
}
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
void exi_change_device(exi_t* exi, u8 channel, u8 device_num,
                       ExpansionInterface::EXIDeviceType device_type, ct_from_t from_thread);

static inline ExpansionInterface::CEXIChannel* exi_channel(const exi_t* exi, u32 index)
{
  return index < ExpansionInterface::MAX_EXI_CHANNELS ? exi->channels[index] : NULL;
}

ExpansionInterface::IEXIDevice* exi_device(const exi_t* exi, ExpansionInterface::Slot slot);
