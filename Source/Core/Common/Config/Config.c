/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Config/ConfigC.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/CallGate.h"
#include "Common/Quiesce.h"

/* Every structure here is read far more often than written, and read from any thread: a
 * published pointer per entry, swapped whole by writers and freed once no reader is inside. */

typedef struct config_layer_ref
{
   quiesce_node_t node;   /* first: the free callback casts it back to the whole */
   config_layer_t *layer; /* owned */
} config_layer_ref_t;

typedef struct config_callback_ref
{
   quiesce_node_t node; /* first, as above */
   size_t id;
   void (*func)(void *user);
   void *user;
   call_gate_t gate;
} config_callback_ref_t;

/* Callbacks registered at once; Dolphin uses a few dozen. */
#define CONFIG_MAX_CALLBACKS 128

static quiesce_t s_quiesce;
static quiesce_t s_info_quiesce;
static retro_atomic_ptr_t s_layers[CONFIG_LAYER_COUNT];
static retro_atomic_ptr_t s_callbacks[CONFIG_MAX_CALLBACKS];
static retro_atomic_size_t s_next_callback_id;
static retro_atomic_int_t s_callback_guards;
static retro_atomic_64_t s_config_version;

/* The search order, from the layer that wins */
static const int s_search_order[CONFIG_LAYER_COUNT] = {
      CONFIG_LAYER_CURRENT_RUN, CONFIG_LAYER_MOVIE,        CONFIG_LAYER_LOCAL_GAME,
      CONFIG_LAYER_GLOBAL_GAME, CONFIG_LAYER_COMMAND_LINE, CONFIG_LAYER_BASE,
};

/* Each system's name, in the order of the systems */
static const char *const s_system_names[CONFIG_SYSTEM_COUNT] = {
      "Dolphin",  "SYSCONF", "GCPad",   "Wiimote",          "GCKeyboard",
      "Graphics", "Logger",  "Session", "GameSettingsOnly", "Achievements",
};

quiesce_t *common_config_quiesce(void)
{
   return &s_quiesce;
}

quiesce_t *common_config_info_quiesce(void)
{
   return &s_info_quiesce;
}

static void config_free_layer_ref(quiesce_node_t *node)
{
   config_layer_ref_t *const ref = (config_layer_ref_t *)node;
   common_config_layer_free(ref->layer);
   free(ref);
}

static void config_free_callback_ref(quiesce_node_t *node)
{
   free(node);
}

/* Callers are inside s_quiesce; the layer stays alive until they leave. */
static config_layer_t *config_peek_layer(int type)
{
   const config_layer_ref_t *const ref =
         (const config_layer_ref_t *)retro_atomic_load_acquire_ptr(&s_layers[type]);
   return ref ? ref->layer : NULL;
}

/* takes layer */
static void config_publish_layer(int type, config_layer_t *layer)
{
   config_layer_ref_t *ref = NULL;
   void *old;
   if (layer)
   {
      ref = (config_layer_ref_t *)calloc(1, sizeof(*ref));
      if (!ref)
         abort();
      ref->layer = layer;
      common_config_layer_share(layer);
   }
   old = retro_atomic_exchange_ptr(&s_layers[type], ref);
   if (old)
      quiesce_retire(&s_quiesce, &((config_layer_ref_t *)old)->node, config_free_layer_ref);
}

config_layer_t *common_config_enter_layer(int type)
{
   quiesce_enter(&s_quiesce);
   return config_peek_layer(type);
}

void common_config_exit_layer(void)
{
   quiesce_exit(&s_quiesce);
}

void common_config_add_layer(config_layer_loader_t *loader)
{
   const int type = loader->layer;
   config_layer_t *const layer = common_config_layer_new(type, loader);
   if (!layer)
      abort();
   config_publish_layer(type, layer);
   common_config_on_changed();
}

void common_config_remove_layer(int type)
{
   config_publish_layer(type, NULL);
   common_config_on_changed();
}

size_t common_config_add_callback(void (*func)(void *user), void *user)
{
   size_t i;
   config_callback_ref_t *const ref = (config_callback_ref_t *)calloc(1, sizeof(*ref));
   if (!ref)
      abort();
   ref->func = func;
   ref->user = user;
   ref->id = retro_atomic_fetch_add_size(&s_next_callback_id, 1);
   for (i = 0; i < CONFIG_MAX_CALLBACKS; i++)
   {
      if (!retro_atomic_load_acquire_ptr(&s_callbacks[i]) &&
          retro_atomic_cas_ptr(&s_callbacks[i], NULL, ref))
         return ref->id;
   }
   /* More live callbacks than CONFIG_MAX_CALLBACKS: a leak in the caller, not a load to grow
    * for. */
   abort();
   return COMMON_CONFIG_NO_CALLBACK;
}

