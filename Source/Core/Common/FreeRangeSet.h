/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FREE_RANGE_SET_H
#define COMMON_FREE_RANGE_SET_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The free [from, to) ranges of a code region, in order, in one array. Ranges that overlap or
 * touch are merged. The array is kept when the set is cleared: once it has grown to the most
 * ranges the region is split into, nothing is allocated. */

typedef struct free_range
{
   uint8_t *from;
   uint8_t *to;
} free_range_t;

/* Empty when zeroed */
typedef struct free_range_set
{
   free_range_t *ranges;
   size_t count;
   size_t cap;
} free_range_set_t;

/* Gives the array back; the set is empty then */
void free_range_set_free(free_range_set_t *set);
void free_range_set_clear(free_range_set_t *set);
/* Room for that many ranges before it has to grow; false when out of memory */
bool free_range_set_reserve(free_range_set_t *set, size_t ranges);
bool free_range_set_contains(const free_range_set_t *set, const uint8_t *address);
/* The largest range, the first of them in address order; one of nulls when there is none */
free_range_t free_range_set_largest(const free_range_set_t *set);
void free_range_set_insert(free_range_set_t *set, uint8_t *from, uint8_t *to);
void free_range_set_erase(free_range_set_t *set, uint8_t *from, uint8_t *to);

RETRO_END_DECLS

#endif
