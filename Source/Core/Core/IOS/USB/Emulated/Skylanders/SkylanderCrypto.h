/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_SKYLANDER_CRYPTO_H
#define CORE_IOS_USB_SKYLANDER_CRYPTO_H

#include <retro_common_api.h>
#include <stddef.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* CRC-16/CCITT-FALSE */
uint16_t sky_crc16(const uint8_t *data, size_t size);
/* Each writes the 2-octet checksum of the area at data_start to output, in host order */
void sky_checksum_type1(const uint8_t *data_start, uint8_t *output);
void sky_checksum_type2(const uint8_t *data_start, uint8_t *output);
void sky_checksum_type3(const uint8_t *data_start, uint8_t *output);
void sky_checksum_type6(const uint8_t *data_start, uint8_t *output);
/* out: 11 octets, "XXXXX-XXXXX", or "N/A" padded with zeroes for code 0 */
void sky_toy_code(uint64_t code, uint8_t *out);

RETRO_END_DECLS

#endif
