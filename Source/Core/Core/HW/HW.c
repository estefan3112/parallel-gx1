/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/HW.h"

#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterfaceC.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/IosKernel.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/PixelEngine.h"

static void hw_register_mmio(core_system_t *system)
{
   mmio_mapping_t *const mmio   = mem_mmio(core_system_memory(system));
   dvd_interface_t *const dvd   = core_system_dvd_interface(system);
   serial_interface_t *const si = core_system_serial_interface(system);
   exi_t *const exi             = core_system_exi(system);
   audio_interface_t *const ai  = core_system_audio_interface(system);

   cp_register_mmio(core_system_command_processor(system), mmio, 0x0C000000);
   pe_register_mmio(core_system_pixel_engine(system), mmio, 0x0C001000);
   vi_register_mmio(core_system_video_interface(system), mmio, 0x0C002000);
   pi_register_mmio(core_system_processor_interface(system), mmio, 0x0C003000);
   mi_register_mmio(core_system_memory_interface(system), mmio, 0x0C004000);
   dspi_register_mmio(core_system_dsp(system), mmio, 0x0C005000);
   dvdi_register_mmio(dvd, mmio, 0x0C006000, false);
   si_register_mmio(si, mmio, 0x0C006400);
   exi_register_mmio(exi, mmio, 0x0C006800);
   ai_register_mmio(ai, mmio, 0x0C006C00);
   if (core_system_is_wii())
   {
      wii_ipc_register_mmio(core_system_wii_ipc(system), mmio, 0x0D000000);
      dvdi_register_mmio(dvd, mmio, 0x0D006000, true);
      si_register_mmio(si, mmio, 0x0D006400);
      exi_register_mmio(exi, mmio, 0x0D006800);
      ai_register_mmio(ai, mmio, 0x0D006C00);
   }
}

bool hw_init(core_system_t *system, const struct sram *override_sram)
{
   system_timers_t *const timers = core_system_timers(system);

   if (!mem_init(core_system_memory(system)))
      return false;

   ct_init(core_system_timing(system));
   st_pre_init(timers);

   ai_init(core_system_audio_interface(system));
   vi_init(core_system_video_interface(system));
   si_init(core_system_serial_interface(system));
   pi_init(core_system_processor_interface(system));
   exi_init(core_system_exi(system), override_sram);
   hsp_init(core_system_hsp(system), system);
   mi_init(core_system_memory_interface(system));
   dspi_init(core_system_dsp(system), config_get_bool(&MAIN_DSP_HLE));
   dvdi_init(core_system_dvd_interface(system));
   gp_fifo_init(core_system_gp_fifo(system));
   cpu_init(core_system_cpu(system), (enum cpu_core_kind)config_get_int(&MAIN_CPU_CORE));
   st_init(timers);

   if (core_system_is_wii())
   {
      wii_ipc_init(core_system_wii_ipc(system));
      ios_init(system); /* after the memory */
   }

   hw_register_mmio(system);
   return true;
}

void hw_shutdown(core_system_t *system)
{
   /* before the memory, and whatever the console is: it can be in GC mode (MIOS) */
   ios_shutdown(system);

   st_shutdown(core_system_timers(system));
   cpu_shutdown(core_system_cpu(system));
   dvdi_shutdown(core_system_dvd_interface(system));
   dspi_shutdown(core_system_dsp(system));
   mi_init(core_system_memory_interface(system));
   mem_shutdown(core_system_memory(system));
   hsp_shutdown(core_system_hsp(system));
   exi_shutdown(core_system_exi(system));
   si_shutdown(core_system_serial_interface(system));

   ct_shutdown(core_system_timing(system));
}

void hw_do_state(core_system_t *system, pointer_wrap_t *p)
{
   memory_interface_t *const mi = core_system_memory_interface(system);

   mem_do_state(core_system_memory(system), p);
   pointer_wrap_do_marker(p, "Memory");
   POINTER_WRAP_DO(p, *mi);
   pointer_wrap_do_marker(p, "MemoryInterface");
   vi_do_state(core_system_video_interface(system), p);
   pointer_wrap_do_marker(p, "VideoInterface");
   si_do_state(core_system_serial_interface(system), p);
   pointer_wrap_do_marker(p, "SerialInterface");
   pi_do_state(core_system_processor_interface(system), p);
   pointer_wrap_do_marker(p, "ProcessorInterface");
   dspi_do_state(core_system_dsp(system), p);
   pointer_wrap_do_marker(p, "DSP");
   dvdi_do_state(core_system_dvd_interface(system), p);
   pointer_wrap_do_marker(p, "DVDInterface");
   gp_fifo_do_state(core_system_gp_fifo(system), p);
   pointer_wrap_do_marker(p, "GPFifo");
   exi_do_state(core_system_exi(system), p);
   pointer_wrap_do_marker(p, "ExpansionInterface");
   ai_do_state(core_system_audio_interface(system), p);
   pointer_wrap_do_marker(p, "AudioInterface");
   hsp_do_state(core_system_hsp(system), p);
   pointer_wrap_do_marker(p, "HSP");

   if (core_system_is_wii())
   {
      wii_ipc_do_state(core_system_wii_ipc(system), p);
      pointer_wrap_do_marker(p, "IOS");
      ios_kernel_do_state(core_system_ios(system), p);
      pointer_wrap_do_marker(p, "IOS::HLE");
   }

   pointer_wrap_do_marker(p, "WIIHW");
}
