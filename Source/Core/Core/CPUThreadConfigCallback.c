/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/CPUThreadConfigCallback.h"

#include <stdlib.h>

#include <boolean.h>
#include <retro_atomic.h>

#include "Core/SystemC.h"

#define CPU_CONFIG_MAX_CALLBACKS 64

struct cpu_config_callback
{
   size_t id;
   void (*func)(void *user);
   void *user;
};

/* In the order they were added */
static struct cpu_config_callback s_callbacks[CPU_CONFIG_MAX_CALLBACKS];
static size_t s_num_callbacks;
static size_t s_next_id;
static retro_atomic_int_t s_changed;

static void cpu_config_run_callbacks(void)
{
   size_t i;
   for (i = 0; i < s_num_callbacks; i++)
      s_callbacks[i].func(s_callbacks[i].user);
}

static void cpu_config_on_changed(void *user)
{
   const bool on_cpu_thread = core_is_cpu_thread();
   (void)user;
   retro_atomic_store_relaxed_int(&s_changed, !on_cpu_thread);
   if (on_cpu_thread)
      cpu_config_run_callbacks();
}

size_t cpu_config_add_callback(void (*func)(void *user), void *user)
{
   static bool s_added;
   struct cpu_config_callback *callback;

   if (!s_added)
   {
      s_added = true;
      common_config_add_callback(cpu_config_on_changed, NULL);
   }

   /* So many live ones are a leak in a caller, not a load to grow for */
   if (s_num_callbacks == CPU_CONFIG_MAX_CALLBACKS)
      abort();
   callback       = &s_callbacks[s_num_callbacks++];
   callback->id   = s_next_id++;
   callback->func = func;
   callback->user = user;
   return callback->id;
}

void cpu_config_remove_callback(size_t id)
{
   size_t i;
   for (i = 0; i < s_num_callbacks; i++)
   {
      if (s_callbacks[i].id != id)
         continue;
      s_num_callbacks--;
      for (; i < s_num_callbacks; i++)
         s_callbacks[i] = s_callbacks[i + 1];
      return;
   }
}

void cpu_config_check_for_changes(void)
{
   if (retro_atomic_exchange_int(&s_changed, 0))
      cpu_config_run_callbacks();
}
