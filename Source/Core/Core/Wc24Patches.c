/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Wc24Patches.h"

#include <errno.h>
#include <locale.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"
#include "Core/CheatCodes.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"

/* A line "domain:replacement:is_kd" below a "$name" one */
typedef struct wc24_patch
{
   char *name;
   char *domain;
   char *replacement;
   bool enabled;
   bool is_kd;
} wc24_patch_t;

/* Without the region, which is the last byte */
static const uint64_t s_channels[] = {
   UINT64_C(0x0001000148415400), /* Nintendo Channel */
   UINT64_C(0x0001000248414600), /* Forecast Channel */
   UINT64_C(0x0001000248414700), /* News Channel */
   UINT64_C(0x0001000148414a00), /* Everybody Votes Channel */
   UINT64_C(0x0001000848414c00)  /* Region Select */
};

static wc24_patch_t *s_patches;
static size_t s_num_patches;
static size_t s_max_patches;

static char *copy_text(const char *text, size_t length)
{
   char *const copy = (char*)malloc(length + 1);
   if (copy)
   {
      memcpy(copy, text, length);
      copy[length] = '\0';
   }
   return copy;
}

static void free_patch(wc24_patch_t *patch)
{
   free(patch->name);
   free(patch->domain);
   free(patch->replacement);
}

static bool equals_no_case(const char *text, size_t length, const char *word)
{
   size_t i;
   for (i = 0; i < length; i++)
   {
      char c = text[i];
      if (c >= 'A' && c <= 'Z')
         c = (char)(c - 'A' + 'a');
      if (!word[i] || c != word[i])
         return false;
   }
   return word[length] == '\0';
}

/* True or false whatever the case, or a decimal number that is 1 or 0, with '.' or ',' as its
 * decimal separator */
static bool parse_bool(const char *text, size_t length, bool *out)
{
   char number[64];
   bool is_number = false;
   double value   = 0;

   if (length && length < sizeof(number))
   {
      const char point = *localeconv()->decimal_point;
      char *end        = NULL;
      size_t i;

      for (i = 0; i < length; i++)
         number[i] = (text[i] == '.' || text[i] == ',') ? point : text[i];
      number[length] = '\0';
      errno          = 0;
      value          = strtod(number, &end);
      is_number      = end != number && *end == '\0' && errno != ERANGE;
   }
   if ((is_number && value == 1) || equals_no_case(text, length, "true"))
      *out = true;
   else if ((is_number && value == 0) || equals_no_case(text, length, "false"))
      *out = false;
   else
      return false;
   return true;
}

static bool parse_patch(const char *text, size_t length, wc24_patch_t *patch)
{
   const char *fields[3];
   size_t lengths[3];
   size_t count = 0;
   size_t start = 0;

   while (start < length)
   {
      const char *const colon = (const char*)memchr(text + start, ':', length - start);
      const size_t end        = colon ? (size_t)(colon - text) : length;
      if (count == 3)
         return false;
      fields[count]    = text + start;
      lengths[count++] = end - start;
      start            = end + 1;
   }
   if (count != 3 || !parse_bool(fields[2], lengths[2], &patch->is_kd))
      return false;
   patch->domain      = copy_text(fields[0], lengths[0]);
   patch->replacement = copy_text(fields[1], lengths[1]);
   return true;
}

/* Takes the patch; dropped when out of memory */
static void add_patch(wc24_patch_t *patch)
{
   if (patch->name && patch->domain && patch->replacement && s_num_patches == s_max_patches)
   {
      const size_t max          = s_max_patches ? s_max_patches * 2 : 16;
      wc24_patch_t *const grown = (wc24_patch_t*)realloc(s_patches, max * sizeof(*grown));
      if (grown)
      {
         s_patches     = grown;
         s_max_patches = max;
      }
   }
   if (!patch->name || !patch->domain || !patch->replacement || s_num_patches == s_max_patches)
      free_patch(patch);
   else
      s_patches[s_num_patches++] = *patch;
}

static void read_patches(const struct ini_data *ini)
{
   const struct ini_section *const lines = ini_data_section_named(ini, "WC24Patch");
   const char *name                      = "";
   size_t name_length                    = 0;
   size_t i;

   for (i = 0; lines && i < lines->num_lines; i++)
   {
      const char *text;
      size_t length;

      if (!ini_section_line(lines, i, true, &text, &length) || !length)
         continue;
      if (text[0] == '$')
      {
         name        = text + 1;
         name_length = length - 1;
      }
      else
      {
         wc24_patch_t patch;
         memset(&patch, 0, sizeof(patch));
         if (parse_patch(text, length, &patch))
         {
            patch.name = copy_text(name, name_length);
            add_patch(&patch);
         }
      }
   }
   cheat_codes_read_enabled(ini, "WC24Patch", s_patches, s_num_patches, sizeof(*s_patches),
         offsetof(wc24_patch_t, name), offsetof(wc24_patch_t, enabled));
}

static bool runs_channel(void)
{
   const uint64_t title_id = core_config_title_id();
   const char region       = (char)(title_id & 0xff);
   size_t i;

   if (region != 'E' && region != 'J' && region != 'P')
      return false;
   for (i = 0; i < sizeof(s_channels) / sizeof(s_channels[0]); i++)
   {
      if ((title_id & ~UINT64_C(0xff)) == s_channels[i])
         return true;
   }
   return false;
}

void wc24_patches_reload(void)
{
   struct ini_data ini;
   size_t i;

   for (i = 0; i < s_num_patches; i++)
      free_patch(&s_patches[i]);
   free(s_patches);
   s_patches     = NULL;
   s_num_patches = 0;
   s_max_patches = 0;

   if (!runs_channel())
      return;
   ini_data_init(&ini);
   /* WiiLink's domains are in the default INI */
   if (config_get_bool(&MAIN_WII_WIILINK_ENABLE))
      core_config_load_default_ini(&ini);
   else
      core_config_load_user_ini(&ini);
   read_patches(&ini);
   ini_data_free(&ini);
}

const char *wc24_patch_domain(const char *domain, size_t length, bool is_kd)
{
   size_t i;
   for (i = 0; i < s_num_patches; i++)
   {
      const wc24_patch_t *const patch = &s_patches[i];
      if (patch->enabled && patch->is_kd == is_kd && strlen(patch->domain) == length
            && !memcmp(patch->domain, domain, length))
         return patch->replacement;
   }
   return NULL;
}

char *wc24_patch_payload(const char *payload, size_t size, size_t *patched_size)
{
   static const char header[] = "Host: ";
   const size_t header_size   = sizeof(header) - 1;
   size_t line                = 0;

   if (!s_num_patches)
      return NULL;
   while (line < size)
   {
      size_t end = line;

      while (end + 1 < size && (payload[end] != '\r' || payload[end + 1] != '\n'))
         end++;
      if (end + 1 >= size)
         end = size;
      if (size - line >= header_size && !memcmp(payload + line, header, header_size))
      {
         const size_t before = line + header_size;
         const char *domain;
         size_t length;
         char *patched;

         if (end < before)
            return NULL;
         domain = wc24_patch_domain(payload + before, end - before, false);
         if (!domain)
            return NULL;
         length  = strlen(domain);
         patched = (char*)malloc(before + length + (size - end) + 1);
         if (!patched)
            return NULL;
         memcpy(patched, payload, before);
         memcpy(patched + before, domain, length);
         memcpy(patched + before + length, payload + end, size - end);
         *patched_size          = before + length + (size - end);
         patched[*patched_size] = '\0';
         return patched;
      }
      line = end + 2;
   }
   return NULL;
}
