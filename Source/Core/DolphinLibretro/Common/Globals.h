#pragma once

#include <libretro.h>
#include <vector>

#include <retro_atomic.h>

#include "Common/CallGate.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#include "Core/ActionReplay.h"
#include "Core/GeckoCode.h"
#include "Core/IOS/USB/Emulated/Microphone.h"

namespace Libretro
{
// The C globals under their C++ names
inline constexpr retro_environment_t& environ_cb = libretro_environ_cb;
inline constexpr bool& g_emuthread_launched = libretro_emuthread_launched;
// Defined in Boot.cpp
extern Gecko::GeckoCodeList g_gecko_codes;
extern ActionReplay::ARCodeList g_ar_codes;

/* retro_run may return with the field it started still running on the
 * CPU thread, when that thread is held up. Whatever pauses the CPU
 * thread from the frontend's (a savestate, a cheat, a disc change,
 * unloading) first runs the GPU until that field ends, so the CPU thread
 * is paused at a field's end as it would be after a full retro_run, and
 * never waiting on the GPU, which only this thread runs. */
void FinishFieldInFlight();
/* After what FinishFieldInFlight was for: a parked GPU thread goes on. */
void ResumeAfterField();
/* The disk control interface, given to the frontend in retro_init: set_initial_image is only
 * called before the content is loaded when the interface is there by then. */
void InitDiskControlInterface();
inline constexpr unsigned g_gbplayer_subsystem_id = 0x101;
/* Any thread: the console powered off, so the frontend is asked to close the game from its own
 * thread, in the next retro_run. */
inline void RequestShutdown()
{
  libretro_request_shutdown();
}
/* The frontend's thread: whether a shutdown was asked for since the last call. */
inline bool TakeShutdownRequest()
{
  return libretro_take_shutdown_request();
}

namespace Input
{
inline constexpr retro_microphone_interface& g_microphone_interface = libretro_microphone_interface;
inline constexpr bool& g_has_microphone_support = libretro_has_microphone_support;
inline constexpr bool (&g_gc_mic_button)[4] = libretro_gc_mic_button;
// Open emulated USB microphones, polled by the frontend thread inside
// g_microphone_poll_gate; the emulation thread adds and removes them.
constexpr int MAX_ACTIVE_MICROPHONES = LIBRETRO_MAX_ACTIVE_MICROPHONES;
inline constexpr retro_atomic_ptr_t (&g_active_microphones)[MAX_ACTIVE_MICROPHONES] =
    libretro_active_microphones;
inline constexpr call_gate_t& g_microphone_poll_gate = libretro_microphone_poll_gate;
} // namespace Input

namespace Video
{
inline constexpr retro_video_refresh_t& video_cb = libretro_video_cb;
inline constexpr retro_hw_render_callback& hw_render = libretro_hw_render;
}  // namespace Video
}  // namespace Libretro
