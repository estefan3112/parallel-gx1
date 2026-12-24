/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/SysConf.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"

/* The image: "SCv0", how many entries there are, the offset of each and of the end of the last,
 * the entries, and "SCed" in the last bytes. An entry is a byte with its type and the length of
 * its name, the name, for an array its size - 1, and the bytes. */
#define SYSCONF_OFFSETS 6

/* 0 for an array */
static uint32_t sysconf_type_size(sysconf_entry_type_t type)
{
   switch (type)
   {
      case SYSCONF_ENTRY_BYTE:
      case SYSCONF_ENTRY_BYTE_BOOL:
         return 1;
      case SYSCONF_ENTRY_SHORT:
         return 2;
      case SYSCONF_ENTRY_LONG:
         return 4;
      case SYSCONF_ENTRY_LONG_LONG:
         return 8;
      default:
         break;
   }
   return 0;
}

void sysconf_init(sysconf_t *conf)
{
   memset(conf, 0, sizeof(*conf));
}

void sysconf_free(sysconf_t *conf)
{
   uint32_t i;
   for (i = 0; i < conf->count; i++)
   {
      if (conf->entries[i].owned)
         free(conf->entries[i].bytes);
   }
   free(conf->entries);
   free(conf->image);
   sysconf_init(conf);
}

/* An entry of size bytes: those at borrowed, which stay, or zeroes of its own */
static sysconf_entry_t *sysconf_add(sysconf_t *conf, sysconf_entry_type_t type, const char *name,
      uint8_t *borrowed, uint32_t size)
{
   sysconf_entry_t *entry;
   uint8_t *bytes = borrowed;

   if (conf->count == conf->capacity)
   {
      const uint32_t capacity      = conf->capacity ? conf->capacity * 2 : 32;
      sysconf_entry_t *const grown = (sysconf_entry_t*)realloc(conf->entries,
            capacity * sizeof(*grown));
      if (!grown)
         return NULL;
      conf->entries  = grown;
      conf->capacity = capacity;
   }
   if (!bytes && size)
   {
      bytes = (uint8_t*)calloc(1, size);
      if (!bytes)
         return NULL;
   }

   entry        = &conf->entries[conf->count++];
   entry->type  = type;
   entry->owned = bytes != borrowed;
   entry->bytes = bytes;
   entry->size  = size;
   strlcpy(entry->name, name, sizeof(entry->name));
   return entry;
}

/* Up to size bytes of the image from *at on, which moves past them; those past its end are left
 * as they are */
static void sysconf_read(const uint8_t *image, size_t *at, void *out, size_t size)
{
   if (*at < SYSCONF_SIZE)
      memcpy(out, image + *at, size < SYSCONF_SIZE - *at ? size : SYSCONF_SIZE - *at);
   *at += size;
}

static bool sysconf_parse_entry(sysconf_t *conf, size_t at)
{
   char name[SYSCONF_MAX_NAME_LENGTH + 1];
   uint8_t description   = 0;
   uint8_t array_size[2] = {0, 0};
   sysconf_entry_type_t type;
   sysconf_entry_t *entry;
   uint32_t size;

   sysconf_read(conf->image, &at, &description, 1);
   type = (sysconf_entry_type_t)(description >> 5);
   memset(name, 0, sizeof(name));
   sysconf_read(conf->image, &at, name, (description & 0x1f) + 1);

   switch (type)
   {
      case SYSCONF_ENTRY_BIG_ARRAY:
         sysconf_read(conf->image, &at, array_size, 2);
         size = (uint32_t)common_read_be16(array_size) + 1;
         break;
      case SYSCONF_ENTRY_SMALL_ARRAY:
         sysconf_read(conf->image, &at, array_size, 1);
         size = (uint32_t)array_size[0] + 1;
         break;
      default:
         size = sysconf_type_size(type);
         break;
   }
   if (!size)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Unknown entry type %u in SYSCONF for %s", (unsigned)type, name);
      return false;
   }

   if (at + size <= SYSCONF_SIZE)
      return sysconf_add(conf, type, name, conf->image + at, size) != NULL;

   /* it runs past the end: zeroes from there on */
   entry = sysconf_add(conf, type, name, NULL, size);
   if (!entry)
      return false;
   sysconf_read(conf->image, &at, entry->bytes, size);
   return true;
}

