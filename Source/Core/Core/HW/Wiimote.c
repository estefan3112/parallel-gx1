/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Wiimote.h"

#include <boolean.h>
#include <retro_atomic.h>

#include "Common/Config/Config.h"
#include "Common/PointerWrap.h"
#include "Core/HW/CPU.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/HW/WiimoteEmu/WiimoteEmuC.h"
#include "Core/HW/WiimoteReal/WiimoteRealC.h"
#include "Core/IOS/USB/Bluetooth/BluetoothEmu.h"
#include "Core/State.h"
#include "Core/SystemC.h"
#include "InputCommon/InputConfig.h"

static void wiimotes_update_changed_sources(void *context);

static input_config_t s_config = INPUT_CONFIG_INIT(WIIMOTE_INI_NAME, "Wii Remote", "Wiimote",
      "Wiimote");
static retro_atomic_int_t s_sources[MAX_BBMOTES]; /* WIIMOTE_SOURCE_* */
static size_t s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;

/* The sources the emulated Bluetooth device is still to be told of, one bit each, and the one job
 * the CPU thread tells it from: queued at most once at a time, the frontend not waiting on it. */
static retro_atomic_int_t s_sources_to_update;
static retro_atomic_int_t s_update_job_queued;
static cpu_job_t s_update_job = { { NULL }, wiimotes_update_changed_sources, NULL, NULL };

/* The sources */

wiimote_source_t wiimote_source(unsigned index)
{
   return (wiimote_source_t)retro_atomic_load_acquire_int(&s_sources[index]);
}

hid_source_t *wiimote_hid_source(unsigned index)
{
   switch (wiimote_source(index))
   {
      case WIIMOTE_SOURCE_EMULATED:
         return wiimote_emu_hid_source(input_config_controller(&s_config, (int)index));
      case WIIMOTE_SOURCE_REAL:
         return wiimote_real_hid_source(index);
      default:
         return NULL;
   }
}

void wiimote_update_source(unsigned index)
{
   bluetooth_emu_set_source(core_system_ios(core_system_instance()), index,
         wiimote_hid_source(index));
}

/* The CPU thread */
static void wiimotes_update_changed_sources(void *context)
{
   int sources;
   unsigned i;
   (void)context;
   /* Re-armed first: a change from here on queues the job again, or is taken below. */
   retro_atomic_exchange_int(&s_update_job_queued, 0);
   sources = retro_atomic_exchange_int(&s_sources_to_update, 0);
   for (i = 0; i < MAX_BBMOTES; i++)
   {
      if (sources & (1 << i))
         wiimote_update_source(i);
   }
}

void wiimote_set_source(unsigned index, wiimote_source_t source)
{
   core_system_t *const system = core_system_instance();

   if (retro_atomic_exchange_int(&s_sources[index], (int)source) == (int)source)
      return;
   wiimote_real_source_changed(index);

   if (core_is_cpu_thread() || !core_is_running(system))
   {
      wiimote_update_source(index);
      return;
   }
   retro_atomic_fetch_or_int(&s_sources_to_update, 1 << index);
   if (!retro_atomic_exchange_int(&s_update_job_queued, 1))
      cpu_add_job(core_system_cpu(system), &s_update_job);
}

static void wiimotes_refresh_sources(void *user)
{
   unsigned i;
   (void)user;
   for (i = 0; i < MAX_BBMOTES; i++)
      wiimote_set_source(i, (wiimote_source_t)config_get_int(&WIIMOTE_SOURCES[i]));
}

/* The emulated remotes */

struct input_config *wiimotes_config(void)
{
   return &s_config;
}

void wiimotes_load_config(void)
{
   input_config_load(&s_config);
}

void wiimotes_generate_textures(void)
{
   input_config_generate_textures(&s_config);
}

void wiimotes_init(void)
{
   if (input_config_needs_controllers(&s_config))
   {
      unsigned i;
      for (i = 0; i < MAX_BBMOTES; i++)
         input_config_add(&s_config, wiimote_emu_new(i));
   }
   input_config_register_hotplug(&s_config);
   wiimotes_load_config();

   if (s_config_callback_id == COMMON_CONFIG_NO_CALLBACK)
      s_config_callback_id = common_config_add_callback(wiimotes_refresh_sources, NULL);
   /* a job the last game's CPU thread dropped at shutdown is not queued */
   retro_atomic_store_release_int(&s_update_job_queued, 0);
   retro_atomic_store_release_int(&s_sources_to_update, 0);
   wiimotes_refresh_sources(NULL);

   wiimote_real_init();
}

void wiimotes_shutdown(void)
{
   input_config_deinit(&s_config);
   wiimote_real_stop();
   if (s_config_callback_id != COMMON_CONFIG_NO_CALLBACK)
   {
      common_config_remove_callback(s_config_callback_id);
      s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;
   }
}

void wiimotes_reset(void)
{
   int i;
   for (i = 0; i < MAX_BBMOTES; i++)
      wiimote_emu_reset(input_config_controller(&s_config, i));
}

void wiimotes_do_state(pointer_wrap_t *p)
{
   unsigned i;
   for (i = 0; i < MAX_BBMOTES; i++)
   {
      const wiimote_source_t source = wiimote_source(i);
      uint8_t state_source          = (uint8_t)source;
      POINTER_WRAP_DO(p, state_source);

      if (state_source == WIIMOTE_SOURCE_EMULATED)
         wiimote_emu_do_state(input_config_controller(&s_config, (int)i), p);

      /* a real remote, or another than the state has, is connected again on load */
      if (pointer_wrap_is_read(p)
            && (source == WIIMOTE_SOURCE_REAL || state_source != (uint8_t)source))
         wiimote_update_source(i);
   }
}
