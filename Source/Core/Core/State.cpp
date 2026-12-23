// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/State.h"

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/GeckoCode.h"
#include "Core/HW/HW.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/Wiimote.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

#include "VideoCommon/VideoBackendBase.h"

namespace State
{
void DoState(Core::System& system, pointer_wrap_t* p)
{
  bool is_wii = system.IsWii() || system.IsMIOS();
  const bool is_wii_currently = is_wii;
  pointer_wrap_do_bool(p, &is_wii);
  if (is_wii != is_wii_currently)
  {
    Core::DisplayMessage("Cannot load a savestate created under %s mode in %s mode",
                         is_wii ? "Wii" : "GC", is_wii_currently ? "Wii" : "GC");
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }

  // Check to make sure the emulated memory sizes are the same as the savestate
  auto& memory = system.GetMemory();
  u32 state_mem1_size = memory.ram_size_real;
  u32 state_mem2_size = memory.exram_size_real;
  POINTER_WRAP_DO(p, state_mem1_size);
  POINTER_WRAP_DO(p, state_mem2_size);
  if (state_mem1_size != memory.ram_size_real || state_mem2_size != memory.exram_size_real)
  {
    Core::DisplayMessage("Memory size mismatch!\n"
                         "Current | MEM1 %08X (%3uMB)    MEM2 %08X (%3uMB)\n"
                         "State   | MEM1 %08X (%3uMB)    MEM2 %08X (%3uMB)",
                         memory.ram_size_real, memory.ram_size_real / 0x100000U,
                         memory.exram_size_real, memory.exram_size_real / 0x100000U,
                         state_mem1_size, state_mem1_size / 0x100000U, state_mem2_size,
                         state_mem2_size / 0x100000U);
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }

  // The movie counters, kept for the state layout: no movie is ever recorded or played.
  {
    u64 movie_counters[4] = {};
    bool movie_polled = false;
    u64 movie_tick_count_at_last_input = 0;
    for (u64& counter : movie_counters)
      POINTER_WRAP_DO(p, counter);
    pointer_wrap_do_bool(p, &movie_polled);
    POINTER_WRAP_DO(p, movie_tick_count_at_last_input);
  }
  pointer_wrap_do_marker(p, "Movie");

  // Begin with video backend, so that it gets a chance to clear its caches and writeback modified
  // things to RAM
  g_video_backend->DoState(p);
  pointer_wrap_do_marker(p, "video_backend");

  // The VI event goes back on the very next half-line before the event queue is saved, as one
  // event per half-line had it: a state is the same whichever build saved it.
  if (!pointer_wrap_is_read(p))
    vi_prepare_for_state(&system.GetVideoInterface());

  // CoreTiming needs to be restored before restoring Hardware because
  // the controller code might need to schedule an event if the controller has changed.
  ct_do_state(&system.GetCoreTiming(), p);
  pointer_wrap_do_marker(p, "CoreTiming");

  // HW needs to be restored before PowerPC because the data cache might need to be flushed.
  HW::DoState(system, p);
  pointer_wrap_do_marker(p, "HW");

  ppc_do_state(system.GetPowerPC(), p);
  pointer_wrap_do_marker(p, "PowerPC");

  if (system.IsWii())
    Wiimote::DoState(p);
  pointer_wrap_do_marker(p, "Wiimote");
  Gecko::DoState(p);
  pointer_wrap_do_marker(p, "Gecko");
}
}  // namespace State