bool sysconf_parse(sysconf_t *conf, uint8_t *image)
{
   const uint32_t count = common_read_be16(image + 4);
   uint32_t i;

   conf->image = image;
   for (i = 0; i < count; i++)
   {
      const size_t offset = SYSCONF_OFFSETS + i * 2;
      if (offset + 2 > SYSCONF_SIZE || !sysconf_parse_entry(conf, common_read_be16(image + offset)))
         return false;
   }
   return true;
}

/* Writes size bytes at offset, only what fits, and returns the next one */
static size_t sysconf_put(uint8_t *image, size_t offset, const void *data, size_t size)
{
   if (size && offset < SYSCONF_SIZE)
      memcpy(image + offset, data, size < SYSCONF_SIZE - offset ? size : SYSCONF_SIZE - offset);
   return offset + size;
}

static size_t sysconf_put_u16(uint8_t *image, size_t offset, size_t value)
{
   uint8_t bytes[2];
   common_write_be16(bytes, (uint16_t)value);
   return sysconf_put(image, offset, bytes, sizeof(bytes));
}

void sysconf_write(const sysconf_t *conf, uint8_t *image)
{
   size_t offset_at = SYSCONF_OFFSETS;
   size_t entry_at  = SYSCONF_OFFSETS + ((size_t)conf->count + 1) * 2;
   uint32_t i;

   memset(image, 0, SYSCONF_SIZE);
   memcpy(image, "SCv0", 4);
   common_write_be16(image + 4, (uint16_t)conf->count);

   for (i = 0; i < conf->count; i++)
   {
      const sysconf_entry_t *const entry = &conf->entries[i];
      const size_t name_length           = strlen(entry->name);
      const uint8_t description          = (uint8_t)((entry->type << 5) | (name_length - 1));
      size_t size                        = entry->size;

      offset_at = sysconf_put_u16(image, offset_at, entry_at);
      entry_at  = sysconf_put(image, entry_at, &description, 1);
      entry_at  = sysconf_put(image, entry_at, entry->name, name_length);
      if (entry->type == SYSCONF_ENTRY_BIG_ARRAY)
      {
         size     = (uint16_t)size;
         entry_at = sysconf_put_u16(image, entry_at, size - 1);
      }
      else if (entry->type == SYSCONF_ENTRY_SMALL_ARRAY)
      {
         const uint8_t stored = (uint8_t)(entry->size - 1);
         size                 = (uint8_t)size;
         entry_at             = sysconf_put(image, entry_at, &stored, 1);
      }
      entry_at = sysconf_put(image, entry_at, entry->bytes, size);
   }
   sysconf_put_u16(image, offset_at, entry_at);
   memcpy(image + SYSCONF_SIZE - 4, "SCed", 4);
}

sysconf_entry_t *sysconf_find(const sysconf_t *conf, const char *name)
{
   uint32_t i;
   for (i = 0; i < conf->count; i++)
   {
      if (!strcmp(conf->entries[i].name, name))
         return &conf->entries[i];
   }
   return NULL;
}

sysconf_entry_t *sysconf_find_or_add(sysconf_t *conf, const char *name, sysconf_entry_type_t type)
{
   sysconf_entry_t *const entry = sysconf_find(conf, name);
   return entry ? entry : sysconf_add(conf, type, name, NULL, sysconf_type_size(type));
}

bool sysconf_entry_resize(sysconf_entry_t *entry, uint32_t size)
{
   uint8_t *bytes;
   if (size <= entry->size)
   {
      entry->size = size;
      return true;
   }
   bytes = (uint8_t*)realloc(entry->owned ? entry->bytes : NULL, size);
   if (!bytes)
      return false;
   if (!entry->owned && entry->size)
      memcpy(bytes, entry->bytes, entry->size);
   memset(bytes + entry->size, 0, size - entry->size);
   entry->owned = true;
   entry->bytes = bytes;
   entry->size  = size;
   return true;
}

uint64_t sysconf_entry_number(const sysconf_entry_t *entry, uint32_t size, uint64_t value)
{
   uint32_t i;
   if (!entry || entry->size != size)
      return value;
   value = 0;
   for (i = 0; i < size; i++)
      value = (value << 8) | entry->bytes[i];
   return value;
}

