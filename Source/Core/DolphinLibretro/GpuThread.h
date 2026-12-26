/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_GPU_THREAD_H
#define DOLPHIN_LIBRETRO_GPU_THREAD_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The GPU loop on a thread of its own, for the APIs whose frontend interface lets another thread
 * submit (Vulkan, Direct3D 12): the frontend's thread starts each field and takes what is done
 * when its frame is due, and a shader compiled or anything else slow on the GPU side holds up only
 * that thread. Pictures are published by the output (Output.h) and handed over at the end of
 * retro_run. All of these are the frontend's thread's. */

/* Whether the context just made is to have one */
void libretro_gpu_thread_set_wanted(bool wanted);
bool libretro_gpu_thread_wanted(void);
bool libretro_gpu_thread_running(void);
/* Started where it is wanted and there is none; it may not be there after that */
void libretro_gpu_thread_ensure(void);
void libretro_gpu_thread_stop(void);

/* The longest the frontend's thread waits for a field: only a wedged CPU or GPU thread reaches it,
 * never a disc read, a compile or a slow field, and what reaches it degrades to repeated frames,
 * not a frozen frontend. */
#define LIBRETRO_FIELD_WEDGE_US 1000000

/* Waits for a field to end on the GPU thread since the last call, until nothing has come for
 * wedge_us; true if one did. While it waits, audio (not NULL) is called on this thread each time
 * the CPU thread has sealed a field's audio, until it returns false: the frontend gets the sound
 * when it is made, however long the picture takes. */
bool libretro_gpu_thread_wait_field(int64_t wedge_us, bool (*audio)(void));
/* Stops the GPU thread between two runs of its loop, so the frontend's thread may use the video
 * state, and lets it go again. */
void libretro_gpu_thread_park(void);
void libretro_gpu_thread_unpark(void);

RETRO_END_DECLS

#endif
