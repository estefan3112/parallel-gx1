/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/SystemC.h"

#include <string.h>

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Emulated/InfinityBase.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderPortal.h"
#include "Core/IOS/USB/UsbScan.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/XFStateManager.h"

struct core_system
{
   PPC_ALIGNED(GATHER_PIPE_SIZE) gp_fifo_t gp_fifo;

   power_pc_t ppc;
   mmu_t mmu;
   memory_manager_t memory;
   interpreter_t interpreter;
   jit_interface_t jit_interface;
   core_timing_t timing;
   cpu_manager_t cpu;

   audio_interface_t audio_interface;
   dsp_interface_t dsp;
   dvd_interface_t dvd_interface;
   dvd_thread_t dvd_thread;
   exi_t exi;
   hsp_t hsp;
   memory_interface_t memory_interface;
   processor_interface_t processor_interface;
   serial_interface_t serial_interface;
   sram_t sram;
   system_timers_t timers;
   video_interface_t video_interface;
   wii_ipc_t wii_ipc;

   command_processor_t command_processor;
   fifo_manager_t fifo;
   pixel_engine_t pixel_engine;
   geometry_shader_manager_t geometry_shader_manager;
   pixel_shader_manager_t pixel_shader_manager;
   vertex_shader_manager_t vertex_shader_manager;
   xf_state_t xf_state;
   video_events_t video_events;

   ios_kernel_t *ios; /* owned */
   infinity_base_t infinity_base;
   sky_portal_t skylander_portal;
   usb_scan_t usb_scan;
   fifo_player_t fifo_player;

   u32 simulated_memory_size;
   bool is_dual_core;
   bool is_mmu_enabled;
   bool is_pause_on_panic;
   bool is_mios;
   bool is_triforce;
   bool is_wii;
   bool is_created;
};

static core_system_t s_system;

core_system_t *core_system_instance(void)
{
   return &s_system;
}

/* The parts are given where the others are, which are all in place before any is used */
void core_system_create(void)
{
   core_system_t *const s = &s_system;
   if (s->is_created)
      return;
   memset(s, 0, sizeof(*s));
   s->is_created = true;

   /* first, as the parts can hook into them right away */
   hookable_event_init(&s->video_events.config_changed_event);
   hookable_event_init(&s->video_events.after_frame_event);
   hookable_event_init(&s->video_events.after_present_event);
   hookable_event_init(&s->video_events.vi_end_field_event);

   ai_construct(&s->audio_interface, s);
   ct_construct(&s->timing, s);
   cp_construct(&s->command_processor, s, &s->fifo, &s->processor_interface, &s->timing);
   cpu_construct(&s->cpu, s, &s->ppc, &s->fifo);
   dspi_construct(&s->dsp, s, &s->timing, &s->memory, &s->processor_interface, &s->hsp);
   dvdi_construct(&s->dvd_interface, s);
   dvdt_construct(&s->dvd_thread, s);
   exi_construct(&s->exi, s);
   fifo_construct(&s->fifo, &s->command_processor, &s->timing, &s->memory);
   gp_fifo_construct(&s->gp_fifo, &s->ppc.ppc_state.gather_pipe_ptr,
         &s->ppc.ppc_state.gather_pipe_base_ptr, &s->processor_interface, &s->memory,
         &s->command_processor, &s->jit_interface);
   infinity_base_init(&s->infinity_base);
   sky_portal_init(&s->skylander_portal);
   wii_ipc_construct(&s->wii_ipc, s);
   mem_construct(&s->memory, s);
   pe_construct(&s->pixel_engine, s);
   ppc_construct(&s->ppc, s);
   mmu_construct(&s->mmu, s, &s->memory, &s->ppc);
   pi_construct(&s->processor_interface, s, &s->ppc.ppc_state.Exceptions);
   si_construct(&s->serial_interface, s);
   st_construct(&s->timers, s, &s->ppc.ppc_state.spr[SPR_DEC], &s->ppc.ppc_state.Exceptions);
   usb_scan_init(&s->usb_scan);
   vi_construct(&s->video_interface, s, &s->timing, &s->timers, &s->processor_interface,
         &s->serial_interface, &s->video_events.vi_end_field_event);
   interp_construct(&s->interpreter, s, &s->ppc.ppc_state, &s->mmu, &s->ppc.symbol_db);
   jiti_construct(&s->jit_interface, s);
   fifop_construct(&s->fifo_player, s);

   /* the timing counts the slice down in the PPC's downcount */
   ct_attach(&s->timing, &s->ppc, &s->ppc.ppc_state.downcount, &s->fifo);
}

void core_system_destroy(void)
{
   core_system_t *const s = &s_system;
   if (!s->is_created)
      return;
   core_free_boot();
   fifop_destroy(&s->fifo_player);
   jiti_destroy(&s->jit_interface);
   vi_destroy(&s->video_interface);
   usb_scan_deinit(&s->usb_scan);
   si_destroy(&s->serial_interface);
   mmu_destroy(&s->mmu);
   ppc_destroy(&s->ppc);
   mem_destroy(&s->memory);
   sky_portal_deinit(&s->skylander_portal);
   infinity_base_deinit(&s->infinity_base);
   hsp_destroy(&s->hsp);
   fifo_destroy(&s->fifo);
   exi_destroy(&s->exi);
   dvdt_destroy(&s->dvd_thread);
   dvdi_destroy(&s->dvd_interface);
   dspi_destroy(&s->dsp);
   cpu_destroy(&s->cpu);
   ct_destroy(&s->timing);
   ios_kernel_free(s->ios);
   s->ios = NULL;
   hookable_event_free(&s->video_events.config_changed_event);
   hookable_event_free(&s->video_events.after_frame_event);
   hookable_event_free(&s->video_events.after_present_event);
   hookable_event_free(&s->video_events.vi_end_field_event);
   s->is_created = false;
}

