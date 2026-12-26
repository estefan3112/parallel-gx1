/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_COMMON_ATOMICMAP_H
#define DOLPHIN_COMMON_ATOMICMAP_H

#include <stddef.h>

#include <retro_atomic.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A map any thread may read and write without a lock, keyed by bytes.
 * A key is only ever added: its node is pushed at the head of its
 * bucket with a CAS and stays until the map is freed. */

/* Each key has one atomic pointer slot, null when made;
 * the caller decides what the pointer means and when what it points
 * to may go. */
typedef struct atomic_slot_map atomic_slot_map_t;

atomic_slot_map_t *atomic_slot_map_new(size_t buckets);
void atomic_slot_map_free(atomic_slot_map_t *map);

/* The key's slot, made the first time; NULL only when out of memory. */
retro_atomic_ptr_t *atomic_slot_map_slot(atomic_slot_map_t *map,
      const void *key, size_t len);
/* Calls fn on every slot; for teardown, while no other thread uses the map. */
void atomic_slot_map_for_each(atomic_slot_map_t *map,
      void (*fn)(retro_atomic_ptr_t *slot, void *ctx), void *ctx);

RETRO_END_DECLS

#endif
