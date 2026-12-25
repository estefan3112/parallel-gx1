/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_SMALL_RANGE_SET_H
#define COMMON_SMALL_RANGE_SET_H

/* A set of [from, to) address ranges held in place: sorted, those that
 * overlap or touch merged, without a node per range. It holds
 * SMALL_RANGE_SET_MAX ranges; past that, the two with the smallest gap
 * between them become one, which only makes the set cover more than was
 * inserted. All zeroes is an empty set. Copied by assignment.
 *
 * In order:
 *    for (i = 0; i < set.count; i++)
 *       set.ranges[i].from ... */

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

#define SMALL_RANGE_SET_MAX 16

typedef struct small_range
{
   u32 from;
   u32 to;
} small_range_t;

typedef struct small_range_set
{
   small_range_t ranges[SMALL_RANGE_SET_MAX];
   u32 count;
} small_range_set_t;

static INLINE bool small_range_set_overlaps(const small_range_set_t *set, u32 from, u32 to)
{
   u32 i;
   if (from >= to)
      return false;
   for (i = 0; i < set->count && set->ranges[i].from < to; i++)
   {
      if (from < set->ranges[i].to)
         return true;
   }
   return false;
}

static INLINE void small_range_set_insert(small_range_set_t *set, u32 from, u32 to)
{
   small_range_t *const ranges = set->ranges;
   u32 i, j;

   if (from >= to)
      return;
   /* the first range that ends at or past from: it and those after it that start at or before
    * to are merged into the new one */
   i = 0;
   while (i < set->count && ranges[i].to < from)
      i++;
   for (j = i; j < set->count && ranges[j].from <= to; j++)
   {
      if (ranges[j].from < from)
         from = ranges[j].from;
      if (ranges[j].to > to)
         to = ranges[j].to;
   }
   if (j > i)
   {
      /* [i, j) become one at i */
      ranges[i].from = from;
      ranges[i].to   = to;
      for (; j < set->count; j++)
         ranges[++i] = ranges[j];
      set->count = i + 1;
      return;
   }
   if (set->count == SMALL_RANGE_SET_MAX)
   {
      /* full: the new range goes into its closer neighbour, unless two stored ranges are closer
       * still: those become one, and the new range is inserted */
      const u32 gap_left  = i > 0 ? from - ranges[i - 1].to : 0xffffffffu;
      const u32 gap_right = i < set->count ? ranges[i].from - to : 0xffffffffu;
      u32 best = 0, best_gap = 0xffffffffu;
      u32 k;

      for (k = 0; k + 1 < set->count; k++)
      {
         const u32 gap = ranges[k + 1].from - ranges[k].to;
         if (gap < best_gap)
         {
            best_gap = gap;
            best     = k;
         }
      }
      if (gap_left <= best_gap && gap_left <= gap_right)
      {
         ranges[i - 1].to = to;
         return;
      }
      if (gap_right <= best_gap)
      {
         ranges[i].from = from;
         return;
      }
      ranges[best].to = ranges[best + 1].to;
      for (k = best + 1; k + 1 < set->count; k++)
         ranges[k] = ranges[k + 1];
      set->count--;
      if (i > best + 1)
         i--;
   }
   for (j = set->count; j > i; j--)
      ranges[j] = ranges[j - 1];
   ranges[i].from = from;
   ranges[i].to   = to;
   set->count++;
}

#endif
