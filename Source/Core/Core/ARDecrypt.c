/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Most of the code in this file is from:
 * GCNcrypt - GameCube AR Crypto Program
 * Copyright (C) 2003-2004 Parasyte */

#include "Core/ARDecrypt.h"

#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>

#include "Common/Logging/LogManager.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

/* The value of a character is where it is: the last four are read as 1, 1, 0 and 5 */
static const char s_alphabet[] = "0123456789ABCDEFGHJKMNPQRTUVWXYZILOS";

static const uint16_t s_crc_high[0x10] = {
   0x0000, 0x1081, 0x2102, 0x3183, 0x4204, 0x5285, 0x6306, 0x7387,
   0x8408, 0x9489, 0xa50a, 0xb58b, 0xc60c, 0xd68d, 0xe70e, 0xf78f
};
static const uint16_t s_crc_low[0x10] = {
   0x0000, 0x1189, 0x2312, 0x329b, 0x4624, 0x57ad, 0x6536, 0x74bf,
   0x8c48, 0x9dc1, 0xaf5a, 0xbed3, 0xca6c, 0xdbe5, 0xe97e, 0xf8f7
};

/* The cipher is DES, in this form of it, with one key: its rounds' keys, in the order that
 * decrypts */
static const uint32_t s_keys[0x20] = {
   0x151e213d, 0x34053f12, 0x0316383e, 0x271e343a, 0x03293a24, 0x3e1c2f35, 0x3f210237, 0x21112729,
   0x0d1e1716, 0x213a3d2d, 0x2b0a161b, 0x1e1a291f, 0x3a21393f, 0x3837180d, 0x19143107, 0x29233a36,
   0x393e3f2f, 0x25242012, 0x21192d3c, 0x16362627, 0x24212a0e, 0x0b3d2f23, 0x1e2e2e13, 0x0124370d,
   0x2c1a171a, 0x340e0e1d, 0x2703363b, 0x1a2f1c06, 0x16262f1d, 0x39311834, 0x1f35372c, 0x2029111b
};

