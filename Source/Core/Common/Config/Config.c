/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Config/Config.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include <retro_atomic.h>

#include "Common/CallGate.h"
#include "Common/CommonFuncs.h"
#include "Common/Quiesce.h"
#include "Common/ValueText.h"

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
static retro_atomic_ptr_t s_layers[CONFIG_LAYER_COUNT];
static retro_atomic_ptr_t s_callbacks[CONFIG_MAX_CALLBACKS];
static retro_atomic_size_t s_next_callback_id;
static retro_atomic_int_t s_callback_guards;

/* 0 is what a setting never read has kept */
retro_atomic_64_t common_config_version = {1};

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
   retro_atomic_fetch_add_64(&common_config_version, 1);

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

bool config_key_equal(const config_key_t *a, const config_key_t *b)
{
   return a->system == b->system && !strcasecmp(a->section, b->section)
         && !strcasecmp(a->key, b->key);
}

int config_key_layer(const config_key_t *at)
{
   return common_config_active_layer(at->system, at->section, at->key);
}

int config_base_or_current(const config_key_t *at)
{
   return config_key_layer(at) == CONFIG_LAYER_BASE ? CONFIG_LAYER_BASE
      : CONFIG_LAYER_CURRENT_RUN;
}

void config_set_text(int layer, const config_key_t *at, const char *text)
{
   config_layer_t *const to = common_config_enter_layer(layer);
   const bool changed       = to
         && common_config_layer_set(to, at->system, at->section, at->key, text);
   common_config_exit_layer();
   if (changed)
      common_config_on_changed();
}

/* Keeps bits as the value at version, unless a newer one was kept meanwhile */
static void config_keep(retro_atomic_64_t *cache, uint64_t version, uint32_t bits)
{
   const uint64_t word = (version << 32) | bits;
   int64_t kept        = retro_atomic_load_acquire_64(cache);
   while (((uint64_t)kept >> 32) < version)
   {
      if (retro_atomic_cas_64(cache, kept, (int64_t)word))
         return;
      kept = retro_atomic_load_acquire_64(cache);
   }
}

static uint64_t config_version_now(void)
{
   return (uint64_t)retro_atomic_load_acquire_64(&common_config_version);
}

static bool config_find(const config_key_t *at, void (*found)(void *user, const char *value),
      void *user)
{
   return common_config_get(at->system, at->section, at->key, found, user);
}

/* Each leaves the default in *user alone when the text is no such value */
static void config_parse_bool(void *user, const char *text)
{
   common_value_parse_bool(text, (bool *)user);
}

static void config_parse_int(void *user, const char *text)
{
   int64_t value;
   if (common_value_parse_signed(text, 0, INT32_MIN, INT32_MAX, &value))
      *(int32_t *)user = (int32_t)value;
}

static void config_parse_uint(void *user, const char *text)
{
   uint64_t value;
   if (common_value_parse_unsigned(text, 0, UINT32_MAX, &value))
      *(uint32_t *)user = (uint32_t)value;
}

static void config_parse_float(void *user, const char *text)
{
   common_value_parse_float(text, (float *)user);
}

bool config_reread_bool(config_bool_t *setting)
{
   const uint64_t version = config_version_now();
   bool value             = setting->value;
   config_find(&setting->at, config_parse_bool, &value);
   config_keep(&setting->cache, version, value ? 1 : 0);
   return value;
}

int32_t config_reread_int(config_int_t *setting)
{
   const uint64_t version = config_version_now();
   int32_t value          = setting->value;
   config_find(&setting->at, config_parse_int, &value);
   config_keep(&setting->cache, version, (uint32_t)value);
   return value;
}

uint32_t config_reread_uint(config_uint_t *setting)
{
   const uint64_t version = config_version_now();
   uint32_t value         = setting->value;
   config_find(&setting->at, config_parse_uint, &value);
   config_keep(&setting->cache, version, value);
   return value;
}

float config_get_float(config_float_t *setting)
{
   uint64_t version;
   uint64_t word;
   uint32_t bits;
   float value;
   if (config_is_current(&setting->cache, &word))
   {
      bits = (uint32_t)word;
      memcpy(&value, &bits, sizeof(value));
      return value;
   }
   version = config_version_now();
   value   = setting->value;
   config_find(&setting->at, config_parse_float, &value);
   memcpy(&bits, &value, sizeof(bits));
   config_keep(&setting->cache, version, bits);
   return value;
}

void config_read_string(const config_string_t *setting,
      void (*read)(void *user, const char *value), void *user)
{
   if (!config_find(&setting->at, read, user))
      read(user, setting->value);
}

static void config_copy_string(void *user, const char *value)
{
   const size_t size = strlen(value) + 1;
   char *const copy  = (char *)malloc(size);
   if (!copy)
      abort();
   *(char **)user = (char *)memcpy(copy, value, size);
}

char *config_get_string(const config_string_t *setting)
{
   char *value = NULL;
   config_read_string(setting, config_copy_string, &value);
   return value;
}

struct config_string_test
{
   const char *value;
   bool same;
};

static void config_test_string(void *user, const char *value)
{
   struct config_string_test *const test = (struct config_string_test *)user;
   test->same                            = !strcmp(value, test->value);
}

bool config_string_is(const config_string_t *setting, const char *value)
{
   struct config_string_test test;
   test.value = value;
   test.same  = false;
   config_read_string(setting, config_test_string, &test);
   return test.same;
}

static void config_parse_u64(void *user, const char *text)
{
   common_value_parse_unsigned(text, 0, UINT64_MAX, (uint64_t *)user);
}

uint64_t config_get_u64(const config_u64_t *setting)
{
   uint64_t value = setting->value;
   config_find(&setting->at, config_parse_u64, &value);
   return value;
}

void config_set_bool(int layer, const config_bool_t *setting, bool value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_bool(text, sizeof(text), value);
   config_set_text(layer, &setting->at, text);
}

void config_set_int(int layer, const config_int_t *setting, int32_t value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_signed(text, sizeof(text), value);
   config_set_text(layer, &setting->at, text);
}

void config_set_uint(int layer, const config_uint_t *setting, uint32_t value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_u32(text, sizeof(text), value);
   config_set_text(layer, &setting->at, text);
}

void config_set_float(int layer, const config_float_t *setting, float value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_float(text, sizeof(text), value);
   config_set_text(layer, &setting->at, text);
}

void config_set_string(int layer, const config_string_t *setting, const char *value)
{
   config_set_text(layer, &setting->at, value);
}

static const char *config_layer_text(const config_layer_t *layer, const config_key_t *at)
{
   return common_config_layer_get(layer, at->system, at->section, at->key);
}

bool config_layer_bool(const config_layer_t *layer, const config_bool_t *setting)
{
   const char *const text = config_layer_text(layer, &setting->at);
   bool value             = setting->value;
   if (text)
      config_parse_bool(&value, text);
   return value;
}

uint32_t config_layer_uint(const config_layer_t *layer, const config_uint_t *setting)
{
   const char *const text = config_layer_text(layer, &setting->at);
   uint32_t value         = setting->value;
   if (text)
      config_parse_uint(&value, text);
   return value;
}
