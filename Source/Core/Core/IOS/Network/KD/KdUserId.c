/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdUserId.h"

#include <stddef.h>
#include <string.h>

#define UNKNOWN 7u

#define ID_BITS UINT64_C(0x001fffffffffffff)

typedef struct named_code
{
   char name[4];
   uint8_t code;
} named_code_t;

static uint32_t find_code(const named_code_t *codes, size_t count, const char *name)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      if (!strcmp(codes[i].name, name))
         return codes[i].code;
   }
   return UNKNOWN;
}

/* 11 bits of CRC behind the 43 upper ones */
static uint64_t crc_of(uint64_t value)
{
   int i;
   for (i = 0; i <= 42; i++)
   {
      if ((value >> (52 - i)) & 1)
         value ^= UINT64_C(0x635) << (42 - i);
   }
   return value;
}

bool kd_make_user_id(uint32_t console_id, uint32_t generation, const char *area,
      const char *model, uint64_t *user_id)
{
   static const named_code_t areas[] = {
      { "JPN", 0 }, { "USA", 1 }, { "EUR", 2 }, { "AUS", 2 }, { "BRA", 1 }, { "TWN", 3 },
      { "ROC", 3 }, { "KOR", 4 }, { "HKG", 5 }, { "ASI", 5 }, { "LTN", 1 }, { "SAF", 2 },
      { "CHN", 6 }
   };
   static const named_code_t models[] = {
      { "RVT", 0 }, { "RVV", 0 }, { "RVL", 1 }, { "RVD", 2 }
   };
   /* What the halves of a byte become, and where the bytes go */
   static const uint8_t nibbles[16] = {
      0x4, 0xb, 0x7, 0x9, 0xf, 0x1, 0xd, 0x3, 0xc, 0x2, 0x6, 0xe, 0x8, 0x0, 0xa, 0x5
   };
   static const uint8_t positions[6] = { 1, 5, 0, 4, 2, 3 };
   const uint64_t plain =
         ((uint64_t)find_code(areas, sizeof(areas) / sizeof(areas[0]), area) << 50)
         | ((uint64_t)find_code(models, sizeof(models) / sizeof(models[0]), model) << 47)
         | ((uint64_t)console_id << 15) | ((uint64_t)(generation & 0xff) << 10);
   uint64_t mixed = (plain | (crc_of(plain) & 0xffffffff)) ^ UINT64_C(0xb3b3b3b3b3b3);
   uint64_t id;
   int i;

   mixed = (mixed >> 10) | ((mixed & 0x3ff) << 43);
   id    = mixed & ~UINT64_C(0xffffffffffff);
   for (i = 0; i < 6; i++)
   {
      const unsigned byte = (unsigned)(mixed >> (i * 8)) & 0xff;
      id |= (uint64_t)((nibbles[byte >> 4] << 4) | nibbles[byte & 0xf]) << (positions[i] * 8);
   }
   id       = ((id & ID_BITS) << 1) | ((id >> 52) & 1);
   *user_id = (id ^ UINT64_C(0x5e5e5e5e5e5e)) & ID_BITS;
   return *user_id <= UINT64_C(9999999999999999);
}
