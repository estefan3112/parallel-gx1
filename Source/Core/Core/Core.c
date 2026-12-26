/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/CPUDetect.h"
#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FatFsUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Thread.h"
#include "Core/Boot/Boot.h"
#include "Core/BootManager.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/DSPEmulator.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/HW.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/Wiimote.h"
#include "Core/Host.h"
#include "Core/IOS/IosKernel.h"
#include "Core/MemTools.h"
#include "Core/NetworkCapture.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/Wc24Patches.h"
#include "Core/WiiRoot.h"
#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/GCAdapter.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/HiresTextures.h"

#if defined(_MSC_VER) && !defined(__clang__)
#define CORE_THREAD_LOCAL __declspec(thread)
#else
#define CORE_THREAD_LOCAL __thread
#endif

/* Holds what the guest's unreturned calls can leave in a timing slice (JitBase.c) */
#define CPU_THREAD_STACK_SIZE (8 * 1024 * 1024)

/* What a boot brought up, taken down again in reverse (core_take_down): on the emulation thread
 * when it is done, or when the boot fails; in single core, where the emulation has no thread, by
 * core_shutdown. */
typedef struct core_stages
{
   bool state;    /* the state goes back to uninitialized */
   bool sd_sync;  /* the Wii SD card image is synced back to its folder */
   bool config;   /* the settings are as before the game */
   bool hw;       /* the hardware is shut down */
   bool gpu_loop; /* dual core: the GPU loop is told to stop */
} core_stages_t;

static core_stages_t s_stages;
static boot_parameters_t *s_boot; /* owned, until the emulation takes it */
static sthread_t *s_emu_thread;   /* dual core */

/* Never paused: that is this running while the CPU is stepping. */
static retro_atomic_int_t s_state; /* a core_state_t */

/* In single core, the FIFO player's CPU core stays injected after the boot: cpu_run_single_frame
 * runs it a field at a time, and it is taken out before the hardware it drives is shut down. */
static bool s_has_fifo_core;

static bool s_frame_step;
static CORE_THREAD_LOCAL int s_is_cpu_thread;

/* The frame gate (dual core): the CPU thread runs one field per retro_run.
 * At a field's end it counts the field ended, lets the GPU loop finish it,
 * and parks until the frontend's thread grants the next; between two
 * retro_runs it runs nothing. The field the thread boots into counts as
 * granted. A request that stops the CPU thread (a pause, a savestate,
 * shutdown) kicks it out of the gate, where it stops just as a break at
 * the field's end would; resumed, it waits at the gate again before it
 * runs on, so it never runs a field the frontend did not ask for. */
static retro_atomic_int_t s_fields_granted; /* the frontend's thread */
static retro_atomic_int_t s_fields_ended;   /* the CPU thread */
static retro_eventcount_t s_frame_gate;
static bool s_frame_gate_ready;
static bool s_frame_gate_owed; /* the CPU thread: it left the gate ungranted */

/* The field's audio, on the CPU thread */
static u64 s_audio_last_ticks;
static u64 s_audio_remainder;

static void core_log(const char *what)
{
   common_log(COMMON_LOG_LINFO, COMMON_LOG_CONSOLE, __FILE__, __LINE__, "[%d] %s",
         common_current_thread_id(), what);
}

static void core_alert(const char *text)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, "%s",
         text);
}

/* ---- The state */

bool core_is_running(core_system_t *system)
{
   (void)system;
   return retro_atomic_load_acquire_int(&s_state) == CORE_STATE_RUNNING;
}

bool core_is_uninitialized(core_system_t *system)
{
   (void)system;
   return retro_atomic_load_acquire_int(&s_state) == CORE_STATE_UNINITIALIZED;
}

bool core_is_stopping(core_system_t *system)
{
   (void)system;
   return retro_atomic_load_acquire_int(&s_state) == CORE_STATE_STOPPING;
}

core_state_t core_get_state(core_system_t *system)
{
   const core_state_t state = (core_state_t)retro_atomic_load_acquire_int(&s_state);
   if (state == CORE_STATE_RUNNING && cpu_is_stepping(core_system_cpu(system)))
      return CORE_STATE_PAUSED;
   return state;
}

static void reset_rumble(void)
{
   int i;
   gc_adapter_reset_rumble();
   for (i = 0; i < 4 && pad_is_initialized(); i++)
      pad_reset_rumble(i);
}

