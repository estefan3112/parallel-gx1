/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Config/ConfigC.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include <retro_atomic.h>

#include "Common/CommonFuncs.h"
#include "Common/Quiesce.h"

/* The entries of a layer. While the layer is private, its one writer changes the table in
 * place. Once it is shared, a table never changes: a writer builds a new one, publishes it
 * with a CAS, and retires the old one through the store's quiesce, so readers inside it
 * keep a stable table. The strings belong to the newest table that points to them. */
typedef struct config_table
{
   quiesce_node_t node; /* first: the free callback casts it back to the whole */
   char *retired_value; /* the value the next table replaced, freed with this one */
   uint32_t count;
   uint32_t capacity;
   config_layer_entry_t *entries; /* right after the header, in the same block */
} config_table_t;

struct config_layer
{
   retro_atomic_ptr_t table;      /* a config_table_t */
   config_layer_loader_t *loader; /* owned */
   retro_atomic_int_t is_dirty;
   retro_atomic_int_t shared;
   int type;
};

static config_table_t *config_table_new(uint32_t capacity)
{
   config_table_t *const table =
         (config_table_t *)malloc(sizeof(config_table_t) + capacity * sizeof(config_layer_entry_t));
   if (!table)
      return NULL;
   memset(table, 0, sizeof(*table));
   table->capacity = capacity;
   table->entries = (config_layer_entry_t *)(table + 1);
   return table;
}

/* A table retired through the quiesce: the strings stay with the table that replaced it */
static void config_table_retired_free(quiesce_node_t *node)
{
   config_table_t *const table = (config_table_t *)node;
   free(table->retired_value);
   free(table);
}

static config_table_t *config_load_table(const config_layer_t *layer)
{
   return (config_table_t *)retro_atomic_load_acquire_ptr((retro_atomic_ptr_t *)&layer->table);
}

config_layer_t *common_config_layer_new(int type, config_layer_loader_t *loader)
{
   config_layer_t *const layer = (config_layer_t *)calloc(1, sizeof(*layer));
   config_table_t *const table = config_table_new(64);
   if (!layer || !table)
   {
      free(layer);
      free(table);
      if (loader)
         loader->free(loader);
      return NULL;
   }
   retro_atomic_store_release_ptr(&layer->table, table);
   layer->type = loader ? loader->layer : type;
   layer->loader = loader;
   common_config_layer_load(layer);
   return layer;
}

void common_config_layer_free(config_layer_t *layer)
{
   config_table_t *table;
   uint32_t i;
   if (!layer)
      return;
   common_config_layer_save(layer);
   if (layer->loader)
      layer->loader->free(layer->loader);
   table = config_load_table(layer);
   for (i = 0; i < table->count; i++)
   {
      free(table->entries[i].section);
      free(table->entries[i].key);
      free(table->entries[i].value);
   }
   free(table);
   free(layer);
}

void common_config_layer_share(config_layer_t *layer)
{
   retro_atomic_store_release_int(&layer->shared, 1);
}

/* A copy of string on the heap, freed with free(); null when out of memory */
static char *config_copy_string(const char *string)
{
   const size_t size = strlen(string) + 1;
   char *const copy = (char *)malloc(size);
   if (copy)
      memcpy(copy, string, size);
   return copy;
}

static int config_compare_entry(const config_layer_entry_t *entry, int system, const char *section,
                                const char *key)
{
   int section_compare;
   if (entry->system != system)
      return entry->system < system ? -1 : 1;
   section_compare = strcasecmp(entry->section, section);
   if (section_compare != 0)
      return section_compare;
   return strcasecmp(entry->key, key);
}

/* Where the entry is, or would be put; *found tells which */
static uint32_t config_lower_bound(const config_table_t *table, int system, const char *section,
                                   const char *key, bool *found)
{
   uint32_t low = 0;
   uint32_t high = table->count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (config_compare_entry(&table->entries[mid], system, section, key) < 0)
         low = mid + 1;
      else
         high = mid;
   }
   *found = low < table->count &&
            config_compare_entry(&table->entries[low], system, section, key) == 0;
   return low;
}

int common_config_layer_type(const config_layer_t *layer)
{
   return layer->type;
}

const char *common_config_layer_get(const config_layer_t *layer, int system, const char *section,
                                    const char *key)
{
   bool found;
   const config_table_t *const table = config_load_table(layer);
   const uint32_t index = config_lower_bound(table, system, section, key, &found);
   return found ? table->entries[index].value : NULL;
}

bool common_config_layer_exists(const config_layer_t *layer, int system, const char *section,
                                const char *key)
{
   return common_config_layer_get(layer, system, section, key) != NULL;
}

/* A copy of table with value at index, or with a new entry there when insert; null when out
 * of memory. The strings are shared with table. */
static config_table_t *config_table_with(const config_table_t *table, uint32_t index, bool insert,
                                         const config_layer_entry_t *entry)
{
   const uint32_t count = table->count + (insert ? 1 : 0);
   config_table_t *const copy = config_table_new(count);
   if (!copy)
      return NULL;
   memcpy(copy->entries, table->entries, index * sizeof(config_layer_entry_t));
   copy->entries[index] = *entry;
   memcpy(&copy->entries[index + 1], &table->entries[index + (insert ? 0 : 1)],
          (table->count - index - (insert ? 0 : 1)) * sizeof(config_layer_entry_t));
   copy->count = count;
   return copy;
}

