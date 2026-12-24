/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_TYPES_H
#define CORE_HW_EXI_EXI_TYPES_H

#include <boolean.h>
#include <retro_inline.h>

/* What can be in a slot. The settings and the states keep the numbers. */
typedef enum exi_device_type
{
   EXI_DEVICE_DUMMY = 0,
   EXI_DEVICE_MEMORY_CARD,
   EXI_DEVICE_MASK_ROM,
   EXI_DEVICE_AD16,
   EXI_DEVICE_MICROPHONE,
   EXI_DEVICE_ETHERNET,
   EXI_DEVICE_BASEBOARD,
   EXI_DEVICE_GECKO,
   /* Only when a device is made: a memory card that is a folder */
   EXI_DEVICE_MEMORY_CARD_FOLDER,
   EXI_DEVICE_AGP,
   EXI_DEVICE_ETHERNET_XLINK,
   EXI_DEVICE_ETHERNET_TAP_SERVER,
   EXI_DEVICE_ETHERNET_BUILT_IN,
   EXI_DEVICE_MODEM_TAP_SERVER,
   EXI_DEVICE_ETHERNET_IPC,
   EXI_DEVICE_NONE = 0xFF
} exi_device_type_t;

typedef enum exi_slot
{
   EXI_SLOT_A = 0,
   EXI_SLOT_B,
   EXI_SLOT_SP1,
   EXI_SLOT_SP2,
   EXI_SLOT_COUNT,
   EXI_SLOT_MEMCARD_COUNT = EXI_SLOT_SP1 /* the ones memory cards go in are the first */
} exi_slot_t;

static INLINE bool exi_slot_is_memcard(exi_slot_t slot)
{
   return slot == EXI_SLOT_A || slot == EXI_SLOT_B;
}

/* As messages print it */
static INLINE const char *exi_slot_name(exi_slot_t slot)
{
   static const char *const names[EXI_SLOT_COUNT] = {
      "Slot A", "Slot B", "Serial Port 1", "Serial Port 2"
   };
   return (unsigned)slot < EXI_SLOT_COUNT ? names[slot] : "Invalid";
}

#endif
