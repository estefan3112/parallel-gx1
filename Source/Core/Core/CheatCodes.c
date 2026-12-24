/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/CheatCodes.h"

#include <stdio.h>
#include <string.h>

#include <boolean.h>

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
