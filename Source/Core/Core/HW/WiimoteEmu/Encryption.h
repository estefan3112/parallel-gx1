/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_ENCRYPTION_H
#define CORE_HW_WIIMOTEEMU_ENCRYPTION_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef uint8_t wm_sbox_t[256];

/* An extension's encryption tables */
typedef struct wm_encryption_key
{
   uint8_t ft[8];
   uint8_t sb[8];
} wm_encryption_key_t;

void wm_encryption_key_encrypt(const wm_encryption_key_t *key, uint8_t *data, uint32_t addr,
                               uint32_t len);

/* The tables from the 16 bytes at 0x40 of an extension's register */
void wm_generate_extension_key(wm_encryption_key_t *result, const uint8_t *ext_key,
                               bool third_party);

RETRO_END_DECLS

#endif
