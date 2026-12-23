/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_CONFIG_H
#define COMMON_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/Quiesce.h"

RETRO_BEGIN_DECLS

/* Settings, kept as text in layers, one of which wins for each. A setting is a config_bool_t or
 * another of the types at the end of this file: what it is called, its default, and its value as
 * last read. */

/* The layers, in ascending order of priority. Meta is none of them: the value that wins. */
enum config_layer_type
{
   CONFIG_LAYER_BASE = 0,
   CONFIG_LAYER_COMMAND_LINE,
   CONFIG_LAYER_GLOBAL_GAME,
   CONFIG_LAYER_LOCAL_GAME,
   CONFIG_LAYER_MOVIE,
   CONFIG_LAYER_CURRENT_RUN,
   CONFIG_LAYER_META,
   CONFIG_LAYER_COUNT = CONFIG_LAYER_META /* the layers a store holds */
};

/* Where a setting belongs: a file of its own, for most */
enum config_system
{
   CONFIG_SYSTEM_MAIN = 0,
   CONFIG_SYSTEM_SYSCONF,
   CONFIG_SYSTEM_GCPAD,
   CONFIG_SYSTEM_WIIPAD,
   CONFIG_SYSTEM_GCKEYBOARD,
   CONFIG_SYSTEM_GFX,
   CONFIG_SYSTEM_LOGGER,
   CONFIG_SYSTEM_SESSION,
   CONFIG_SYSTEM_GAME_SETTINGS_ONLY,
   CONFIG_SYSTEM_ACHIEVEMENTS,
   CONFIG_SYSTEM_COUNT
};

/* A key a layer has seen, with its value, or none once deleted. The strings are owned. */
typedef struct config_layer_entry
{
   int system; /* a CONFIG_SYSTEM_* */
   char *section;
   char *key;
   char *value; /* null once the key is deleted */
} config_layer_entry_t;

/* The keys of one layer, sorted by system, then section and key ignoring case */
typedef struct config_layer config_layer_t;

/* Fills a layer from where it lives and writes it back. free takes the loader away. */
typedef struct config_layer_loader
{
   void (*load)(struct config_layer_loader *loader, config_layer_t *layer);
   void (*save)(struct config_layer_loader *loader, config_layer_t *layer);
   void (*free)(struct config_layer_loader *loader);
   int layer; /* a CONFIG_LAYER_* */
} config_layer_loader_t;

/* A layer of that type, loaded through loader, which it takes; loader may be null. Null when
 * out of memory. */
config_layer_t *common_config_layer_new(int type, config_layer_loader_t *loader);
/* Saves it first */
void common_config_layer_free(config_layer_t *layer);

int common_config_layer_type(const config_layer_t *layer);
bool common_config_layer_exists(const config_layer_t *layer, int system, const char *section,
                                const char *key);
/* The value there, or null. In a layer of the store it lives until the caller leaves the
 * store's quiesce, which every way of reaching such a layer enters. */
const char *common_config_layer_get(const config_layer_t *layer, int system, const char *section,
                                    const char *key);
/* Whether the value changed. A key already seen keeps the spelling it was first given. */
bool common_config_layer_set(config_layer_t *layer, int system, const char *section,
                             const char *key, const char *value);
/* Whether there was a value */
bool common_config_layer_delete(config_layer_t *layer, int system, const char *section,
                                const char *key);
void common_config_layer_load(config_layer_t *layer);
/* Only when something changed since it was loaded or saved */
void common_config_layer_save(config_layer_t *layer);
/* The entries and their number, from one snapshot that lives as a value does */
const config_layer_entry_t *common_config_layer_entries(const config_layer_t *layer,
                                                        uint32_t *count);
/* From now on other threads may read it: a change builds a new table and retires the old one
 * through the store's quiesce, instead of changing it in place */
void common_config_layer_share(config_layer_t *layer);

/* The store: a layer of each type, read from any thread. */

/* Takes loader, and loads the layer it fills in place of the one of its type */
void common_config_add_layer(config_layer_loader_t *loader);
void common_config_remove_layer(int type);
/* The layer of that type, or null, alive until the matching exit */
config_layer_t *common_config_enter_layer(int type);
void common_config_exit_layer(void);

#define COMMON_CONFIG_NO_CALLBACK ((size_t) - 1)

/* An id for common_config_remove_callback. func(user) may be called from any thread. */
size_t common_config_add_callback(void (*func)(void *user), void *user);
/* Once it returns, func is not running and will not be called again */
void common_config_remove_callback(size_t id);
void common_config_on_changed(void);
/* Changes are counted, from 1, so cached values can tell they are stale */
extern retro_atomic_64_t common_config_version;
/* Callbacks wait until the last guard ends, then run once */
void common_config_guard_begin(void);
void common_config_guard_end(void);

void common_config_load(void);
void common_config_save(void);
void common_config_init(void);
void common_config_shutdown(void);
void common_config_clear_current_run_layer(void);