void core_set_state(core_system_t *system, core_state_t state)
{
   /* It cannot be controlled until the CPU thread is operational */
   if (!core_is_running(system))
      return;
   /* core_get_state tells paused at once, before anything has stopped, the CPU included */
   cpu_set_stepping(core_system_cpu(system), state == CORE_STATE_PAUSED);
   if (state == CORE_STATE_PAUSED)
      reset_rumble();
}

bool core_is_cpu_thread(void)
{
   return s_is_cpu_thread != 0;
}

void core_declare_cpu_thread(bool is_cpu_thread)
{
   s_is_cpu_thread = is_cpu_thread;
}

void core_run_on_cpu_thread(core_system_t *system, void (*run)(void *context), void *context)
{
   cpu_manager_t *const cpu = core_system_cpu(system);
   retro_atomic_int_t done;
   cpu_job_t job;

   /* With no CPU thread, nothing runs it but the caller. */
   if (core_is_cpu_thread() || !core_is_running(system))
   {
      run(context);
      return;
   }
   retro_atomic_int_init(&done, 0);
   job.link.next = NULL;
   job.run       = run;
   job.context   = context;
   job.done      = &done;
   cpu_add_job(cpu, &job);
   cpu_wait_for_job(cpu, &done);
}

/* ---- The end of a run */

static void sync_sd_card_back(void)
{
   if (!common_fatfs_sync_sd_image_to_folder())
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to sync SD card with folder. All changes made this session will be "
            "discarded on next boot if you do not manually re-issue a resync in Config > "
            "Wii > SD Card Settings > %s!",
            COMMON_SD_UNPACK_TEXT);
}

static void core_take_down(core_system_t *system)
{
   if (s_stages.gpu_loop)
   {
      core_log("Telling the video loop to exit");
      fifo_exit_gpu_loop(core_system_fifo(system));
   }
   if (s_stages.hw)
   {
      core_log("Shutting down the hardware");
      hw_shutdown(system);
   }
   if (s_stages.config)
   {
      /* only after all of the hardware has shut down, not while it is still running */
      boot_manager_restore_config();
      patch_engine_shutdown();
      hle_clear();
      network_capture_close();
   }
   if (s_stages.sd_sync && config_get_bool(&MAIN_ALLOW_SD_WRITES))
      sync_sd_card_back();
   if (s_stages.state)
      core_log("---- Shutdown complete ----");
   /* last, as the frontend's thread can start the next game from here on */
   if (s_stages.state)
   {
      memset(&s_stages, 0, sizeof(s_stages));
      retro_atomic_store_release_int(&s_state, CORE_STATE_UNINITIALIZED);
   }
}

void core_stop(core_system_t *system)
{
   int state;
   do
   {
      state = retro_atomic_load_acquire_int(&s_state);
      if (state == CORE_STATE_STOPPING || state == CORE_STATE_UNINITIALIZED)
         return;
   } while (!retro_atomic_cas_int(&s_state, state, CORE_STATE_STOPPING));

   core_log("---- Shutting down ----");
   fifo_emulator_state(core_system_fifo(system), false);
   cpu_stop(core_system_cpu(system));
}

static void eject_fifo_core(core_system_t *system)
{
   ppc_inject_external_cpu_core(core_system_ppc(system), NULL);
   fifop_close(core_system_fifo_player(system));
   s_has_fifo_core = false;
}

void core_shutdown(core_system_t *system)
{
   if (s_emu_thread)
   {
      common_join_thread(&s_emu_thread);
      return;
   }
   if (s_has_fifo_core)
      eject_fifo_core(system);
   core_take_down(system);
   if (s_boot)
   {
      /* nothing took it */
      core_free_boot();
      retro_atomic_store_release_int(&s_state, CORE_STATE_UNINITIALIZED);
   }
}

void core_release_fault_handler(void)
{
   if (emm_is_exception_handler_supported())
      emm_uninstall_exception_handler();
}

void core_free_boot(void)
{
   boot_parameters_free(s_boot);
   s_boot = NULL;
}

/* ---- The emulation */

/* The CPU starts stepping, and waits for this before it runs anything. */
static void set_first_state(core_system_t *system)
{
   /* unless it is to stop already */
   retro_atomic_cas_int(&s_state, CORE_STATE_STARTING, CORE_STATE_RUNNING);
   core_set_state(system, g_core_config.boot_to_pause ? CORE_STATE_PAUSED : CORE_STATE_RUNNING);
}

