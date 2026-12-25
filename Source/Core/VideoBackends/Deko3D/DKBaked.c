/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shaders made ahead (DKBaked.h) */

#include <stdlib.h>

#include <encodings/rzstd.h>
#include <encodings/xxh64.h>
#include <retro_atomic.h>

#include "VideoBackends/Deko3D/DKBaked.h"

#ifdef __SWITCH2__
#include "VideoBackends/Deko3D/baked/switch2.inc"
#else
#include "VideoBackends/Deko3D/baked/switch1.inc"
#endif

#define NUM_GROUPS  (sizeof(s_groups) / sizeof(s_groups[0]))
#define NUM_ENTRIES (sizeof(s_entries) / sizeof(s_entries[0]))

/* a group's modules, unpacked as the first of them is asked for */
static retro_atomic_ptr_t s_modules[NUM_GROUPS];

uint64_t deko_baked_key(const uint32_t *words, size_t n)
{
   return xxh64(words, n * sizeof(*words), 0);
}

void deko_baked_free(void)
{
   size_t i;
   for (i = 0; i < NUM_GROUPS; i++)
      free(retro_atomic_exchange_ptr(&s_modules[i], NULL));
}

static const uint8_t *baked_modules(uint32_t group)
{
   const struct baked_group *g = &s_groups[group];
   uint8_t *modules            = (uint8_t*)retro_atomic_load_acquire_ptr(&s_modules[group]);
   size_t got                  = 0;
   if (modules || !(modules = (uint8_t*)malloc(g->size)))
      return modules;
   if (rzstd_decode(modules, g->size, s_packed + g->packed, g->packed_size, &got) != RZSTD_PROCESS_END
         || got != g->size)
   {
      free(modules);
      return NULL;
   }
   /* another thread may have been first */
   if (!retro_atomic_cas_ptr(&s_modules[group], NULL, modules))
   {
      free(modules);
      modules = (uint8_t*)retro_atomic_load_acquire_ptr(&s_modules[group]);
   }
   return modules;
}

const uint8_t *deko_baked_find(const uint32_t *words, size_t n, size_t *size)
{
   const uint64_t key = deko_baked_key(words, n);
   size_t low = 0, high = NUM_ENTRIES;
   while (low < high)
   {
      const size_t mid            = low + (high - low) / 2;
      const struct baked_entry *e = &s_entries[mid];
      const uint64_t at           = ((uint64_t)e->key_hi << 32) | e->key_lo;
      if (at == key)
      {
         const uint8_t *modules = baked_modules(e->group);
         *size = e->size;
         return modules ? modules + e->offset : NULL;
      }
      if (at < key)
         low = mid + 1;
      else
         high = mid;
   }
   return NULL;
}
