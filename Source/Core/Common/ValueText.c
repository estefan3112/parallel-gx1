/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/ValueText.h"

#include <errno.h>
#include <inttypes.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

static int value_text_is(const char *str, const char *word)
{
   for (; *str && *word; str++, word++)
   {
      char c = *str;
      if (c >= 'A' && c <= 'Z')
         c = (char)(c - 'A' + 'a');
      if (c != *word)
         return 0;
   }
   return !*str && !*word;
}

/* strtod/strtof read the decimal point of the host locale, so the separator is swapped for it */
static bool value_text_decimal(const char *str, char *buf, size_t size)
{
   const char *point = localeconv()->decimal_point;
   const size_t point_len = point && *point ? strlen(point) : 0;
   size_t len = 0;

   if (!*str)
      return false;
   for (; *str; str++)
   {
      if (*str == '.' || *str == ',')
      {
         if (!point_len || len + point_len >= size)
            return false;
         memcpy(buf + len, point, point_len);
         len += point_len;
      }
      else
      {
         if (len + 1 >= size)
            return false;
         buf[len++] = *str;
      }
   }
   buf[len] = '\0';
   return true;
}

bool common_value_parse_float(const char *str, float *output)
{
   char buf[64];
   char *end = NULL;
   float value;

   if (!value_text_decimal(str, buf, sizeof(buf)))
      return false;
   errno = 0;
   value = strtof(buf, &end);
   if (end == buf || *end != '\0' || errno == ERANGE)
      return false;
   *output = value;
   return true;
}

bool common_value_parse_double(const char *str, double *output)
{
   char buf[64];
   char *end = NULL;
   double value;

   if (!value_text_decimal(str, buf, sizeof(buf)))
      return false;
   errno = 0;
   value = strtod(buf, &end);
   if (end == buf || *end != '\0' || errno == ERANGE)
      return false;
   *output = value;
   return true;
}

bool common_value_parse_bool(const char *str, bool *output)
{
   float value;
   const bool is_float = common_value_parse_float(str, &value);

   if ((is_float && value == 1) || value_text_is(str, "true"))
      *output = true;
   else if ((is_float && value == 0) || value_text_is(str, "false"))
      *output = false;
   else
      return false;
   return true;
}

bool common_value_parse_signed(const char *str, int base, int64_t min, int64_t max, int64_t *output)
{
   char *end = NULL;
   int64_t value;

   errno = 0;
   value = (int64_t)strtoll(str, &end, base);
   if (!end || *end != '\0' || errno == ERANGE)
      return false;
   if (value < min || value > max)
      return false;
   *output = value;
   return true;
}

bool common_value_parse_unsigned(const char *str, int base, uint64_t max, uint64_t *output)
{
   char *end = NULL;
   uint64_t value;

   errno = 0;
   value = (uint64_t)strtoull(str, &end, base);
   if (!end || *end != '\0' || errno == ERANGE)
      return false;
   if (value > max)
      return false;
   *output = value;
   return true;
}

/* printf writes the decimal point of the host locale: it is made a '.' */
static void value_text_point(char *out)
{
   const char *point = localeconv()->decimal_point;
   size_t point_len;
   char *at;

   if (!point || !*point || (point[0] == '.' && !point[1]))
      return;
   point_len = strlen(point);
   at = strstr(out, point);
   if (!at)
      return;
   *at = '.';
   if (point_len > 1)
      memmove(at + 1, at + point_len, strlen(at + point_len) + 1);
}

void common_value_format_bool(char *out, size_t size, bool value)
{
   strlcpy(out, value ? "True" : "False", size);
}

void common_value_format_signed(char *out, size_t size, int64_t value)
{
   snprintf(out, size, "%" PRId64, value);
}

void common_value_format_u16(char *out, size_t size, uint16_t value)
{
   snprintf(out, size, "0x%04x", (unsigned)value);
}

void common_value_format_u32(char *out, size_t size, uint32_t value)
{
   snprintf(out, size, "0x%08x", (unsigned)value);
}

void common_value_format_u64(char *out, size_t size, uint64_t value)
{
   snprintf(out, size, "0x%016" PRIx64, value);
}

/* the decimal point, where the form has none: after the digits, not after a NaN or an exponent */
static void value_text_add_point(char *out, size_t size)
{
   if (!strpbrk(out, ".eEnN"))
      strlcat(out, ".0", size);
}

void common_value_format_float(char *out, size_t size, float value)
{
   int digits;
   for (digits = 1; digits <= 9; digits++)
   {
      float parsed;
      snprintf(out, size, "%.*g", digits, (double)value);
      value_text_point(out);
      if (common_value_parse_float(out, &parsed) && parsed == value)
         break;
   }
   value_text_add_point(out, size);
}

void common_value_format_double(char *out, size_t size, double value)
{
   int digits;
   for (digits = 1; digits <= 17; digits++)
   {
      double parsed;
      snprintf(out, size, "%.*g", digits, value);
      value_text_point(out);
      if (common_value_parse_double(out, &parsed) && parsed == value)
         break;
   }
   value_text_add_point(out, size);
}
