/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/State.h"

#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/HW.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/VideoInterface.h"
#include "Core/PowerPC/PowerPCC.h"
#include "VideoCommon/VideoC.h"

#define STATE_MIB 0x100000u

void core_do_state(core_system_t *system, pointer_wrap_t *p)
{
   const memory_manager_t *const mem = core_system_memory(system);
   const bool is_wii_now             = core_system_is_wii() || core_system_is_mios();
   const u32 mem1_size_now           = mem_mem1_size_real(mem);
   const u32 mem2_size_now           = mem_mem2_size_real(mem);
   bool is_wii                       = is_wii_now;
   u32 mem1_size                     = mem1_size_now;
   u32 mem2_size                     = mem2_size_now;
   int i;

   pointer_wrap_do_bool(p, &is_wii);
   if (is_wii != is_wii_now)
   {
      core_display_message("Cannot load a savestate created under %s mode in %s mode",
            is_wii ? "Wii" : "GC", is_wii_now ? "Wii" : "GC");
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }

   POINTER_WRAP_DO(p, mem1_size);
   POINTER_WRAP_DO(p, mem2_size);
   if (mem1_size != mem1_size_now || mem2_size != mem2_size_now)
   {
      core_display_message("Memory size mismatch!\n"
            "Current | MEM1 %08X (%3uMB)    MEM2 %08X (%3uMB)\n"
            "State   | MEM1 %08X (%3uMB)    MEM2 %08X (%3uMB)",
            (unsigned)mem1_size_now, (unsigned)(mem1_size_now / STATE_MIB),
            (unsigned)mem2_size_now, (unsigned)(mem2_size_now / STATE_MIB),
            (unsigned)mem1_size, (unsigned)(mem1_size / STATE_MIB),
            (unsigned)mem2_size, (unsigned)(mem2_size / STATE_MIB));
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }

   /* A movie's counters, whether it was polled, and the ticks at its last input: there are none,
    * and states have room for them */
   for (i = 0; i < 6; i++)
   {
      u64 counter    = 0;
      bool is_polled = false;
      if (i == 4)
         pointer_wrap_do_bool(p, &is_polled);
      else
         POINTER_WRAP_DO(p, counter);
   }
   pointer_wrap_do_marker(p, "Movie");

   /* the video first, so that it can clear its caches and write what changed back to RAM */
   video_do_state(p);
   pointer_wrap_do_marker(p, "video_backend");

   /* The VI event goes back on the very next half-line before the event queue is saved, as one
    * event per half-line had it: a state is the same whichever build saved it. */
   if (!pointer_wrap_is_read(p))
      vi_prepare_for_state(core_system_video_interface(system));

   /* the timing before the hardware, as a controller that changed schedules an event */
   ct_do_state(core_system_timing(system), p);
   pointer_wrap_do_marker(p, "CoreTiming");

   /* the hardware before the PowerPC, whose data cache may have to be flushed */
   hw_do_state(system, p);
   pointer_wrap_do_marker(p, "HW");

   ppc_do_state(core_system_ppc(system), p);
   pointer_wrap_do_marker(p, "PowerPC");

   if (core_system_is_wii())
      wiimotes_do_state(p);
   pointer_wrap_do_marker(p, "Wiimote");
   gecko_do_state(p);
   pointer_wrap_do_marker(p, "Gecko");
}