void common_config_remove_callback(size_t id)
{
   size_t i;
   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_MAX_CALLBACKS; i++)
   {
      config_callback_ref_t *const ref =
            (config_callback_ref_t *)retro_atomic_load_acquire_ptr(&s_callbacks[i]);
      if (!ref || ref->id != id || !retro_atomic_cas_ptr(&s_callbacks[i], ref, NULL))
         continue;

      /* A trigger on another thread may still be inside it, and the caller is about to free
       * whatever it captured. */
      call_gate_close(&ref->gate);
      quiesce_retire(&s_quiesce, &ref->node, config_free_callback_ref);
      break;
   }
   quiesce_exit(&s_quiesce);
}

void common_config_on_changed(void)
{
   size_t i;
   /* Increment the config version to invalidate caches. To ensure that getters do not return
    * stale data, this should always be done even when callbacks are suppressed. */
   retro_atomic_fetch_add_64(&s_config_version, 1);

   if (retro_atomic_load_acquire_int(&s_callback_guards))
      return;

   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_MAX_CALLBACKS; i++)
   {
      call_gate_frame_t frame;
      config_callback_ref_t *const ref =
            (config_callback_ref_t *)retro_atomic_load_acquire_ptr(&s_callbacks[i]);
      if (!ref)
         continue;
      if (call_gate_enter(&ref->gate, &frame))
      {
         ref->func(ref->user);
         call_gate_exit(&ref->gate, &frame);
      }
   }
   quiesce_exit(&s_quiesce);
}

uint64_t common_config_version(void)
{
   return (uint64_t)retro_atomic_load_acquire_64(&s_config_version);
}

void common_config_guard_begin(void)
{
   retro_atomic_inc_int(&s_callback_guards);
}

void common_config_guard_end(void)
{
   if (retro_atomic_fetch_sub_int(&s_callback_guards, 1) != 1)
      return;
   common_config_on_changed();
}

void common_config_load(void)
{
   int i;
   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_LAYER_COUNT; i++)
   {
      config_layer_t *const layer = config_peek_layer(i);
      if (layer)
         common_config_layer_load(layer);
   }
   quiesce_exit(&s_quiesce);
   common_config_on_changed();
}

void common_config_save(void)
{
   int i;
   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_LAYER_COUNT; i++)
   {
      config_layer_t *const layer = config_peek_layer(i);
      if (layer)
         common_config_layer_save(layer);
   }
   quiesce_exit(&s_quiesce);
   common_config_on_changed();
}

void common_config_init(void)
{
   /* These layers contain temporary values */
   common_config_clear_current_run_layer();
}

void common_config_shutdown(void)
{
   int i;
   for (i = 0; i < CONFIG_LAYER_COUNT; i++)
      config_publish_layer(i, NULL);
}

void common_config_clear_current_run_layer(void)
{
   config_layer_t *const layer = common_config_layer_new(CONFIG_LAYER_CURRENT_RUN, NULL);
   if (!layer)
      abort();
   config_publish_layer(CONFIG_LAYER_CURRENT_RUN, layer);
}

const char *common_config_system_name(int system)
{
   return s_system_names[system];
}

bool common_config_system_from_name(const char *name, int *system)
{
   int i;
   for (i = 0; i < CONFIG_SYSTEM_COUNT; i++)
   {
      if (!strcmp(s_system_names[i], name))
      {
         *system = i;
         return true;
      }
   }
   return false;
}

int common_config_active_layer(int system, const char *section, const char *key)
{
   /* If config is not present in any layer, base layer is considered active. */
   int result = CONFIG_LAYER_BASE;
   int i;
   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_LAYER_COUNT; i++)
   {
      const config_layer_t *const layer = config_peek_layer(s_search_order[i]);
      if (layer && common_config_layer_exists(layer, system, section, key))
      {
         result = s_search_order[i];
         break;
      }
   }
   quiesce_exit(&s_quiesce);
   return result;
}

bool common_config_get(int system, const char *section, const char *key,
                       void (*found)(void *user, const char *value), void *user)
{
   bool result = false;
   int i;
   quiesce_enter(&s_quiesce);
   for (i = 0; i < CONFIG_LAYER_COUNT; i++)
   {
      const config_layer_t *const layer = config_peek_layer(s_search_order[i]);
      const char *const value = layer ? common_config_layer_get(layer, system, section, key) : NULL;
      if (value)
      {
         found(user, value);
         result = true;
         break;
      }
   }
   quiesce_exit(&s_quiesce);
   return result;
}