static const uint32_t s_boxes[8][0x40] = {
   {
   0x01010400, 0x00000000, 0x00010000, 0x01010404, 0x01010004, 0x00010404, 0x00000004, 0x00010000,
   0x00000400, 0x01010400, 0x01010404, 0x00000400, 0x01000404, 0x01010004, 0x01000000, 0x00000004,
   0x00000404, 0x01000400, 0x01000400, 0x00010400, 0x00010400, 0x01010000, 0x01010000, 0x01000404,
   0x00010004, 0x01000004, 0x01000004, 0x00010004, 0x00000000, 0x00000404, 0x00010404, 0x01000000,
   0x00010000, 0x01010404, 0x00000004, 0x01010000, 0x01010400, 0x01000000, 0x01000000, 0x00000400,
   0x01010004, 0x00010000, 0x00010400, 0x01000004, 0x00000400, 0x00000004, 0x01000404, 0x00010404,
   0x01010404, 0x00010004, 0x01010000, 0x01000404, 0x01000004, 0x00000404, 0x00010404, 0x01010400,
   0x00000404, 0x01000400, 0x01000400, 0x00000000, 0x00010004, 0x00010400, 0x00000000, 0x01010004
   },
   {
   0x80108020, 0x80008000, 0x00008000, 0x00108020, 0x00100000, 0x00000020, 0x80100020, 0x80008020,
   0x80000020, 0x80108020, 0x80108000, 0x80000000, 0x80008000, 0x00100000, 0x00000020, 0x80100020,
   0x00108000, 0x00100020, 0x80008020, 0x00000000, 0x80000000, 0x00008000, 0x00108020, 0x80100000,
   0x00100020, 0x80000020, 0x00000000, 0x00108000, 0x00008020, 0x80108000, 0x80100000, 0x00008020,
   0x00000000, 0x00108020, 0x80100020, 0x00100000, 0x80008020, 0x80100000, 0x80108000, 0x00008000,
   0x80100000, 0x80008000, 0x00000020, 0x80108020, 0x00108020, 0x00000020, 0x00008000, 0x80000000,
   0x00008020, 0x80108000, 0x00100000, 0x80000020, 0x00100020, 0x80008020, 0x80000020, 0x00100020,
   0x00108000, 0x00000000, 0x80008000, 0x00008020, 0x80000000, 0x80100020, 0x80108020, 0x00108000
   },
   {
   0x00000208, 0x08020200, 0x00000000, 0x08020008, 0x08000200, 0x00000000, 0x00020208, 0x08000200,
   0x00020008, 0x08000008, 0x08000008, 0x00020000, 0x08020208, 0x00020008, 0x08020000, 0x00000208,
   0x08000000, 0x00000008, 0x08020200, 0x00000200, 0x00020200, 0x08020000, 0x08020008, 0x00020208,
   0x08000208, 0x00020200, 0x00020000, 0x08000208, 0x00000008, 0x08020208, 0x00000200, 0x08000000,
   0x08020200, 0x08000000, 0x00020008, 0x00000208, 0x00020000, 0x08020200, 0x08000200, 0x00000000,
   0x00000200, 0x00020008, 0x08020208, 0x08000200, 0x08000008, 0x00000200, 0x00000000, 0x08020008,
   0x08000208, 0x00020000, 0x08000000, 0x08020208, 0x00000008, 0x00020208, 0x00020200, 0x08000008,
   0x08020000, 0x08000208, 0x00000208, 0x08020000, 0x00020208, 0x00000008, 0x08020008, 0x00020200
   },
   {
   0x00802001, 0x00002081, 0x00002081, 0x00000080, 0x00802080, 0x00800081, 0x00800001, 0x00002001,
   0x00000000, 0x00802000, 0x00802000, 0x00802081, 0x00000081, 0x00000000, 0x00800080, 0x00800001,
   0x00000001, 0x00002000, 0x00800000, 0x00802001, 0x00000080, 0x00800000, 0x00002001, 0x00002080,
   0x00800081, 0x00000001, 0x00002080, 0x00800080, 0x00002000, 0x00802080, 0x00802081, 0x00000081,
   0x00800080, 0x00800001, 0x00802000, 0x00802081, 0x00000081, 0x00000000, 0x00000000, 0x00802000,
   0x00002080, 0x00800080, 0x00800081, 0x00000001, 0x00802001, 0x00002081, 0x00002081, 0x00000080,
   0x00802081, 0x00000081, 0x00000001, 0x00002000, 0x00800001, 0x00002001, 0x00802080, 0x00800081,
   0x00002001, 0x00002080, 0x00800000, 0x00802001, 0x00000080, 0x00800000, 0x00002000, 0x00802080
   },
   {
   0x00000100, 0x02080100, 0x02080000, 0x42000100, 0x00080000, 0x00000100, 0x40000000, 0x02080000,
   0x40080100, 0x00080000, 0x02000100, 0x40080100, 0x42000100, 0x42080000, 0x00080100, 0x40000000,
   0x02000000, 0x40080000, 0x40080000, 0x00000000, 0x40000100, 0x42080100, 0x42080100, 0x02000100,
   0x42080000, 0x40000100, 0x00000000, 0x42000000, 0x02080100, 0x02000000, 0x42000000, 0x00080100,
   0x00080000, 0x42000100, 0x00000100, 0x02000000, 0x40000000, 0x02080000, 0x42000100, 0x40080100,
   0x02000100, 0x40000000, 0x42080000, 0x02080100, 0x40080100, 0x00000100, 0x02000000, 0x42080000,
   0x42080100, 0x00080100, 0x42000000, 0x42080100, 0x02080000, 0x00000000, 0x40080000, 0x42000000,
   0x00080100, 0x02000100, 0x40000100, 0x00080000, 0x00000000, 0x40080000, 0x02080100, 0x40000100
   },
   {
   0x20000010, 0x20400000, 0x00004000, 0x20404010, 0x20400000, 0x00000010, 0x20404010, 0x00400000,
   0x20004000, 0x00404010, 0x00400000, 0x20000010, 0x00400010, 0x20004000, 0x20000000, 0x00004010,
   0x00000000, 0x00400010, 0x20004010, 0x00004000, 0x00404000, 0x20004010, 0x00000010, 0x20400010,
   0x20400010, 0x00000000, 0x00404010, 0x20404000, 0x00004010, 0x00404000, 0x20404000, 0x20000000,
   0x20004000, 0x00000010, 0x20400010, 0x00404000, 0x20404010, 0x00400000, 0x00004010, 0x20000010,
   0x00400000, 0x20004000, 0x20000000, 0x00004010, 0x20000010, 0x20404010, 0x00404000, 0x20400000,
   0x00404010, 0x20404000, 0x00000000, 0x20400010, 0x00000010, 0x00004000, 0x20400000, 0x00404010,
   0x00004000, 0x00400010, 0x20004010, 0x00000000, 0x20404000, 0x20000000, 0x00400010, 0x20004010
   },
   {
   0x00200000, 0x04200002, 0x04000802, 0x00000000, 0x00000800, 0x04000802, 0x00200802, 0x04200800,
   0x04200802, 0x00200000, 0x00000000, 0x04000002, 0x00000002, 0x04000000, 0x04200002, 0x00000802,
   0x04000800, 0x00200802, 0x00200002, 0x04000800, 0x04000002, 0x04200000, 0x04200800, 0x00200002,
   0x04200000, 0x00000800, 0x00000802, 0x04200802, 0x00200800, 0x00000002, 0x04000000, 0x00200800,
   0x04000000, 0x00200800, 0x00200000, 0x04000802, 0x04000802, 0x04200002, 0x04200002, 0x00000002,
   0x00200002, 0x04000000, 0x04000800, 0x00200000, 0x04200800, 0x00000802, 0x00200802, 0x04200800,
   0x00000802, 0x04000002, 0x04200802, 0x04200000, 0x00200800, 0x00000000, 0x00000002, 0x04200802,
   0x00000000, 0x00200802, 0x04200000, 0x00000800, 0x04000002, 0x04000800, 0x00000800, 0x00200002
   },
   {
   0x10001040, 0x00001000, 0x00040000, 0x10041040, 0x10000000, 0x10001040, 0x00000040, 0x10000000,
   0x00040040, 0x10040000, 0x10041040, 0x00041000, 0x10041000, 0x00041040, 0x00001000, 0x00000040,
   0x10040000, 0x10000040, 0x10001000, 0x00001040, 0x00041000, 0x00040040, 0x10040040, 0x10041000,
   0x00001040, 0x00000000, 0x00000000, 0x10040040, 0x10000040, 0x10001000, 0x00041040, 0x00040000,
   0x00041040, 0x00040000, 0x10041000, 0x00001000, 0x00000040, 0x10040040, 0x00001000, 0x00041040,
   0x10001000, 0x00000040, 0x10000040, 0x10040000, 0x10040040, 0x10000000, 0x00040000, 0x10001040,
   0x00000000, 0x10041040, 0x00040040, 0x10000040, 0x10040000, 0x10001000, 0x10001040, 0x00000000,
   0x10041040, 0x00041000, 0x00041000, 0x00001040, 0x00001040, 0x00040040, 0x10000000, 0x10041000
   }
};

