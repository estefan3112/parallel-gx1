/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_HSP_HSP_DEVICE_H
#define CORE_HW_HSP_HSP_DEVICE_H

#include <stdint.h>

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

/* The GB Player (HSP_DeviceGBPlayer.cpp): made for the system, read and written a transfer at a
 * time */
hsp_device_t *hsp_gbplayer_new(void);
void hsp_gbplayer_delete(hsp_device_t *device);
void hsp_gbplayer_read(hsp_device_t *device, uint32_t address, uint8_t *data);
void hsp_gbplayer_write(hsp_device_t *device, uint32_t address, const uint8_t *data);

/* What the port needs of its host (HSP_Device.cpp): the configured device and ARAM expansion
 * size */
int hsp_host_configured_device(void);
uint32_t hsp_host_aram_expansion_size(void);

#ifdef __cplusplus
}

struct pointer_wrap;

namespace HSP
{
/* The configuration's names of the devices */
enum class HSPDeviceType : int
{
  None = HSP_DEVICE_NONE,
  ARAMExpansion = HSP_DEVICE_ARAM_EXPANSION,
  GBPlayer = HSP_DEVICE_GBPLAYER,
};
}  // namespace HSP

/* HSP_DeviceGBPlayer.cpp */
void hsp_gbplayer_do_state(hsp_device_t* device, struct pointer_wrap* p);
#endif

#endif