/* The game, in dual core until it ends */
static void run_cpu(core_system_t *system)
{
   const bool is_dual_core = core_system_is_dual_core(system);
   const bool has_handler  = emm_is_exception_handler_supported();
   common_set_current_thread_name(is_dual_core ? "CPU thread" : "CPU-GPU thread");

   /* The JIT needs to be able to intercept faults, for fastmem. */
   if (has_handler)
      emm_install_exception_handler();
   set_first_state(system);
   if (!is_dual_core)
      return;
   cpu_run(core_system_cpu(system));
   if (has_handler)
      emm_uninstall_exception_handler();
}

/* The same for a FIFO log; false for one that has nothing to play */
static bool run_fifo_player(core_system_t *system)
{
   fifo_player_t *const player = core_system_fifo_player(system);
   cpu_core_t *const core      = fifop_cpu_core(player);
   const bool is_dual_core     = core_system_is_dual_core(system);
   common_set_current_thread_name(is_dual_core ? "FIFO player thread" : "FIFO-GPU thread");

   if (!core)
   {
      core_alert("FIFO file doesn't contain any frame, cannot playback.");
      fifop_close(player);
      return false;
   }
   ppc_inject_external_cpu_core(core_system_ppc(system), core);
   s_has_fifo_core = true;
   set_first_state(system);
   if (is_dual_core)
   {
      cpu_run(core_system_cpu(system));
      eject_fifo_core(system);
   }
   return true;
}

/* Brings up the settings, the hardware and the game, noting in s_stages what core_take_down is to
 * do. Takes boot. */
static bool core_boot(core_system_t *system, boot_parameters_t *boot)
{
   const bool is_wii       = core_system_is_wii();
   const bool is_dual_core = core_system_is_dual_core(system);
   power_pc_t *const ppc   = core_system_ppc(system);

   /* If settings have changed since the previous run, notify callbacks. */
   cpu_config_check_for_changes();
   pad_load_config();
   pad_load_gba_config();
   keyboard_load_config();
   /* a Wiimote's are loaded in core_on_es_title_changed */

   s_stages.sd_sync =
         is_wii && config_get_bool(&MAIN_WII_SD_CARD) &&
         config_get_bool(&MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC) &&
         common_fatfs_sync_sd_folder_to_image(config_get_u64(&MAIN_WII_SD_CARD_FILESIZE));

   if (!hw_init(system, NULL))
   {
      core_alert("There is no memory for the console's");
      boot_parameters_free(boot);
      return false;
   }
   s_stages.hw = true;

   /* In dual core the frontend runs the GPU loop on its own thread; all that is left to do here is
    * to have it stop at the end. */
   async_requests_set_passthrough(!is_dual_core);
   s_stages.gpu_loop = is_dual_core;

   config_set_bool(config_base_or_current(&MAIN_DSP_THREAD.at), &MAIN_DSP_THREAD,
         cpu_info.num_cores > (cpu_info.HTT ? 4 : 2));
   if (!dsp_emu_initialize(core_system_dsp(system)->dsp_emulator, is_wii,
             config_get_bool(&MAIN_DSP_THREAD)))
   {
      core_alert("Failed to initialize DSP emulation!");
      boot_parameters_free(boot);
      return false;
   }

   /* The CPU, the FIFO and the audio are known to be paused, and the interpreter boots */
   cpu_break(core_system_cpu(system));
   ppc_set_mode(ppc, PPC_CORE_MODE_INTERPRETER);
   if (!boot_up(system, boot))
      return false;

   /* The Wii's file system is filled after the boot, with the right title: save copying requires
    * title directories to exist. */
   if (core_system_is_wii())
      wii_root_fill(core_system_ios(system)->nand);

   /* From here on the timing syncs the GPU, and can block */
   fifo_prepare(core_system_fifo(system));
   if (config_get_int(&MAIN_CPU_CORE) != CPU_CORE_INTERPRETER)
      ppc_set_mode(ppc, PPC_CORE_MODE_JIT);
   return true;
}