static INLINE uint32_t rotate_left(uint32_t value, unsigned bits)
{
   return value << bits | value >> (32 - bits);
}

static INLINE uint32_t rotate_right(uint32_t value, unsigned bits)
{
   return value >> bits | value << (32 - bits);
}

/* The bits of the mask change places between the two */
static INLINE void exchange(uint32_t *a, uint32_t *b, uint32_t mask)
{
   const uint32_t bits = (*a ^ *b) & mask;
   *a ^= bits;
   *b ^= bits;
}

static uint32_t cipher_round(uint32_t half, const uint32_t *keys)
{
   const uint32_t a = rotate_right(half, 4) ^ keys[0];
   const uint32_t b = half ^ keys[1];
   return    s_boxes[6][a & 0x3f] ^ s_boxes[4][(a >> 8) & 0x3f]
           ^ s_boxes[2][(a >> 16) & 0x3f] ^ s_boxes[0][(a >> 24) & 0x3f]
           ^ s_boxes[7][b & 0x3f] ^ s_boxes[5][(b >> 8) & 0x3f]
           ^ s_boxes[3][(b >> 16) & 0x3f] ^ s_boxes[1][(b >> 24) & 0x3f];
}

static void decrypt_line(uint32_t *line)
{
   uint32_t a = common_swap32(line[0]);
   uint32_t b = common_swap32(line[1]);
   unsigned i;

   b = rotate_left(b, 4);
   exchange(&a, &b, 0xf0f0f0f0);
   b = rotate_right(b, 20);
   exchange(&a, &b, 0xffff0000);
   b = rotate_right(b, 18);
   exchange(&a, &b, 0x33333333);
   b = rotate_right(b, 6);
   exchange(&a, &b, 0x00ff00ff);
   b = rotate_left(b, 9);
   exchange(&a, &b, 0xaaaaaaaa);
   a = rotate_left(a, 1);

   for (i = 0; i < 32; i += 4)
   {
      a ^= cipher_round(b, &s_keys[i]);
      b ^= cipher_round(a, &s_keys[i + 2]);
   }

   b = rotate_right(b, 1);
   exchange(&a, &b, 0xaaaaaaaa);
   a = rotate_right(a, 9);
   exchange(&a, &b, 0x00ff00ff);
   a = rotate_left(a, 6);
   exchange(&a, &b, 0x33333333);
   a = rotate_left(a, 18);
   exchange(&a, &b, 0xffff0000);
   a = rotate_left(a, 20);
   exchange(&a, &b, 0xf0f0f0f0);
   a = rotate_right(a, 4);

   line[0] = common_swap32(b);
   line[1] = common_swap32(a);
}

