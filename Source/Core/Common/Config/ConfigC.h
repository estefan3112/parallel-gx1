/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_CONFIG_C_H
#define COMMON_CONFIG_C_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Quiesce.h"

RETRO_BEGIN_DECLS

/* The layers, in the order of Config::LayerType */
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

/* The systems, in the order of Config::System */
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
void common_config_layer_mark_dirty(config_layer_t *layer);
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
/* Changes are counted, so cached values can tell they are stale */
uint64_t common_config_version(void);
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
/* Guards the cached values of settings too wide for one atomic word */
quiesce_t *common_config_info_quiesce(void);

RETRO_END_DECLS

#endif