/* Publishes copy in place of table; false, freeing copy, when another writer got there first.
 * The value table held at index goes with table. */
static bool config_publish_table(config_layer_t *layer, config_table_t *table, config_table_t *copy,
                                 char *replaced_value)
{
   if (!retro_atomic_cas_ptr(&layer->table, table, copy))
   {
      free(copy);
      return false;
   }
   table->retired_value = replaced_value;
   quiesce_retire(common_config_quiesce(), &table->node, config_table_retired_free);
   return true;
}

/* Puts entry at index of the private table, growing it; false when out of memory */
static bool config_table_insert_private(config_layer_t *layer, config_table_t *table,
                                        uint32_t index, const config_layer_entry_t *entry)
{
   if (table->count == table->capacity)
   {
      const uint32_t capacity = table->capacity * 2;
      config_table_t *const grown = (config_table_t *)realloc(
            table, sizeof(config_table_t) + capacity * sizeof(config_layer_entry_t));
      if (!grown)
         return false;
      grown->entries = (config_layer_entry_t *)(grown + 1);
      grown->capacity = capacity;
      table = grown;
      retro_atomic_store_release_ptr(&layer->table, table);
   }
   memmove(&table->entries[index + 1], &table->entries[index],
           (table->count - index) * sizeof(config_layer_entry_t));
   table->entries[index] = *entry;
   table->count++;
   return true;
}

bool common_config_layer_delete(config_layer_t *layer, int system, const char *section,
                                const char *key)
{
   retro_atomic_store_release_int(&layer->is_dirty, 1);
   for (;;)
   {
      bool found;
      config_table_t *const table = config_load_table(layer);
      const uint32_t index = config_lower_bound(table, system, section, key, &found);
      config_layer_entry_t entry;
      config_table_t *copy;
      if (!found || !table->entries[index].value)
         return false;

      if (!retro_atomic_load_acquire_int(&layer->shared))
      {
         free(table->entries[index].value);
         table->entries[index].value = NULL;
         return true;
      }

      entry = table->entries[index];
      entry.value = NULL;
      copy = config_table_with(table, index, false, &entry);
      if (!copy)
         return false;
      if (config_publish_table(layer, table, copy, table->entries[index].value))
         return true;
   }
}

bool common_config_layer_set(config_layer_t *layer, int system, const char *section,
                             const char *key, const char *new_value)
{
   char *value = NULL;
   char *section_copy = NULL;
   char *key_copy = NULL;
   bool result = false;
   for (;;)
   {
      bool found;
      config_layer_entry_t entry;
      config_table_t *copy;
      config_table_t *const table = config_load_table(layer);
      const uint32_t index = config_lower_bound(table, system, section, key, &found);
      if (found && table->entries[index].value && !strcmp(table->entries[index].value, new_value))
         break;

      if (!value && !(value = config_copy_string(new_value)))
         break;

      /* a key already seen keeps the spelling it was first given */
      if (found)
         entry = table->entries[index];
      else
      {
         if (!section_copy && !(section_copy = config_copy_string(section)))
            break;
         if (!key_copy && !(key_copy = config_copy_string(key)))
            break;
         entry.system = system;
         entry.section = section_copy;
         entry.key = key_copy;
      }
      entry.value = value;

      if (!retro_atomic_load_acquire_int(&layer->shared))
      {
         if (found)
         {
            free(table->entries[index].value);
            table->entries[index].value = value;
         }
         else if (!config_table_insert_private(layer, table, index, &entry))
            break;
      }
      else
      {
         if (!(copy = config_table_with(table, index, !found, &entry)))
            break;
         if (!config_publish_table(layer, table, copy, found ? table->entries[index].value : NULL))
            continue;
      }

      retro_atomic_store_release_int(&layer->is_dirty, 1);
      if (found)
      {
         free(section_copy);
         free(key_copy);
      }
      return true;
   }

   free(value);
   free(section_copy);
   free(key_copy);
   return result;
}

void common_config_layer_mark_dirty(config_layer_t *layer)
{
   retro_atomic_store_release_int(&layer->is_dirty, 1);
}

void common_config_layer_load(config_layer_t *layer)
{
   if (layer->loader)
      layer->loader->load(layer->loader, layer);
   retro_atomic_store_release_int(&layer->is_dirty, 0);
}

void common_config_layer_save(config_layer_t *layer)
{
   if (!layer->loader || !retro_atomic_load_acquire_int(&layer->is_dirty))
      return;
   layer->loader->save(layer->loader, layer);
   retro_atomic_store_release_int(&layer->is_dirty, 0);
}

const config_layer_entry_t *common_config_layer_entries(const config_layer_t *layer,
                                                        uint32_t *count)
{
   const config_table_t *const table = config_load_table(layer);
   *count = table->count;
   return table->entries;
}