void core_system_initialize(void)
{
   core_system_t *const s   = &s_system;
   s->is_dual_core          = config_get_bool(&MAIN_CPU_THREAD);
   s->is_mmu_enabled        = config_get_bool(&MAIN_MMU);
   s->is_pause_on_panic     = config_get_bool(&MAIN_PAUSE_ON_PANIC);
   s->simulated_memory_size = core_config_simulated_memory_size();
   fifo_update_deterministic_gpu_thread(&s->fifo, s->is_dual_core);
}

bool core_system_is_wii(void)
{
   return s_system.is_wii;
}

bool core_system_is_triforce(void)
{
   return s_system.is_triforce;
}

bool core_system_is_mios(void)
{
   return s_system.is_mios;
}

void core_system_set_is_wii(bool is_wii)
{
   s_system.is_wii = is_wii;
}

void core_system_set_is_triforce(bool is_triforce)
{
   s_system.is_triforce = is_triforce;
}

void core_system_set_is_mios(bool is_mios)
{
   s_system.is_mios = is_mios;
}

bool core_system_is_dual_core(const core_system_t *system)
{
   return system->is_dual_core;
}

bool core_system_is_mmu_enabled(const core_system_t *system)
{
   return system->is_mmu_enabled;
}

bool core_system_is_pause_on_panic(const core_system_t *system)
{
   return system->is_pause_on_panic;
}

u32 core_system_simulated_memory_size(const core_system_t *system)
{
   return system->simulated_memory_size;
}

ios_kernel_t *core_system_ios(const core_system_t *system)
{
   return system->ios;
}

void core_system_set_ios(core_system_t *system, ios_kernel_t *ios)
{
   /* the new kernel is in place before the old one goes */
   ios_kernel_t *const old = system->ios;
   system->ios             = ios;
   ios_kernel_free(old);
}

/* ---- The parts */

video_events_t *video_events_get(void)
{
   return &s_system.video_events;
}

struct memory_manager *core_system_memory(core_system_t *system)
{
   return &system->memory;
}

struct memory_interface *core_system_memory_interface(core_system_t *system)
{
   return &system->memory_interface;
}

struct core_timing *core_system_timing(core_system_t *system)
{
   return &system->timing;
}

struct cpu_manager *core_system_cpu(core_system_t *system)
{
   return &system->cpu;
}

struct system_timers *core_system_timers(core_system_t *system)
{
   return &system->timers;
}

struct dvd_interface *core_system_dvd_interface(core_system_t *system)
{
   return &system->dvd_interface;
}

struct dvd_thread *core_system_dvd_thread(core_system_t *system)
{
   return &system->dvd_thread;
}

struct exi *core_system_exi(core_system_t *system)
{
   return &system->exi;
}

struct hsp *core_system_hsp(core_system_t *system)
{
   return &system->hsp;
}

struct sram *core_system_sram(core_system_t *system)
{
   return &system->sram;
}

struct processor_interface *core_system_processor_interface(core_system_t *system)
{
   return &system->processor_interface;
}

struct audio_interface *core_system_audio_interface(core_system_t *system)
{
   return &system->audio_interface;
}

struct command_processor *core_system_command_processor(core_system_t *system)
{
   return &system->command_processor;
}

struct dsp_interface *core_system_dsp(core_system_t *system)
{
   return &system->dsp;
}

struct fifo_manager *core_system_fifo(core_system_t *system)
{
   return &system->fifo;
}

struct fifo_player *core_system_fifo_player(core_system_t *system)
{
   return &system->fifo_player;
}

struct gp_fifo *core_system_gp_fifo(core_system_t *system)
{
   return &system->gp_fifo;
}

struct pixel_engine *core_system_pixel_engine(core_system_t *system)
{
   return &system->pixel_engine;
}

struct video_interface *core_system_video_interface(core_system_t *system)
{
   return &system->video_interface;
}

struct serial_interface *core_system_serial_interface(core_system_t *system)
{
   return &system->serial_interface;
}

struct wii_ipc *core_system_wii_ipc(core_system_t *system)
{
   return &system->wii_ipc;
}

struct power_pc *core_system_ppc(core_system_t *system)
{
   return &system->ppc;
}

struct symbol_db *core_system_ppc_symbols(core_system_t *system)
{
   return &system->ppc.symbol_db;
}

struct mmu *core_system_mmu(core_system_t *system)
{
   return &system->mmu;
}

struct interpreter *core_system_interpreter(core_system_t *system)
{
   return &system->interpreter;
}

struct jit_interface *core_system_jit_interface(core_system_t *system)
{
   return &system->jit_interface;
}

struct pixel_shader_manager *core_system_pixel_shader_manager(core_system_t *system)
{
   return &system->pixel_shader_manager;
}

struct vertex_shader_manager *core_system_vertex_shader_manager(core_system_t *system)
{
   return &system->vertex_shader_manager;
}

struct geometry_shader_manager *core_system_geometry_shader_manager(core_system_t *system)
{
   return &system->geometry_shader_manager;
}

struct xf_state *core_system_xf_state(core_system_t *system)
{
   return &system->xf_state;
}

struct usb_scan *core_system_usb_scan(core_system_t *system)
{
   return &system->usb_scan;
}

struct sky_portal *core_system_skylander_portal(core_system_t *system)
{
   return &system->skylander_portal;
}

struct infinity_base *core_system_infinity_base(core_system_t *system)
{
   return &system->infinity_base;
}
