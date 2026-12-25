/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/CheatCodes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"

void cheat_codes_read_enabled(const struct ini_data *ini, const char *section, void *codes,
      size_t count, size_t stride, size_t name_offset, size_t enabled_offset)
{
   int pass;

   for (pass = 0; pass < 2; pass++)
   {
      const bool enabled = pass == 0;
      const struct ini_section *lines;
      char section_name[64];
      size_t i;

      snprintf(section_name, sizeof(section_name), "%s_%s", section,
            enabled ? "Enabled" : "Disabled");
      lines = ini_data_section_named(ini, section_name);
      for (i = 0; lines && i < lines->num_lines; i++)
      {
         const char *text;
         size_t length;
         size_t c;

         if (!ini_section_line(lines, i, false, &text, &length) || !length || text[0] != '$')
            continue;
         for (c = 0; c < count; c++)
         {
            char *const code = (char*)codes + c * stride;
            const char *name;

            memcpy(&name, code + name_offset, sizeof(name));
            if (name && strlen(name) == length - 1 && !memcmp(name, text + 1, length - 1))
               memcpy(code + enabled_offset, &enabled, sizeof(enabled));
         }
      }
   }
}

void *cheat_codes_grow(void *items, uint32_t count, uint32_t *capacity, size_t size)
{
   void *grown;
   uint32_t room;

   if (count < *capacity)
      return items;
   room  = *capacity ? *capacity * 2 : 8;
   grown = realloc(items, room * size);
   if (grown)
      *capacity = room;
   return grown;
}

char *cheat_codes_copy_text(const char *text, size_t length)
{
   char *const copy = (char*)malloc(length + 1);
   if (copy)
   {
      memcpy(copy, text, length);
      copy[length] = '\0';
   }
   return copy;
}

bool cheat_codes_next_field(const char **text, size_t *length, char separator, const char **field,
      size_t *field_length)
{
   const char *at        = *text;
   const char *const end = at + *length;

   while (at < end && *at == separator)
      at++;
   *field = at;
   while (at < end && *at != separator)
      at++;
   *field_length = (size_t)(at - *field);
   *text         = at;
   *length       = (size_t)(end - at);
   return *field_length != 0;
}

bool cheat_codes_parse_hex(const char *field, size_t length, uint32_t *value)
{
   uint32_t parsed = 0;
   size_t i;

   for (i = 0; i < length; i++)
   {
      const char c = field[i];
      uint32_t digit;
      if (c >= '0' && c <= '9')
         digit = (uint32_t)(c - '0');
      else if (c >= 'A' && c <= 'F')
         digit = (uint32_t)(c - 'A' + 10);
      else if (c >= 'a' && c <= 'f')
         digit = (uint32_t)(c - 'a' + 10);
      else
         return false;
      if (parsed >> 28)
         return false;
      parsed = parsed << 4 | digit;
   }
   *value = parsed;
   return length != 0;
}
