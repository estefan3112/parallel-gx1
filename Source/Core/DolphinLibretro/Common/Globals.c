/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Common/GlobalsC.h"

retro_environment_t libretro_environ_cb;
retro_video_refresh_t libretro_video_cb;
struct retro_hw_render_callback libretro_hw_render;

bool libretro_emuthread_launched;

static retro_atomic_int_t s_shutdown_requested;

void libretro_request_shutdown(void)
{
   retro_atomic_store_release_int(&s_shutdown_requested, 1);
}

bool libretro_take_shutdown_request(void)
{
   return retro_atomic_load_acquire_int(&s_shutdown_requested) &&
          retro_atomic_exchange_int(&s_shutdown_requested, 0);
}

struct retro_microphone_interface libretro_microphone_interface;
bool libretro_has_microphone_support;
bool libretro_gc_mic_button[4];
retro_atomic_ptr_t libretro_active_microphones[LIBRETRO_MAX_ACTIVE_MICROPHONES];
call_gate_t libretro_microphone_poll_gate;
