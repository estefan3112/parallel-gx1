/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FreeRangeSet.h"

#include <stdlib.h>
#include <string.h>

/* The first range whose end is at or after address, which it may touch */
static size_t free_range_set_find(const free_range_set_t *set, const uint8_t *address)
{
   size_t low  = 0;
   size_t high = set->count;
   while (low < high)
   {
      const size_t mid = low + (high - low) / 2;
      if (set->ranges[mid].to < address)
         low = mid + 1;
      else
         high = mid;
   }
   return low;
}

/* Another range, for the caller to fill, at index at */
static free_range_t *free_range_set_make_room(free_range_set_t *set, size_t at)
{
   if (set->count == set->cap
         && !free_range_set_reserve(set, set->cap ? set->cap * 2 : 64))
      abort();
   memmove(set->ranges + at + 1, set->ranges + at, (set->count - at) * sizeof(*set->ranges));
   set->count++;
   return &set->ranges[at];
}

static void free_range_set_remove(free_range_set_t *set, size_t at, size_t count)
{
   if (!count)
      return;
   memmove(set->ranges + at, set->ranges + at + count,
         (set->count - at - count) * sizeof(*set->ranges));
   set->count -= count;
}

void free_range_set_free(free_range_set_t *set)
{
   free(set->ranges);
   set->ranges = NULL;
   set->count  = 0;
   set->cap    = 0;
}

void free_range_set_clear(free_range_set_t *set)
{
   set->count = 0;
}

bool free_range_set_reserve(free_range_set_t *set, size_t ranges)
{
   free_range_t *grown;
   if (ranges <= set->cap)
      return true;
   if (!(grown = (free_range_t *)realloc(set->ranges, ranges * sizeof(*grown))))
      return false;
   set->ranges = grown;
   set->cap    = ranges;
   return true;
}

bool free_range_set_contains(const free_range_set_t *set, const uint8_t *address)
{
   const size_t i = free_range_set_find(set, address);
   return i < set->count && set->ranges[i].from <= address && address < set->ranges[i].to;
}

free_range_t free_range_set_largest(const free_range_set_t *set)
{
   free_range_t largest = {NULL, NULL};
   ptrdiff_t size       = 0;
   size_t i;
   for (i = 0; i < set->count; i++)
   {
      const free_range_t range = set->ranges[i];
      if (range.to - range.from > size)
      {
         largest = range;
         size    = range.to - range.from;
      }
   }
   return largest;
}

void free_range_set_insert(free_range_set_t *set, uint8_t *from, uint8_t *to)
{
   free_range_t *range;
   size_t first;
   size_t last;
   if (from >= to)
      return;

   /* the new range overlaps or touches those from first up to last, and takes their place */
   first = free_range_set_find(set, from);
   for (last = first; last < set->count && set->ranges[last].from <= to; last++)
   {
      if (set->ranges[last].from < from)
         from = set->ranges[last].from;
      if (set->ranges[last].to > to)
         to = set->ranges[last].to;
   }

   if (last > first)
   {
      free_range_set_remove(set, first + 1, last - (first + 1));
      range = &set->ranges[first];
   }
   else
      range = free_range_set_make_room(set, first);
   range->from = from;
   range->to   = to;
}

void free_range_set_erase(free_range_set_t *set, uint8_t *from, uint8_t *to)
{
   size_t first;
   size_t last;
   if (from >= to)
      return;

   /* the first range that ends after from; it and those after it, up to the first that starts at
    * or after to, lose what [from, to) covers */
   first = free_range_set_find(set, from);
   if (first < set->count && set->ranges[first].to == from)
      first++;
   if (first == set->count || set->ranges[first].from >= to)
      return;

   if (set->ranges[first].from < from)
   {
      if (set->ranges[first].to > to)
      {
         /* inside one range, which becomes two */
         free_range_t *const after = free_range_set_make_room(set, first + 1);
         after->from               = to;
         after->to                 = after[-1].to;
         after[-1].to              = from;
         return;
      }
      set->ranges[first].to = from;
      first++;
   }

   for (last = first; last < set->count && set->ranges[last].to <= to; last++)
      ;
   if (last < set->count && set->ranges[last].from < to)
      set->ranges[last].from = to;
   free_range_set_remove(set, first, last - first);
}