/* What the first line's first digit is to be: a nibble-wise CRC-16/KERMIT, folded */
static uint32_t verification_digit(const uint32_t *words, size_t count)
{
   uint32_t crc = 0;
   size_t i;
   for (i = 0; i < count; i++)
   {
      unsigned shift;
      for (shift = 0; shift < 32; shift += 8)
      {
         const uint32_t index = ((words[i] >> shift) ^ crc) & 0xff;
         crc = s_crc_high[index >> 4] ^ s_crc_low[index & 0xf] ^ (crc >> 8);
      }
   }
   return (crc >> 12 ^ crc >> 8 ^ crc >> 4 ^ crc) & 0xf;
}

/* A character's five bits; false for one no line has */
static bool character_value(char c, uint32_t *value)
{
   const char upper        = common_char_to_upper(c);
   const char *const found = upper ? strchr(s_alphabet, upper) : NULL;
   if (!found)
      return false;
   *value = (uint32_t)(found - s_alphabet);
   if (*value >= 32)
      *value = *value == 34 ? 0 : *value == 35 ? 5 : 1;
   return true;
}

/* A line's two words; false when its last bit is not their parity, or it is no such line */
static bool convert_line(const char *line, uint32_t *words)
{
   uint32_t values[AR_ENCRYPTED_LINE_SIZE];
   uint32_t parity;
   unsigned i;

   for (i = 0; i < AR_ENCRYPTED_LINE_SIZE; i++)
   {
      if (!character_value(line[i], &values[i]))
         return false;
   }
   words[0] = values[6] >> 3;
   words[1] = values[12] >> 1;
   for (i = 0; i < 6; i++)
   {
      words[0] |= values[i] << ((5 - i) * 5 + 2);
      words[1] |= values[i + 6] << ((5 - i) * 5 + 4);
   }

   parity  = words[0] ^ words[1];
   parity ^= parity >> 16;
   parity ^= parity >> 8;
   parity ^= parity >> 4;
   parity ^= parity >> 2;
   parity ^= parity >> 1;
   return (parity & 1) == (values[12] & 1);
}

void ar_decrypt_code(const char *encrypted_lines, size_t count, ar_code_t *code)
{
   uint32_t *const words = count ? (uint32_t*)malloc(count * 2 * sizeof(*words)) : NULL;
   uint32_t digit;
   size_t i;

   if (!words)
      return;
   for (i = 0; i < count; i++)
   {
      const char *const line = encrypted_lines + i * AR_ENCRYPTED_LINE_SIZE;
      if (!convert_line(line, &words[i * 2]))
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Action Replay Code Decryption Error:\nParity Check Failed\n\nCulprit Code:\n%.13s",
               line);
         free(words);
         return;
      }
      decrypt_line(&words[i * 2]);
   }

   digit     = words[0] >> 28;
   words[0] &= 0x0fffffff;
   if (digit == verification_digit(words, count * 2))
   {
      /* The first line is only for this */
      common_log(COMMON_LOG_LINFO, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
            "Decrypted AR Code: GameID:%08X Region:%u", (unsigned)(words[0] >> 17),
            (unsigned)(words[1] >> 28 & 3));
      i = 1;
   }
   else
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
            "Decryption Error: CRC Check Failed. "
            "First Code in Block (should be verification code): %.13s", encrypted_lines);
      i = 0;
   }
   for (; i < count; i++)
      ar_code_add_line(code, words[i * 2], words[i * 2 + 1]);
   free(words);
}
