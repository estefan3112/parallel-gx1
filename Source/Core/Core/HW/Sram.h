/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/*-------------------------------------------------------------

system.h -- OS functions and initialization

Copyright (C) 2004
Michael Wiedenbauer (shagkur)
Dave Murphy (WinterMute)

This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any
damages arising from the use of this software.

Permission is granted to anyone to use this software for any
purpose, including commercial applications, and to alter it and
redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you
must not claim that you wrote the original software. If you use
this software in a product, an acknowledgment in the product
documentation would be appreciated but is not required.

2. Altered source versions must be plainly marked as such, and
must not be misrepresented as being the original software.

3. This notice may not be removed or altered from any source
distribution.


-------------------------------------------------------------*/

#ifndef CORE_HW_SRAM_H
#define CORE_HW_SRAM_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>
#include <retro_endianness.h>

RETRO_BEGIN_DECLS

typedef uint8_t CardFlashId[12];

/* the settings' flags */
#define SRAM_FLAG_STEREO 0x04            /* 0 = Mono, 1 = Stereo */
#define SRAM_FLAG_OOBE_DONE 0x08         /* If unset, IPL will ask user to configure settings */
#define SRAM_FLAG_BOOT_TO_MENU 0x40      /* Always display IPL menu on boot, even with a disc */
#define SRAM_FLAG_PROGRESSIVE_SCAN 0x80  /* Display Progressive Scan prompt if the game can */

#pragma pack(push, 1)

typedef struct sram_settings
{
   /* big-endian; covers [rtc_bias, flags] */
   uint16_t checksum_be;
   uint16_t checksum_inv_be;

   /* Unknown attributes */
   uint32_t ead0;
   uint32_t ead1;

   uint32_t rtc_bias;

   /* Pixel offset for VI */
   int8_t vi_horizontal_offset;

   /* Unknown attribute */
   uint8_t ntd;

   uint8_t language;
   uint8_t flags; /* SRAM_FLAG_* */
} sram_settings_t;

typedef struct sram_settings_ex
{
   /* Memorycard unlock flash ID */
   CardFlashId flash_id[2];
   /* Device IDs of last connected wireless devices */
   uint32_t wireless_kbd_id;
   uint16_t wireless_pad_id[4];
   /* Last non-recoverable error from DI */
   uint8_t di_error_code;
   uint8_t field_25;
   uint8_t flash_id_checksum[2];
   uint16_t gbs_mode;
   uint8_t field_3e[2];
} sram_settings_ex_t;

/* As the hardware has it: byte for byte what the IPL device reads and writes
 * (TODO determine real full sram size for gc/wii) */
typedef struct sram
{
   uint32_t rtc_be; /* big-endian */
   sram_settings_t settings;
   sram_settings_ex_t settings_ex;
} sram_t;

#pragma pack(pop)

typedef char sram_size_check[sizeof(sram_t) == 0x44 ? 1 : -1];

static INLINE void sram_set_rtc(sram_t *sram, uint32_t rtc)
{
   sram->rtc_be = swap_if_little32(rtc);
}

/* The whole as bytes */
static INLINE uint8_t *sram_bytes(sram_t *sram)
{
   return (uint8_t*)sram;
}

void sram_init(sram_t *sram, const char *filename);
void sram_set_card_flash_id(sram_t *sram, const uint8_t *buffer, int card_index);
void sram_fix_checksums(sram_t *sram);

RETRO_END_DECLS

#endif
