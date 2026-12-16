/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/NandPaths.h"

#include <stdio.h>
#include <string.h>

/* dir + "%08x/%08x" of the title ID + suffix */
static void nand_title_id_path(const char *dir, uint64_t title_id, const char *suffix, char *out,
                               size_t out_size)
{
   snprintf(out, out_size, "%s%08x/%08x%s", dir, (unsigned)(uint32_t)(title_id >> 32),
            (unsigned)(uint32_t)title_id, suffix);
}

void common_nand_import_title_path(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/import/", title_id, "", out, out_size);
}

void common_nand_ticket_file_name(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/ticket/", title_id, ".tik", out, out_size);
}

void common_nand_v1_ticket_file_name(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/ticket/", title_id, ".tv1", out, out_size);
}

void common_nand_title_path(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/title/", title_id, "", out, out_size);
}

void common_nand_title_data_path(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/title/", title_id, "/data", out, out_size);
}

void common_nand_title_data_file_path(uint64_t title_id, const char *file_name, char *out,
                                      size_t out_size)
{
   snprintf(out, out_size, "/title/%08x/%08x/data/%s", (unsigned)(uint32_t)(title_id >> 32),
            (unsigned)(uint32_t)title_id, file_name);
}

void common_nand_title_content_path(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/title/", title_id, "/content", out, out_size);
}

void common_nand_title_content_file_path(uint64_t title_id, const char *file_name, char *out,
                                         size_t out_size)
{
   snprintf(out, out_size, "/title/%08x/%08x/content/%s", (unsigned)(uint32_t)(title_id >> 32),
            (unsigned)(uint32_t)title_id, file_name);
}

void common_nand_tmd_file_name(uint64_t title_id, char *out, size_t out_size)
{
   nand_title_id_path("/title/", title_id, "/content/title.tmd", out, out_size);
}

static bool nand_is_illegal_character(char c)
{
   switch (c)
   {
      case '\"':
      case '*':
      case '/':
      case ':':
      case '<':
      case '>':
      case '?':
      case '\\':
      case '|':
      case '\x7f':
         return true;
      default:
         return (unsigned char)c <= 0x1F;
   }
}

/* Appends size bytes of text to out at *length, as long as they fit with a terminator after
 * them. */
static bool nand_append(char *out, size_t out_size, size_t *length, const char *text, size_t size)
{
   if (size >= out_size - *length)
      return false;
   memcpy(out + *length, text, size);
   *length += size;
   return true;
}

/* The escaped size bytes at name, appended to out */
static bool nand_append_escaped_file_name(char *out, size_t out_size, size_t *length,
                                          const char *name, size_t size)
{
   size_t i;
   bool only_dots = true;
   for (i = 0; i < size; i++)
   {
      if (name[i] != '.')
      {
         only_dots = false;
         break;
      }
   }

   /* Prevent paths from containing special names like ., .., ..., ...., and so on */
   if (only_dots)
   {
      for (i = 0; i < size; i++)
      {
         if (!nand_append(out, out_size, length, "__2e__", 6))
            return false;
      }
      return true;
   }

   /* Double underscores are escaped first, since escape sequences use them; the escape of a
    * double underscore holds no character that needs escaping itself. */
   for (i = 0; i < size; i++)
   {
      const char c = name[i];
      if (c == '_' && i + 1 < size && name[i + 1] == '_')
      {
         if (!nand_append(out, out_size, length, "__5f____5f__", 12))
            return false;
         i++;
      }
      else if (nand_is_illegal_character(c))
      {
         char escaped[8];
         snprintf(escaped, sizeof(escaped), "__%02x__", (unsigned)(unsigned char)c);
         if (!nand_append(out, out_size, length, escaped, 6))
            return false;
      }
      else if (!nand_append(out, out_size, length, &c, 1))
         return false;
   }
   return true;
}

bool common_nand_escape_file_name(const char *name, size_t size, char *out, size_t out_size)
{
   size_t length = 0;
   bool fits;
   if (out_size == 0)
      return false;
   fits = nand_append_escaped_file_name(out, out_size, &length, name, size);
   /* An append that does not fit writes nothing, so what is there is whole and leaves room. */
   out[length] = '\0';
   return fits;
}

bool common_nand_escape_path(const char *path, char *out, size_t out_size)
{
   /* The path's '/'-separated parts escaped and joined by '/', where a part ends at each '/' and
    * the last ends with the path, so a trailing '/' leaves no empty part after it. */
   const size_t path_length = strlen(path);
   size_t length = 0;
   size_t start = 0;
   bool first = true;

   if (out_size == 0)
      return false;
   while (start < path_length)
   {
      const char *const slash = (const char *)memchr(path + start, '/', path_length - start);
      const size_t end = slash ? (size_t)(slash - path) : path_length;
      if (!first && !nand_append(out, out_size, &length, "/", 1))
         return false;
      first = false;
      if (!nand_append_escaped_file_name(out, out_size, &length, path + start, end - start))
         return false;
      start = end + 1;
   }
   out[length] = '\0';
   return true;
}

static int nand_hex_digit_value(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
   if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
   return -1;
}

size_t common_nand_unescape_file_name(char *name, size_t length)
{
   size_t pos;

   /* Replace escape sequences of the format "__3f__" with the ASCII character defined by the
    * escape sequence's hex digits. A single leading hex digit is enough. */
   for (pos = 0; pos + 1 < length; pos++)
   {
      int high, low;
      if (name[pos] != '_' || name[pos + 1] != '_')
         continue;
      if (pos + 6 > length || name[pos + 4] != '_' || name[pos + 5] != '_')
         continue;
      high = nand_hex_digit_value(name[pos + 2]);
      if (high < 0)
         continue;
      low = nand_hex_digit_value(name[pos + 3]);
      name[pos] = (char)(low < 0 ? high : high * 16 + low);
      memmove(name + pos + 1, name + pos + 6, length - pos - 6);
      length -= 5;
   }
   name[length] = '\0';
   return length;
}
