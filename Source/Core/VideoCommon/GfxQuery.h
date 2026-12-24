/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What every backend written in C does the same with the performance
 * queries (PerfQueryBase.h): their kinds, how many are pending and what
 * they counted. */

#ifndef VIDEOCOMMON_GFX_QUERY_H
#define VIDEOCOMMON_GFX_QUERY_H

#include <retro_atomic.h>
#include <retro_inline.h>

#include "VideoCommon/GfxBackend.h"

/* PerfQueryGroup: what a draw is counted in. EFB copies are not drawn. */
enum gfx_query_group
{
   GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC = 0,
   GFX_QUERY_GROUP_ZCOMP,
   GFX_QUERY_GROUP_EFB_COPY_CLOCKS
};

/* PerfQueryType: what the pixel engine is asked */
enum gfx_query_type
{
   GFX_QUERY_ZCOMP_INPUT_ZCOMPLOC = 0,
   GFX_QUERY_ZCOMP_OUTPUT_ZCOMPLOC,
   GFX_QUERY_ZCOMP_INPUT,
   GFX_QUERY_ZCOMP_OUTPUT,
   GFX_QUERY_BLEND_INPUT,
   GFX_QUERY_EFB_COPY_CLOCKS
};

/* The native EFB, which counts are scaled to */
#define GFX_NATIVE_EFB_WIDTH  640u
#define GFX_NATIVE_EFB_HEIGHT 528u

/* Whether the draws of a group are counted by the GPU */
static INLINE bool gfx_query_is_drawn(uint32_t group)
{
   return group == GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC || group == GFX_QUERY_GROUP_ZCOMP;
}

/* The queries pending */
static INLINE uint32_t gfx_query_count(const struct gfx_perf_query *self)
{
   return (uint32_t)retro_atomic_load_acquire_int((retro_atomic_int_t*)&self->query_count);
}

/* A count of samples in an EFB of width by height, as the native one has */
static INLINE uint64_t gfx_query_native_count(uint64_t count, uint32_t width, uint32_t height)
{
   return count * GFX_NATIVE_EFB_WIDTH / width * GFX_NATIVE_EFB_HEIGHT / height;
}

static INLINE void gfx_query_add_result(struct gfx_perf_query *self, uint32_t group,
      uint32_t count)
{
   retro_atomic_fetch_add_int(&self->results[group], (int)count);
}

/* Drops the pending queries and zeroes the results */
static INLINE void gfx_query_reset(struct gfx_perf_query *self)
{
   int i;
   retro_atomic_store_release_int(&self->query_count, 0);
   for (i = 0; i < GFX_PERF_QUERY_GROUPS; i++)
      retro_atomic_store_release_int(&self->results[i], 0);
}

/* get_query_result: in quads, as the pixel engine counts */
static INLINE uint32_t gfx_query_result(struct gfx_perf_query *self, uint32_t type)
{
   uint32_t result = 0;
   switch (type)
   {
      case GFX_QUERY_ZCOMP_INPUT_ZCOMPLOC:
      case GFX_QUERY_ZCOMP_OUTPUT_ZCOMPLOC:
         result = (uint32_t)retro_atomic_load_acquire_int(
               &self->results[GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC]);
         break;
      case GFX_QUERY_ZCOMP_INPUT:
      case GFX_QUERY_ZCOMP_OUTPUT:
         result = (uint32_t)retro_atomic_load_acquire_int(
               &self->results[GFX_QUERY_GROUP_ZCOMP]);
         break;
      case GFX_QUERY_BLEND_INPUT:
         result = (uint32_t)retro_atomic_load_acquire_int(
               &self->results[GFX_QUERY_GROUP_ZCOMP])
            + (uint32_t)retro_atomic_load_acquire_int(
               &self->results[GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC]);
         break;
      case GFX_QUERY_EFB_COPY_CLOCKS:
         result = (uint32_t)retro_atomic_load_acquire_int(
               &self->results[GFX_QUERY_GROUP_EFB_COPY_CLOCKS]);
         break;
      default:
         break;
   }
   return result / 4;
}

#endif
