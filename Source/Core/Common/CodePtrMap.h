/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_CODE_PTR_MAP_H
#define COMMON_CODE_PTR_MAP_H

/* A map from a code address to a value of one type, in one block: open
 * addressing, linear probing. Entries are added, found and erased; clear
 * takes them all out and keeps the block: once it has grown to what the
 * code cache holds, adding allocates nothing.
 * Any address but ~0 is a key, null included. A slot holds its key plus
 * one, so a free one is zero: a block comes zeroed from calloc, its pages
 * untouched until entries land in them, however much room it has.
 *
 *   CODE_PTR_MAP_DEFINE(trampolines, TrampolineInfo);
 *   trampolines_t m;
 *   trampolines_init(&m, 4096);
 *   TrampolineInfo *info = trampolines_get(&m, address);  (added, zeroed)
 *   TrampolineInfo *found = trampolines_find(&m, address); (NULL if not)
 *   trampolines_erase(&m, address);                        (if there)
 *   trampolines_clear(&m);
 *   trampolines_free(&m);
 *
 * A pointer from get or find stays good until the next get adds or the
 * next erase.
 * The value is one C copies by assignment. Not thread safe. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

#define CODE_PTR_MAP_FREE ((uintptr_t)0)

#define CODE_PTR_MAP_DEFINE(name, type) \
   typedef type name##_value_t; \
   typedef struct name \
   { \
      uintptr_t *keys; \
      name##_value_t *values; \
      size_t mask; /* slots less one, a power of two less one; 0 with none */ \
      size_t count; \
   } name##_t; \
 \
   static INLINE size_t name##_slot(uintptr_t key, size_t mask) \
   { \
      /* code addresses differ in their low bits: spread them over the table */ \
      return (size_t)(((uint64_t)key * 0x9E3779B97F4A7C15ull) >> 32) & mask; \
   } \
 \
   static INLINE bool name##_alloc(name##_t *m, size_t slots) \
   { \
      m->keys = (uintptr_t *)calloc(slots, sizeof(uintptr_t)); \
      m->values = (name##_value_t *)malloc(slots * sizeof(name##_value_t)); \
      if (!m->keys || !m->values) \
      { \
         free(m->keys); \
         free(m->values); \
         m->keys = NULL; \
         m->values = NULL; \
         m->mask = 0; \
         return false; \
      } \
      m->mask = slots - 1; \
      return true; \
   } \
 \
   /* Room for @expected entries before it grows */ \
   static INLINE bool name##_init(name##_t *m, size_t expected) \
   { \
      size_t slots = 16; \
      while (slots < expected * 2) \
         slots <<= 1; \
      m->count = 0; \
      return name##_alloc(m, slots); \
   } \
 \
   static INLINE void name##_free(name##_t *m) \
   { \
      free(m->keys); \
      free(m->values); \
      m->keys = NULL; \
      m->values = NULL; \
      m->mask = 0; \
      m->count = 0; \
   } \
 \
   /* Every entry goes; the block stays */ \
   static INLINE void name##_clear(name##_t *m) \
   { \
      if (m->keys && m->count) \
         memset(m->keys, 0, (m->mask + 1) * sizeof(uintptr_t)); \
      m->count = 0; \
   } \
 \
   static INLINE name##_value_t *name##_find(const name##_t *m, const void *address) \
   { \
      const uintptr_t key = (uintptr_t)address; \
      size_t i; \
      if (!m->keys) \
         return NULL; \
      for (i = name##_slot(key, m->mask);; i = (i + 1) & m->mask) \
      { \
         if (m->keys[i] == key + 1) \
            return &m->values[i]; \
         if (m->keys[i] == CODE_PTR_MAP_FREE) \
            return NULL; \
      } \
   } \
 \
   /* Twice the slots, every entry moved: when it is half full */ \
   static INLINE bool name##_grow(name##_t *m) \
   { \
      name##_t larger; \
      size_t i; \
      if (!name##_alloc(&larger, (m->mask + 1) * 2)) \
         return false; \
      for (i = 0; i <= m->mask; i++) \
      { \
         size_t j; \
         if (m->keys[i] == CODE_PTR_MAP_FREE) \
            continue; \
         for (j = name##_slot(m->keys[i] - 1, larger.mask); larger.keys[j] != CODE_PTR_MAP_FREE; \
           j = (j + 1) & larger.mask) \
         { \
         } \
         larger.keys[j] = m->keys[i]; \
         larger.values[j] = m->values[i]; \
      } \
      larger.count = m->count; \
      free(m->keys); \
      free(m->values); \
    *m = larger; \
      return true; \
   } \
 \
   /* @address's entry goes, if there is one: the entries after it that it was in the way of move \
   * up, so that each is still found from its own slot */ \
   static INLINE void name##_erase(name##_t *m, const void *address) \
   { \
      const uintptr_t key = (uintptr_t)address; \
      size_t i, j; \
      if (!m->keys) \
         return; \
      for (i = name##_slot(key, m->mask); m->keys[i] != key + 1; i = (i + 1) & m->mask) \
      { \
         if (m->keys[i] == CODE_PTR_MAP_FREE) \
            return; \
      } \
      for (j = (i + 1) & m->mask; m->keys[j] != CODE_PTR_MAP_FREE; j = (j + 1) & m->mask) \
      { \
         /* the entry at j stays where its own slot is after i and up to j, going round */ \
         const size_t home = name##_slot(m->keys[j] - 1, m->mask); \
         if (i <= j ? (home > i && home <= j) : (home > i || home <= j)) \
            continue; \
         m->keys[i] = m->keys[j]; \
         m->values[i] = m->values[j]; \
         i = j; \
      } \
      m->keys[i] = CODE_PTR_MAP_FREE; \
      m->count--; \
   } \
 \
   /* Whether @slot holds an entry, and its key in @key if so */ \
   static INLINE bool name##_slot_key(const name##_t *m, size_t slot, uintptr_t *key) \
   { \
      if (m->keys[slot] == CODE_PTR_MAP_FREE) \
         return false; \
    *key = m->keys[slot] - 1; \
      return true; \
   } \
 \
   /* The value of @address, added zeroed if it was not there; NULL out of memory */ \
   static INLINE name##_value_t *name##_get(name##_t *m, const void *address) \
   { \
      const uintptr_t key = (uintptr_t)address; \
      size_t i; \
      if (!m->keys || (m->count + 1) * 2 > m->mask + 1) \
      { \
         if (!(m->keys ? name##_grow(m) : name##_init(m, 16))) \
            return NULL; \
      } \
      for (i = name##_slot(key, m->mask);; i = (i + 1) & m->mask) \
      { \
         if (m->keys[i] == key + 1) \
            return &m->values[i]; \
         if (m->keys[i] == CODE_PTR_MAP_FREE) \
            break; \
      } \
      m->keys[i] = key + 1; \
      memset(&m->values[i], 0, sizeof(m->values[i])); \
      m->count++; \
      return &m->values[i]; \
   } \
   typedef name##_t name##_code_ptr_map_defined_t

#endif
