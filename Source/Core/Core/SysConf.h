/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_SYSCONF_H
#define CORE_SYSCONF_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The SYSCONF file, a Wii's settings, read and written as an image of it (WiiNand.h has the file
 * itself) */

#define SYSCONF_SIZE 0x4000
/* A name is stored as its length - 1 in five bits */
#define SYSCONF_MAX_NAME_LENGTH 32

/* As the file has them */
typedef enum sysconf_entry_type
{
   SYSCONF_ENTRY_BIG_ARRAY = 1,
   SYSCONF_ENTRY_SMALL_ARRAY,
   SYSCONF_ENTRY_BYTE,
   SYSCONF_ENTRY_SHORT,
   SYSCONF_ENTRY_LONG,
   SYSCONF_ENTRY_LONG_LONG,
   SYSCONF_ENTRY_BYTE_BOOL
} sysconf_entry_type_t;

typedef struct sysconf_entry
{
   sysconf_entry_type_t type;
   char name[SYSCONF_MAX_NAME_LENGTH + 1];
   bool owned;     /* bytes is an allocation of its own, not a part of the image */
   uint8_t *bytes; /* big endian when it is a number */
   uint32_t size;
} sysconf_entry_t;

typedef struct sysconf_file
{
   sysconf_entry_t *entries; /* one added can move the others */
   uint32_t count;
   uint32_t capacity;
   uint8_t *image; /* what was parsed: the entries' bytes are in it until they grow */
} sysconf_t;

void sysconf_init(sysconf_t *conf);
void sysconf_free(sysconf_t *conf);

/* The entries of the SYSCONF_SIZE bytes at image, which conf, a new one, takes with free().
 * False when some of it does not make sense: the entries before that are there. */
bool sysconf_parse(sysconf_t *conf, uint8_t *image);
/* Adds what a new SYSCONF has and this one does not */
void sysconf_add_defaults(sysconf_t *conf);
/* Fills the SYSCONF_SIZE bytes at image. What does not fit is cut off. */
void sysconf_write(const sysconf_t *conf, uint8_t *image);

/* The entry of that name, such as "IPL.LNG", or NULL */
sysconf_entry_t *sysconf_find(const sysconf_t *conf, const char *name);
/* The same, added when there is none: a number is 0 then and an array empty. NULL when out of
 * memory. */
sysconf_entry_t *sysconf_find_or_add(sysconf_t *conf, const char *name, sysconf_entry_type_t type);

/* Any new bytes are zeroes; false when out of memory */
bool sysconf_entry_resize(sysconf_entry_t *entry, uint32_t size);
/* The number in an entry of size bytes, or value when the entry is another size or NULL */
uint64_t sysconf_entry_number(const sysconf_entry_t *entry, uint32_t size, uint64_t value);
/* Into as many bytes as the entry has, up to 8 */
void sysconf_entry_set_number(sysconf_entry_t *entry, uint64_t value);

RETRO_END_DECLS

#endif