/* In dual core the thread's, all of the game; in single core until it has booted */
static void core_emulate(core_system_t *system, boot_parameters_t *boot)
{
   const bool is_fifo_log = boot->kind == BOOT_DFF; /* boot is gone after core_boot */
   bool has_booted;

   common_set_current_thread_name("Emuthread - Starting");
   core_declare_cpu_thread(true);
   s_frame_step    = false;
   s_stages.state  = true;
   s_stages.config = true;

   has_booted = core_boot(system, boot);
   if (has_booted && is_fifo_log)
      has_booted = run_fifo_player(system);
   else if (has_booted)
      run_cpu(system);
   if (!has_booted || core_system_is_dual_core(system))
      core_take_down(system);
}

static void core_thread(void *context)
{
   boot_parameters_t *const boot = s_boot;
   s_boot                        = NULL;
   core_emulate((core_system_t*)context, boot);
}

bool core_init(boot_parameters_t *boot)
{
   core_system_t *const system = core_system_instance();
   if (s_emu_thread)
   {
      if (!core_is_uninitialized(system))
      {
         core_alert("Emu Thread already running");
         boot_parameters_free(boot);
         return false;
      }
      /* It was stopped, synchronize with it. */
      common_join_thread(&s_emu_thread);
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "Starting core = %s mode, %s core", core_system_is_wii() ? "Wii" : "GameCube",
         core_system_is_dual_core(system) ? "dual" : "single");
   core_free_boot();
   s_boot = boot;
   retro_atomic_store_release_int(&s_state, CORE_STATE_STARTING);
   return true;
}

bool core_start(core_system_t *system)
{
   if (!core_system_is_dual_core(system))
   {
      core_thread(system);
      return true;
   }
   if (!s_frame_gate_ready)
      s_frame_gate_ready = retro_eventcount_init(&s_frame_gate);
   retro_atomic_store_release_int(&s_fields_granted, 1);
   retro_atomic_store_release_int(&s_fields_ended, 0);
   s_frame_gate_owed = false;

   s_emu_thread = sthread_create_with_stack_size(core_thread, system, CPU_THREAD_STACK_SIZE);
   if (s_emu_thread)
      return true;
   core_free_boot();
   retro_atomic_store_release_int(&s_state, CORE_STATE_UNINITIALIZED);
   return false;
}

/* ---- The title */

static bool has_wiimotes(void)
{
   return core_system_is_wii() && !config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED);
}

static void reload_textures(void)
{
   pad_generate_dynamic_input_textures();
   keyboard_generate_dynamic_input_textures();
   if (has_wiimotes())
      wiimotes_generate_textures();
   hires_textures_update();
}

void core_on_title_directly_booted(core_system_t *system)
{
   const int state = retro_atomic_load_acquire_int(&s_state);
   if (state != CORE_STATE_RUNNING && state != CORE_STATE_STARTING)
      return;
   ppc_symbols_load_map_on_boot(core_system_ppc_symbols(system));
   hle_reload(system);
   patch_engine_reload(system);
   wc24_patches_reload();
   /* a Wii's come with the ES title change */
   if (!core_system_is_wii())
      reload_textures();
}

void core_on_es_title_changed(core_system_t *system)
{
   (void)system;
   pad_load_config();
   keyboard_load_config();
   if (has_wiimotes())
      wiimotes_load_config();
   reload_textures();
}

/* ---- The fields */

static bool is_field_granted(void)
{
   return retro_atomic_load_acquire_int(&s_fields_granted) -
                retro_atomic_load_acquire_int(&s_fields_ended) >
          0;
}

bool core_is_field_in_flight(void)
{
   return is_field_granted();
}

/* The frontend's thread, retro_run: the next field, unless one is still running (a wedge left it
 * to this run); a CPU thread something paused is let go again. */
void core_run_field(core_system_t *system)
{
   if (!is_field_granted())
   {
      retro_atomic_fetch_add_int(&s_fields_granted, 1);
      core_frame_gate_kick();
   }
   if (core_get_state(system) == CORE_STATE_PAUSED)
      core_set_state(system, CORE_STATE_RUNNING);
}

static bool is_gate_left(cpu_manager_t *cpu, bool leave_for_jobs)
{
   return cpu_state(cpu) != CPU_STATE_RUNNING || (leave_for_jobs && cpu_has_pending_jobs(cpu));
}

