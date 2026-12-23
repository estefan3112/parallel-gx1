/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_HSP_HSP_H
#define CORE_HW_HSP_HSP_H

#include <stdint.h>

#include "Core/HW/HSP/HSP_Device.h"

/* The high speed port: the device on it, read and written a transfer at a time by ARAM DMA past
 * ARAM's end. */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct hsp
{
   /* made by hsp_set_device, destroyed when replaced or at shutdown */
   hsp_device_t *device;
} hsp_t;

/* Gone with the system, the device too */
void hsp_destroy(hsp_t *hsp);
/* The configured device */
void hsp_init(hsp_t *hsp);
void hsp_shutdown(hsp_t *hsp);

/* HSP_TRANSFER_SIZE bytes at address */
void hsp_read(hsp_t *hsp, uint32_t address, uint8_t *data);
void hsp_write(hsp_t *hsp, uint32_t address, const uint8_t *data);

/* A new device of type, an HSP_DEVICE_*, made before the old one goes */
void hsp_set_device(hsp_t *hsp, int type);

/* The memory of an ARAM expansion, and its size */
uint8_t *hsp_aram_expansion_memory(hsp_device_t *device, uint32_t *size);

#ifdef __cplusplus
}

struct pointer_wrap;
/* HSP_Device.cpp */
void hsp_do_state(hsp_t* hsp, struct pointer_wrap* p);
#endif

#endif