const char *common_config_system_name(int system);
/* False when no system has that name */
bool common_config_system_from_name(const char *name, int *system);
/* The first layer in search order that has a value there, or the base layer */
int common_config_active_layer(int system, const char *section, const char *key);
/* Calls found with the first value in search order, while it lives; false when no layer has
 * one */
bool common_config_get(int system, const char *section, const char *key,
                       void (*found)(void *user, const char *value), void *user);

/* Readers of the store's layers are inside it */
quiesce_t *common_config_quiesce(void);

/* What a setting is called. The strings are literals for the settings' own, and any others live as
 * long as the key is used. */
typedef struct config_key
{
   int system; /* a CONFIG_SYSTEM_* */
   const char *section;
   const char *key;
} config_key_t;

/* The same setting: sections and keys ignore case */
bool config_key_equal(const config_key_t *a, const config_key_t *b);
/* The layer whose value wins, as common_config_active_layer */
int config_key_layer(const config_key_t *at);
/* Where a change goes that a layer above the base one would hide there: the current run then */
int config_base_or_current(const config_key_t *at);
/* The key's text in a layer of the store, a change calling the callbacks */
void config_set_text(int layer, const config_key_t *at, const char *text);

/* The settings, by type. cache has the count of changes the value was read at in its high half,
 * the value's bits in the low one, and is 0 while it was never read: a read is one load. */
typedef struct config_bool
{
   config_key_t at;
   bool value; /* the default, as in all of these */
   retro_atomic_64_t cache;
} config_bool_t;

/* An enum's too, as its number */
typedef struct config_int
{
   config_key_t at;
   int32_t value;
   retro_atomic_64_t cache;
} config_int_t;

/* Written in hex */
typedef struct config_uint
{
   config_key_t at;
   uint32_t value;
   retro_atomic_64_t cache;
} config_uint_t;

typedef struct config_float
{
   config_key_t at;
   float value;
   retro_atomic_64_t cache;
} config_float_t;

/* Looked up each time: only ever read when something starts */
typedef struct config_string
{
   config_key_t at;
   const char *value;
} config_string_t;

/* As config_string_t; written in hex */
typedef struct config_u64
{
   config_key_t at;
   uint64_t value;
} config_u64_t;

/* What one is defined with; system is what follows CONFIG_SYSTEM_ */
#define CONFIG_SETTING(system, section, key, value) \
   { { CONFIG_SYSTEM_##system, section, key }, value, { 0 } }
/* and a config_string_t or config_u64_t with */
#define CONFIG_STRING(system, section, key, value) \
   { { CONFIG_SYSTEM_##system, section, key }, value }

/* The value read anew, and kept */
bool config_reread_bool(config_bool_t *setting);
int32_t config_reread_int(config_int_t *setting);
uint32_t config_reread_uint(config_uint_t *setting);

/* Whether what cache holds, read into *word, is still the value */
static INLINE bool config_is_current(retro_atomic_64_t *cache, uint64_t *word)
{
   *word = (uint64_t)retro_atomic_load_acquire_64(cache);
   return (*word >> 32) >= (uint64_t)retro_atomic_load_acquire_64(&common_config_version);
}

static INLINE bool config_get_bool(config_bool_t *setting)
{
   uint64_t word;
   return config_is_current(&setting->cache, &word) ? (word & 1) != 0
      : config_reread_bool(setting);
}

static INLINE int32_t config_get_int(config_int_t *setting)
{
   uint64_t word;
   return config_is_current(&setting->cache, &word) ? (int32_t)(uint32_t)word
      : config_reread_int(setting);
}

static INLINE uint32_t config_get_uint(config_uint_t *setting)
{
   uint64_t word;
   return config_is_current(&setting->cache, &word) ? (uint32_t)word
      : config_reread_uint(setting);
}

float config_get_float(config_float_t *setting);

/* For a setting of 16 bits: the default instead of what does not fit them */
static INLINE int16_t config_get_s16(config_int_t *setting)
{
   const int32_t value = config_get_int(setting);
   return (int16_t)(value == (int16_t)value ? value : setting->value);
}

/* read(user, value) is called with the value while it lives */
void config_read_string(const config_string_t *setting,
      void (*read)(void *user, const char *value), void *user);
/* The value on the heap, freed with free(). Never NULL. */
char *config_get_string(const config_string_t *setting);
bool config_string_is(const config_string_t *setting, const char *value);
uint64_t config_get_u64(const config_u64_t *setting);

/* layer is a CONFIG_LAYER_* */
void config_set_bool(int layer, const config_bool_t *setting, bool value);
void config_set_int(int layer, const config_int_t *setting, int32_t value);
void config_set_uint(int layer, const config_uint_t *setting, uint32_t value);
void config_set_float(int layer, const config_float_t *setting, float value);
void config_set_string(int layer, const config_string_t *setting, const char *value);

/* The value one layer has, or the default */
bool config_layer_bool(const config_layer_t *layer, const config_bool_t *setting);
uint32_t config_layer_uint(const config_layer_t *layer, const config_uint_t *setting);

RETRO_END_DECLS

#endif