/* The CPU thread, at a field's end or resumed with a field owed: parks
 * until the next field is granted or the thread is asked to stop. Resumed,
 * outside the run loop, it also leaves for a job queued for it: a pause
 * that comes and goes before the parked thread wakes leaves a running
 * state behind and a job only this thread can run. */
void core_frame_gate_wait(core_system_t *system, bool leave_for_jobs)
{
   cpu_manager_t *const cpu = core_system_cpu(system);
   if (!s_frame_gate_ready)
      return;
   for (;;)
   {
      int key;
      if (is_field_granted())
      {
         s_frame_gate_owed = false;
         return;
      }
      if (is_gate_left(cpu, leave_for_jobs))
      {
         s_frame_gate_owed = true;
         return;
      }
      key = retro_eventcount_prepare_wait(&s_frame_gate);
      if (is_field_granted() || is_gate_left(cpu, leave_for_jobs))
         retro_eventcount_cancel_wait(&s_frame_gate);
      else
         retro_eventcount_commit_wait(&s_frame_gate, key);
   }
}

bool core_frame_gate_owed(void)
{
   return s_frame_gate_owed;
}

void core_frame_gate_kick(void)
{
   if (s_frame_gate_ready)
      retro_eventcount_notify(&s_frame_gate);
}

void core_step_frame(core_system_t *system)
{
   s_frame_step = true;
   core_set_state(system, CORE_STATE_RUNNING);
}

/* The field's audio ends here: its length is the emulated time since the last field at the
 * output rate, the remainder carried so no sample is gained or lost over time. */
static void seal_field_audio(core_system_t *system)
{
   const u64 last_ticks = s_audio_last_ticks;
   const u64 ticks      = ct_ticks(core_system_timing(system));
   const u64 per_second = st_ticks_per_second(core_system_timers(system));
   const u64 divisor    = field_audio_output_divisor();
   u64 scaled, denominator, frames;

   s_audio_last_ticks = ticks;
   if (ticks < last_ticks || !per_second || !divisor)
   {
      /* A loaded state or a new boot: the time since the last field means nothing. */
      s_audio_remainder = 0;
      field_audio_seal(0);
      return;
   }
   scaled            = (ticks - last_ticks) * FIELD_AUDIO_RATE_DIVIDEND + s_audio_remainder;
   denominator       = per_second * divisor;
   frames            = scaled / denominator;
   s_audio_remainder = scaled % denominator;
   field_audio_seal(frames > FIELD_AUDIO_MAX_FRAMES ? FIELD_AUDIO_MAX_FRAMES : (unsigned)frames);
}

void core_on_new_field(core_system_t *system)
{
   cpu_manager_t *const cpu = core_system_cpu(system);
   if (s_frame_step)
   {
      s_frame_step = false;
      cpu_break(cpu);
   }

   /* Sealed before the GPU loop is let go, so the retro_run this field ends finds it. */
   seal_field_audio(system);

   if (core_system_is_dual_core(system))
   {
      /* fields before the CPU thread reaches its run loop are boot work
       * (the FIFO player clearing the EFB), not the frontend's frames */
      const bool gated = cpu_run_state_reached(cpu);
      /* Counted ended before the GPU loop is let go: the frontend's thread
       * learns of the field from the GPU loop, and the next retro_run must
       * find it ended, or it grants nothing and waits for a field the CPU
       * thread, parked at the gate, never runs. */
      if (gated)
         retro_atomic_fetch_add_int(&s_fields_ended, 1);
      fifo_stop_gpu_loop(core_system_fifo(system));
      if (gated)
         core_frame_gate_wait(system, false);
   }
}

void core_update_input_gate(bool require_focus, bool require_full_focus)
{
   /* If the user accepts background input, controls pass even if an on screen interface is on, and
    * full focus is not asked for either */
   const bool passes =
         !require_focus ||
         ((host_renderer_has_focus() || host_tas_input_has_focus()) &&
               !host_ui_blocks_controller_state() &&
               (!require_full_focus || host_renderer_has_full_focus()));
   control_ref_set_input_gate(passes);
}

bool core_has_fake_video_mode(core_system_t *system)
{
   return fifop_is_running_with_fake_vi_updates(core_system_fifo_player(system));
}

void core_display_message(const char *format, ...)
{
   char message[1024];
   va_list args;
   va_start(args, format);
   vsnprintf(message, sizeof(message), format, args);
   va_end(args);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__, "%s", message);
}
