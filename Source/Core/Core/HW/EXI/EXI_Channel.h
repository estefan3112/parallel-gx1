/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_CHANNEL_H
#define CORE_HW_EXI_EXI_CHANNEL_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_Types.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct mmio_mapping;
struct pointer_wrap;

#define EXI_CHANNEL_DEVICES 3

/* A channel's registers, and the devices on it */
typedef struct exi_channel
{
   core_system_t *system;

   /* Owned; never NULL from init to shutdown, where an empty one is a device too */
   exi_device_t *devices[EXI_CHANNEL_DEVICES];
   /* Owned: a device that waits for the change that puts it in: a memory card that was taken out,
    * or one made ahead, where making it then would be work on the CPU thread in the middle of a
    * field */
   exi_device_t *ready_devices[EXI_CHANNEL_DEVICES];

   u32 id;

   /* STATE_TO_SAVE */
   u32 status;
   u32 dma_memory_address;
   u32 dma_length;
   u32 control;
   u32 imm_data;

   /* What a GCI folder's card is made with anew, when the slot changes between it and something
    * else or after a state is loaded. It is only vaguely related to the channel, but this makes
    * the cards. */
   memcard_header_data_t memcard_header_data;
} exi_channel_t;

void exi_channel_init(exi_channel_t *channel, core_system_t *system, u32 id,
      const memcard_header_data_t *header_data);
/* Its devices freed; the channel can be made again */
void exi_channel_shutdown(exi_channel_t *channel);

void exi_channel_register_mmio(exi_channel_t *channel, struct mmio_mapping *mmio, u32 base);

void exi_channel_send_transfer_complete(exi_channel_t *channel);

/* A new device, or the one that waits for this, in the place of the one there */
void exi_channel_add_device(exi_channel_t *channel, exi_device_type_t type, int device_num);
/* By the bits of the status register: NULL where they are not one device's */
exi_device_t *exi_channel_device(const exi_channel_t *channel, u32 chip_select);

bool exi_channel_is_causing_interrupt(exi_channel_t *channel);
/* Only for the interrupt of SP1, which goes to channel 2 */
void exi_channel_set_interrupt(exi_channel_t *channel, bool is_set);

void exi_channel_do_state(exi_channel_t *channel, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