void sysconf_entry_set_number(sysconf_entry_t *entry, uint64_t value)
{
   uint32_t i;
   for (i = entry->size < 8 ? entry->size : 8; i; i--)
   {
      entry->bytes[i - 1] = (uint8_t)value;
      value >>= 8;
   }
}

void sysconf_add_defaults(sysconf_t *conf)
{
   /* The numbers, and the arrays' sizes: what is not zero in those follows */
   static const struct
   {
      const char *name;
      uint8_t type;
      uint16_t value;
   } defaults[] = {
      { "BT.DINF", SYSCONF_ENTRY_BIG_ARRAY, 0x460 + 1 },
      { "BT.CDIF", SYSCONF_ENTRY_BIG_ARRAY, 0x204 + 1 },
      { "BT.SENS", SYSCONF_ENTRY_LONG, 3 },
      { "BT.BAR", SYSCONF_ENTRY_BYTE, 1 },
      { "BT.SPKV", SYSCONF_ENTRY_BYTE, 0x58 },
      { "BT.MOT", SYSCONF_ENTRY_BYTE, 1 },
      { "IPL.NIK", SYSCONF_ENTRY_SMALL_ARRAY, 22 },
      { "IPL.LNG", SYSCONF_ENTRY_BYTE, 1 },
      { "IPL.SADR", SYSCONF_ENTRY_BIG_ARRAY, 0x1007 + 1 },
      { "IPL.PC", SYSCONF_ENTRY_SMALL_ARRAY, 0x49 + 1 },
      { "IPL.CB", SYSCONF_ENTRY_LONG, 0 },
      { "IPL.AR", SYSCONF_ENTRY_BYTE, 1 },
      { "IPL.SSV", SYSCONF_ENTRY_BYTE, 1 },
      { "IPL.CD", SYSCONF_ENTRY_BYTE_BOOL, 0 },
      { "IPL.CD2", SYSCONF_ENTRY_BYTE_BOOL, 0 },
      { "IPL.EULA", SYSCONF_ENTRY_BYTE_BOOL, 1 },
      { "IPL.UPT", SYSCONF_ENTRY_BYTE, 2 },
      { "IPL.PGS", SYSCONF_ENTRY_BYTE, 0 },
      { "IPL.E60", SYSCONF_ENTRY_BYTE, 1 },
      { "IPL.DH", SYSCONF_ENTRY_BYTE, 0 },
      { "IPL.INC", SYSCONF_ENTRY_LONG, 8 },
      { "IPL.FRC", SYSCONF_ENTRY_LONG, 0x28 },
      { "IPL.IDL", SYSCONF_ENTRY_SMALL_ARRAY, 2 },
      { "NET.WCFG", SYSCONF_ENTRY_LONG, 1 },
      { "NET.CTPC", SYSCONF_ENTRY_LONG, 0 },
      { "WWW.RST", SYSCONF_ENTRY_BYTE, 0 },
      { "MPLS.MOVIE", SYSCONF_ENTRY_BYTE_BOOL, 1 }
   };
   /* The nickname: two bytes per character, 10 characters at most, one that ends it and its
    * length */
   static const char nickname[] = "dolphin";
   size_t i;

   for (i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++)
   {
      const sysconf_entry_type_t type = (sysconf_entry_type_t)defaults[i].type;
      const uint32_t number_size      = sysconf_type_size(type);
      sysconf_entry_t *entry;
      size_t k;

      if (sysconf_find(conf, defaults[i].name))
         continue;
      entry = sysconf_add(conf, type, defaults[i].name, NULL,
            number_size ? number_size : defaults[i].value);
      if (!entry)
         return;

      if (number_size)
         sysconf_entry_set_number(entry, defaults[i].value);
      else if (!strcmp(entry->name, "IPL.NIK"))
      {
         for (k = 0; k < sizeof(nickname) - 1; k++)
            entry->bytes[k * 2 + 1] = (uint8_t)nickname[k];
         entry->bytes[21] = sizeof(nickname) - 1;
      }
      else if (!strcmp(entry->name, "IPL.SADR"))
         entry->bytes[0] = 0x6c;
      else if (!strcmp(entry->name, "IPL.PC"))
      {
         entry->bytes[1] = 0x04;
         entry->bytes[2] = 0x14;
      }
      else if (!strcmp(entry->name, "IPL.IDL"))
         entry->bytes[1] = 1;
   }
}
