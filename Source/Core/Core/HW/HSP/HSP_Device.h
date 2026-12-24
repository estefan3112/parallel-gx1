/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_HSP_HSP_DEVICE_H
#define CORE_HW_HSP_HSP_DEVICE_H

#include <stdint.h>

#include "Core/SystemC.h"

/* The bytes of a transfer; dspi_register_mmio ensures addresses are aligned to it */
#define HSP_TRANSFER_SIZE 32

/* The devices the port can hold; a state saves the type as an int */
enum
{
   HSP_DEVICE_NONE = 0,
   HSP_DEVICE_ARAM_EXPANSION,
   HSP_DEVICE_GBPLAYER
};

/* A device: its type, first in each device made on it */
typedef struct hsp_device
{
   int type;
} hsp_device_t;

#ifdef __cplusplus
extern "C" {
#endif

struct ct_event_type;
struct pointer_wrap;

/* The GB Player (HSP_DeviceGBPlayer.c). It is made for the system, and updated by the event,
 * which there is one of for each time the port is set up. */
struct ct_event_type *hsp_gbplayer_register_event(core_system_t *system);
hsp_device_t *hsp_gbplayer_new(core_system_t *system, struct ct_event_type *event);
void hsp_gbplayer_delete(hsp_device_t *device);
/* HSP_TRANSFER_SIZE bytes */
void hsp_gbplayer_read(hsp_device_t *device, uint32_t address, uint8_t *data);
void hsp_gbplayer_write(hsp_device_t *device, uint32_t address, const uint8_t *data);
void hsp_gbplayer_do_state(hsp_device_t *device, struct pointer_wrap *p);

#ifdef __cplusplus
}
#endif

#endif
