/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Config/ConfigC.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include "Common/CommonFuncs.h"

struct config_layer
{
   config_layer_entry_t *entries;
   config_layer_loader_t *loader; /* owned */
   uint32_t entry_count;
   uint32_t entry_capacity;
   int type;
   bool is_dirty;
};

config_layer_t *common_config_layer_new(int type, config_layer_loader_t *loader)
{
   config_layer_t *const layer = (config_layer_t *)calloc(1, sizeof(*layer));
   if (!layer)
   {
      if (loader)
         loader->free(loader);
      return NULL;
   }
   layer->type = loader ? loader->layer : type;
   layer->loader = loader;
   common_config_layer_load(layer);
   return layer;
}

void common_config_layer_free(config_layer_t *layer)
{
   uint32_t i;
   if (!layer)
      return;
   common_config_layer_save(layer);
   if (layer->loader)
      layer->loader->free(layer->loader);
   for (i = 0; i < layer->entry_count; i++)
   {
      free(layer->entries[i].section);
      free(layer->entries[i].key);
      free(layer->entries[i].value);
   }
   free(layer->entries);
   free(layer);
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
static uint32_t config_lower_bound(const config_layer_t *layer, int system, const char *section,
                                   const char *key, bool *found)
{
   uint32_t low = 0;
   uint32_t high = layer->entry_count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (config_compare_entry(&layer->entries[mid], system, section, key) < 0)
         low = mid + 1;
      else
         high = mid;
   }
   *found = low < layer->entry_count &&
            config_compare_entry(&layer->entries[low], system, section, key) == 0;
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
   const uint32_t index = config_lower_bound(layer, system, section, key, &found);
   return found ? layer->entries[index].value : NULL;
}

bool common_config_layer_exists(const config_layer_t *layer, int system, const char *section,
                                const char *key)
{
   return common_config_layer_get(layer, system, section, key) != NULL;
}

bool common_config_layer_delete(config_layer_t *layer, int system, const char *section,
                                const char *key)
{
   bool found;
   const uint32_t index = config_lower_bound(layer, system, section, key, &found);
   layer->is_dirty = true;
   if (!found || !layer->entries[index].value)
      return false;

   free(layer->entries[index].value);
   layer->entries[index].value = NULL;
   return true;
}

bool common_config_layer_set(config_layer_t *layer, int system, const char *section,
                             const char *key, const char *new_value)
{
   bool found;
   char *value;
   char *section_copy;
   char *key_copy;
   config_layer_entry_t *entry;
   const uint32_t index = config_lower_bound(layer, system, section, key, &found);
   if (found && layer->entries[index].value && !strcmp(layer->entries[index].value, new_value))
      return false;

   value = config_copy_string(new_value);
   if (!value)
      return false;
   layer->is_dirty = true;

   if (found)
   {
      free(layer->entries[index].value);
      layer->entries[index].value = value;
      return true;
   }

   section_copy = config_copy_string(section);
   key_copy = config_copy_string(key);
   if (layer->entry_count == layer->entry_capacity && section_copy && key_copy)
   {
      const uint32_t capacity = layer->entry_capacity ? layer->entry_capacity * 2 : 64;
      config_layer_entry_t *const entries = (config_layer_entry_t *)realloc(
            layer->entries, capacity * sizeof(config_layer_entry_t));
      if (entries)
      {
         layer->entries = entries;
         layer->entry_capacity = capacity;
      }
   }
   if (!section_copy || !key_copy || layer->entry_count == layer->entry_capacity)
   {
      free(section_copy);
      free(key_copy);
      free(value);
      return false;
   }

   memmove(&layer->entries[index + 1], &layer->entries[index],
           (layer->entry_count - index) * sizeof(config_layer_entry_t));
   entry = &layer->entries[index];
   entry->system = system;
   entry->section = section_copy;
   entry->key = key_copy;
   entry->value = value;
   layer->entry_count++;
   return true;
}

void common_config_layer_mark_dirty(config_layer_t *layer)
{
   layer->is_dirty = true;
}

void common_config_layer_load(config_layer_t *layer)
{
   if (layer->loader)
      layer->loader->load(layer->loader, layer);
   layer->is_dirty = false;
}

void common_config_layer_save(config_layer_t *layer)
{
   if (!layer->loader || !layer->is_dirty)
      return;
   layer->loader->save(layer->loader, layer);
   layer->is_dirty = false;
}

const config_layer_entry_t *common_config_layer_entries(const config_layer_t *layer)
{
   return layer->entries;
}

uint32_t common_config_layer_entry_count(const config_layer_t *layer)
{
   return layer->entry_count;
}
