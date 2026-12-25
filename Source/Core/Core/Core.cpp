// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Core.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#include <variant>

#include <cstdarg>
#include <cstdio>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "AudioCommon/FieldAudio.h"

#include "Common/Assert.h"
#include "Common/CPUDetect.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Event.h"
#include "Common/FatFsUtil.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"
#include "Common/TimeUtil.h"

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
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/HW.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteReal/WiimoteRealC.h"
#include "Core/Host.h"
#include "Core/IOS/IosKernel.h"
#include "Core/MemTools.h"
#include "Core/NetworkCapture.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/State.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "Core/Wc24Patches.h"
#include "Core/WiiRoot.h"

#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/GCAdapter.h"

#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/HiresTextures.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoEvents.h"

namespace Core
{

/* What EmuThread brought up, taken down again in reverse (EmuThreadTeardown): when EmuThread
 * returns on its own thread, or when the boot fails; in single core, where it returns once the
 * game has booted, by Shutdown. */
struct EmuThreadStages
{
  Core::System* system;
  bool state;     // the state goes back to Uninitialized
  bool sd_sync;   // the Wii SD card image is synced back to its folder
  bool config;    // the settings are as before the game
  bool hw;        // the hardware is shut down
  bool gpu_loop;  // dual core: the GPU loop is told to stop
};
static EmuThreadStages s_emu_thread_stages; /* single core, until Shutdown */
boot_parameters_t* g_boot_params;
// Declarations and definitions
sthread_t* s_emu_thread = nullptr;

static bool s_frame_step = false;

// The value Paused is never stored in this variable. The core is considered to be in
// the Paused state if this variable is Running and the CPU reports that it's stepping.
static retro_atomic_int_t s_state; /* a State; 0 is Uninitialized */

static State LoadState(void)
{
  return static_cast<State>(retro_atomic_load_acquire_int(&s_state));
}

static void StoreState(State state)
{
  retro_atomic_store_release_int(&s_state, static_cast<int>(state));
}

/* Starting becomes Running, unless another thread already set Stopping. */
static void StartingToRunning(void)
{
  retro_atomic_cas_int(&s_state, static_cast<int>(State::Starting),
                       static_cast<int>(State::Running));
}

static thread_local bool tls_is_cpu_thread = false;
static thread_local bool tls_is_gpu_thread = false;

// Display messages and return values

// Formatted stop message
std::string StopMessage(bool main_thread, std::string_view message)
{
  char text[256];
  snprintf(text, sizeof(text), "Stop [%s %d]\t%.*s", main_thread ? "Main Thread" : "Video Thread",
           common_current_thread_id(), static_cast<int>(message.size()), message.data());
  return text;
}

bool IsRunning(Core::System& system)
{
  return LoadState() == State::Running;
}

bool IsRunningOrStarting(Core::System& system)
{
  const State state = LoadState();
  return state == State::Running || state == State::Starting;
}

bool IsUninitialized(Core::System& system)
{
  return LoadState() == State::Uninitialized;
}

static void ResetRumble()
{
  gc_adapter_reset_rumble();
  if (!pad_is_initialized())
    return;
  for (int i = 0; i < 4; ++i)
    pad_reset_rumble(i);
}

// Called from GUI thread
void Stop(Core::System& system)  // - Hammertime!
{
  State state;
  do
  {
    state = LoadState();
    if (state == State::Stopping || state == State::Uninitialized)
      return;
  } while (
      !retro_atomic_cas_int(&s_state, static_cast<int>(state), static_cast<int>(State::Stopping)));

  fifo_emulator_state(&system.GetFifo(), false);

  INFO_LOG(CONSOLE, "Stop [Main Thread]\t\t---- Shutting down ----");

  // Stop the CPU
  INFO_LOG(CONSOLE, "%s", StopMessage(true, "Stop CPU").c_str());
  cpu_stop(&system.GetCPU());
}

void DeclareAsCPUThread()
{
  tls_is_cpu_thread = true;
}

void UndeclareAsCPUThread()
{
  tls_is_cpu_thread = false;
}

void DeclareAsGPUThread()
{
  tls_is_gpu_thread = true;
}

void UndeclareAsGPUThread()
{
  tls_is_gpu_thread = false;
}

// For the CPU Thread only.
static void CPUSetInitialExecutionState(Core::System& system)
{
  // The CPU starts in stepping state, and will wait until a new state is set before executing.
  const bool paused = g_core_config.boot_to_pause;
  SetState(system, paused ? State::Paused : State::Running, true, true);
}

// Create the CPU thread, which is a CPU + Video thread in Single Core mode.
static void CpuThread(Core::System& system)
{
  if (system.IsDualCoreMode())
    common_set_current_thread_name("CPU thread");
  else
    common_set_current_thread_name("CPU-GPU thread");

  // Clear performance data collected from previous threads.

  // The JIT need to be able to intercept faults, for fastmem.
  const bool exception_handler = EMM::IsExceptionHandlerSupported();
  if (exception_handler)
    EMM::InstallExceptionHandler();

  StartingToRunning();

  CPUSetInitialExecutionState(system);

  // dont enter the blocking loop if in single core mode
  if (!system.IsDualCoreMode())
    return;
  // Enter CPU run loop. When we leave it - we are done.
  cpu_run(&system.GetCPU());

  if (exception_handler)
    EMM::UninstallExceptionHandler();
}

/* In single core, the FIFO player's CPU core stays injected after the
 * thread function returns: RunSingleFrame runs it a field at a time, and
 * it is taken out at unload, before the hardware it drives is shut down. */
static cpu_core_t* s_fifo_cpu_core;

static void DetachFifoCPUCore()
{
  Core::System& system = Core::System::GetInstance();

  ppc_inject_external_cpu_core(system.GetPowerPC(), nullptr);
  s_fifo_cpu_core = nullptr;
  fifop_close(system.GetFifoPlayer());
}

static void FifoPlayerThread(Core::System& system)
{
  if (system.IsDualCoreMode())
    common_set_current_thread_name("FIFO player thread");
  else
    common_set_current_thread_name("FIFO-GPU thread");

  // Enter CPU run loop. When we leave it - we are done.
  if (cpu_core_t* const cpu_core = fifop_cpu_core(system.GetFifoPlayer()))
  {
    ppc_inject_external_cpu_core(system.GetPowerPC(), cpu_core);

    StartingToRunning();

    CPUSetInitialExecutionState(system);

    // dont enter the blocking loop if in single core mode
    if (!system.IsDualCoreMode())
    {
      s_fifo_cpu_core = cpu_core;
      return;
    }

    cpu_run(&system.GetCPU());

    ppc_inject_external_cpu_core(system.GetPowerPC(), nullptr);
    fifop_close(system.GetFifoPlayer());
  }
  else
  {
    PanicAlert("FIFO file doesn't contain any frame, cannot playback.");
    fifop_close(system.GetFifoPlayer());
    return;
  }
}

// Readies the video side for the CPU thread: true when the GPU loop is to be stopped at the end.
static bool InitializeVideoThreads(Core::System& system)
{
  if (system.IsDualCoreMode())
  {
    // The frontend runs the GPU loop on its own thread; all that is left here is to make sure
    // that loop is told to stop.
    async_requests_set_passthrough(false);
    return true;
  }

  DeclareAsGPUThread();
  async_requests_set_passthrough(true);
  return false;
}

static void EmuThreadTeardown(EmuThreadStages* stages)
{
  core_system_t* const system = stages->system;
  if (stages->gpu_loop)
  {
    INFO_LOG(CONSOLE, "%s", StopMessage(true, "Wait for Video Loop to exit ...").c_str());
    fifo_exit_gpu_loop(&system->GetFifo());
    INFO_LOG(CONSOLE, "%s", StopMessage(true, "GPU thread stopped.").c_str());
  }
  if (stages->hw)
  {
    INFO_LOG(CONSOLE, "%s", StopMessage(false, "Shutting down HW").c_str());
    hw_shutdown(system);
    INFO_LOG(CONSOLE, "%s", StopMessage(false, "HW shutdown").c_str());
  }
  if (stages->config)
  {
    // The config must be restored only after the whole HW has shut down,
    // not when it is still running.
    boot_manager_restore_config();

    PatchEngine::Shutdown();
    HLE::Clear();
    network_capture_close();
  }
  if (stages->sd_sync && config_get_bool(&MAIN_ALLOW_SD_WRITES))
  {
    const bool sync_ok = common_fatfs_sync_sd_image_to_folder();
    if (!sync_ok)
    {
      PanicAlert("Failed to sync SD card with folder. All changes made this session will be "
                 "discarded on next boot if you do not manually re-issue a resync in Config > "
                 "Wii > SD Card Settings > %s!",
                 COMMON_SD_UNPACK_TEXT);
    }
  }
  if (stages->state)
  {
    StoreState(State::Uninitialized);

    INFO_LOG(CONSOLE, "Stop\t\t---- Shutdown complete ----");
  }
  *stages = EmuThreadStages{};
}

namespace
{
// Holds what the guest's unreturned calls can leave in a timing slice (JitBase.cpp)
constexpr size_t CPU_THREAD_STACK_SIZE = 8 * 1024 * 1024;

struct EmuThreadArgs
{
  Core::System* system;
  boot_parameters_t* boot;  // handed to the thread
};

void EmuThreadEntry(void* data)
{
  const EmuThreadArgs args = *static_cast<EmuThreadArgs*>(data);
  delete static_cast<EmuThreadArgs*>(data);
  EmuThread(*args.system, args.boot);
}
}  // namespace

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

static bool FieldGranted()
{
  return retro_atomic_load_acquire_int(&s_fields_granted) -
             retro_atomic_load_acquire_int(&s_fields_ended) >
         0;
}

bool StartEmuThread(Core::System& system, boot_parameters_t* boot)
{
  if (!s_frame_gate_ready)
    s_frame_gate_ready = retro_eventcount_init(&s_frame_gate);
  retro_atomic_store_release_int(&s_fields_granted, 1);
  retro_atomic_store_release_int(&s_fields_ended, 0);
  s_frame_gate_owed = false;

  EmuThreadArgs* const args = new EmuThreadArgs{&system, boot};
  s_emu_thread = sthread_create_with_stack_size(EmuThreadEntry, args, CPU_THREAD_STACK_SIZE);
  if (s_emu_thread)
    return true;
  delete args;
  boot_parameters_free(boot);
  return false;
}

// Initialize and create emulation thread
// Call browser: Init():s_emu_thread().
void EmuThread(Core::System& system, boot_parameters_t* boot)
{
  // taken down on every return but the one single core leaves to Shutdown
  struct Stages
  {
    EmuThreadStages stages{};
    ~Stages() { EmuThreadTeardown(&stages); }
  } emu;
  emu.stages.system = &system;
  emu.stages.state = true;
  emu.stages.config = true;

  common_set_current_thread_name("Emuthread - Starting");

  // This will become the CPU thread.
  DeclareAsCPUThread();

  s_frame_step = false;

  // If settings have changed since the previous run, notify callbacks.
  cpu_config_check_for_changes();

  ASSERT(ciface_is_init());

  pad_load_config();
  pad_load_gba_config();
  keyboard_load_config();

  bool sync_sd_folder = system.IsWii() && config_get_bool(&MAIN_WII_SD_CARD) &&
                        config_get_bool(&MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC);
  if (sync_sd_folder)
  {
    sync_sd_folder =
        common_fatfs_sync_sd_folder_to_image(config_get_u64(&MAIN_WII_SD_CARD_FILESIZE));
  }

  emu.stages.sd_sync = sync_sd_folder;

  // Wiimote input config is loaded in OnESTitleChanged

  if (!hw_init(&system, nullptr))
  {
    PanicAlert("There is no memory for the console's");
    boot_parameters_free(boot);
    return;
  }
  emu.stages.hw = true;

  // In dual-core mode the GPU loop is stopped at the end (which does the backend shutdown).
  emu.stages.gpu_loop = InitializeVideoThreads(system);

  if (cpu_info.HTT)
    config_set_bool(config_base_or_current(&MAIN_DSP_THREAD.at), &MAIN_DSP_THREAD,
                    cpu_info.num_cores > 4);
  else
    config_set_bool(config_base_or_current(&MAIN_DSP_THREAD.at), &MAIN_DSP_THREAD,
                    cpu_info.num_cores > 2);

  if (!dsp_emu_initialize(system.GetDSP().dsp_emulator, system.IsWii(),
                          config_get_bool(&MAIN_DSP_THREAD)))
  {
    PanicAlert("Failed to initialize DSP emulation!");
    boot_parameters_free(boot);
    return;
  }

  // Set execution state to known values (CPU/FIFO/Audio Paused)
  cpu_break(&system.GetCPU());

  // Load GCM/DOL/ELF whatever ... we boot with the interpreter core
  ppc_set_mode(system.GetPowerPC(), PowerPC::CoreMode::Interpreter);

  // Determine the CPU thread function
  const auto cpu_thread_func = boot->kind == BOOT_DFF ? FifoPlayerThread : CpuThread;

  {
    ASSERT(core_is_cpu_thread());
    if (!boot_up(system, boot))
      return;
  }

  // Initialise Wii filesystem contents.
  // This is done here after Boot and not in BootManager to ensure that we operate
  // with the correct title context since save copying requires title directories to exist.
  if (system.IsWii())
    wii_root_fill(system.GetIOS()->nand);

  // This adds the SyncGPU handler to CoreTiming, so now CoreTiming::Advance might block.
  fifo_prepare(&system.GetFifo());

  // Setup our core
  if (config_get_int(&MAIN_CPU_CORE) != CPU_CORE_INTERPRETER)
  {
    ppc_set_mode(system.GetPowerPC(), PowerPC::CoreMode::JIT);
  }
  else
  {
    ppc_set_mode(system.GetPowerPC(), PowerPC::CoreMode::Interpreter);
  }

  // Single core returns here once the game has booted: Shutdown takes it all down.
  if (!s_emu_thread)
  {
    s_emu_thread_stages = emu.stages;
    emu.stages = EmuThreadStages{};
  }

  // Become the CPU thread.
  cpu_thread_func(system);
}

// Set or get the running state

void SetState(Core::System& system, State state, bool report_state_change,
              bool override_achievement_restrictions)
{
  {
    // State cannot be controlled until the CPU Thread is operational
    if (LoadState() != State::Running)
      return;

    switch (state)
    {
    case State::Paused:
      // NOTE: GetState() will return State::Paused immediately, even before anything has
      //   stopped (including the CPU).
      cpu_set_stepping(&system.GetCPU(), true);  // Break
      wiimote_real_pause();
      ResetRumble();
      break;
    case State::Running:
    {
      cpu_set_stepping(&system.GetCPU(), false);
      /* a frame step runs for one frame only: nothing for the remotes to
       * resume, and nothing posted to their manager every frame */
      if (report_state_change)
        wiimote_real_resume();
      break;
    }
    default:
      PanicAlert("Invalid state");
      break;
    }
  }
}

State GetState(Core::System& system)
{
  const State state = LoadState();
  if (state == State::Running && cpu_is_stepping(&system.GetCPU()))
    return State::Paused;
  else
    return state;
}

void RunOnCPUThread(Core::System& system, void (*run)(void* context), void* context)
{
  retro_atomic_int_t done;
  cpu_job_t job;

  // With no CPU thread, nothing runs it but the caller.
  if (core_is_cpu_thread() || !IsRunning(system))
  {
    run(context);
    return;
  }

  retro_atomic_int_init(&done, 0);
  job.link.next = nullptr;
  job.run = run;
  job.context = context;
  job.done = &done;
  cpu_add_job(&system.GetCPU(), &job);
  cpu_wait_for_job(&system.GetCPU(), &done);
}

// --- Callbacks for backends / engine ---

// Called from VideoInterface::Update (CPU thread) at emulated field boundaries
/* The field's audio ends here: its length is the emulated time since the last field at the
 * output rate, the remainder carried so no sample is gained or lost over time. CPU thread. */
static void SealFieldAudio(Core::System& system)
{
  static u64 s_last_ticks = 0;
  static u64 s_remainder = 0;
  const u64 ticks = ct_ticks(&system.GetCoreTiming());
  const u64 per_second = st_ticks_per_second(&system.GetSystemTimers());
  const u64 divisor = field_audio_output_divisor();
  u64 scaled, denominator, frames;

  if (ticks < s_last_ticks || per_second == 0 || divisor == 0)
  {
    /* A loaded state or a new boot: the time since the last field means nothing. */
    s_last_ticks = ticks;
    s_remainder = 0;
    field_audio_seal(0);
    return;
  }
  scaled = (ticks - s_last_ticks) * FIELD_AUDIO_RATE_DIVIDEND + s_remainder;
  denominator = per_second * divisor;
  frames = scaled / denominator;
  s_remainder = scaled % denominator;
  s_last_ticks = ticks;
  if (frames > FIELD_AUDIO_MAX_FRAMES)
    frames = FIELD_AUDIO_MAX_FRAMES;
  field_audio_seal((unsigned)frames);
}

void Shutdown(Core::System& system)
{
  // During shutdown DXGI expects us to handle some messages on the UI thread.
  // Therefore we can't immediately block and wait for the emu thread to shut
  // down, so we join the emu thread as late as possible when the UI has already
  // shut down.
  // For more info read "DirectX Graphics Infrastructure (DXGI): Best Practices"
  // on MSDN.
  common_join_thread(&s_emu_thread);
  if (s_fifo_cpu_core)
    DetachFifoCPUCore();
  if (s_emu_thread_stages.system)
    EmuThreadTeardown(&s_emu_thread_stages);
}

bool IsFieldInFlight()
{
  return FieldGranted();
}

// The frontend's thread, retro_run: the next field, unless one is still running (a wedge left
// it to this run); a CPU thread something paused is let go again.
void RunField(Core::System& system)
{
  if (!FieldGranted())
  {
    retro_atomic_fetch_add_int(&s_fields_granted, 1);
    core_frame_gate_kick();
  }
  if (GetState(system) == State::Paused)
    SetState(system, State::Running, false);
}

void SingleCorePostRunShutdown()
{
  if (EMM::IsExceptionHandlerSupported())
    EMM::UninstallExceptionHandler();
}

static void ReloadTextures(Core::System& system)
{
  pad_generate_dynamic_input_textures();
  keyboard_generate_dynamic_input_textures();
  if (system.IsWii() && !config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    wiimotes_generate_textures();

  HiresTexture::Update();
}

void OnTitleDirectlyBooted(Core::System& system)
{
  if (!IsRunningOrStarting(system))
    return;

  ppc_symbols_load_map_on_boot(&system.GetPPCSymbolDB());
  HLE::Reload(system);
  PatchEngine::Reload(system);
  wc24_patches_reload();

  // Note: Wii is handled by ES title change
  if (!system.IsWii())
    ReloadTextures(system);
}

void OnESTitleChanged(Core::System& system)
{
  pad_load_config();
  keyboard_load_config();
  if (system.IsWii() && !config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    wiimotes_load_config();

  ReloadTextures(system);
}

}  // namespace Core

bool core_is_cpu_thread(void)
{
  return Core::tls_is_cpu_thread;
}

/* The frontend's thread, from boot_manager_start; retro_run starts the emulation thread */
bool core_init(boot_parameters_t* boot)
{
  auto& system = Core::System::GetInstance();
  if (Core::s_emu_thread)
  {
    if (!Core::IsUninitialized(system))
    {
      PanicAlert("Emu Thread already running");
      boot_parameters_free(boot);
      return false;
    }

    // The Emu Thread was stopped, synchronize with it.
    common_join_thread(&Core::s_emu_thread);
  }

  INFO_LOG(BOOT, "Starting core = %s mode", system.IsWii() ? "Wii" : "GameCube");
  INFO_LOG(BOOT, "CPU Thread separate = %s", system.IsDualCoreMode() ? "Yes" : "No");

  Core::StoreState(Core::State::Starting);

  boot_parameters_free(Core::g_boot_params);
  Core::g_boot_params = boot;

  return true;
}

bool core_is_running(core_system_t* system)
{
  return Core::IsRunning(*system);
}

bool core_is_uninitialized(core_system_t* system)
{
  return Core::IsUninitialized(*system);
}

void core_on_title_directly_booted(core_system_t* system)
{
  Core::OnTitleDirectlyBooted(*system);
}

void core_on_es_title_changed(core_system_t* system)
{
  Core::OnESTitleChanged(*system);
}

/* The CPU thread, at a field's end or resumed with a field owed: parks
 * until the next field is granted or the thread is asked to stop. Resumed,
 * outside the run loop, it also leaves for a job queued for it: a pause
 * that comes and goes before the parked thread wakes leaves a running
 * state behind and a job only this thread can run. */
void core_frame_gate_wait(core_system_t* system, bool leave_for_jobs)
{
  cpu_manager_t* const cpu = &system->GetCPU();
  if (!Core::s_frame_gate_ready)
    return;
  for (;;)
  {
    int key;
    if (Core::FieldGranted())
    {
      Core::s_frame_gate_owed = false;
      return;
    }
    if (cpu_state(cpu) != CPU_STATE_RUNNING || (leave_for_jobs && cpu_has_pending_jobs(cpu)))
    {
      Core::s_frame_gate_owed = true;
      return;
    }
    key = retro_eventcount_prepare_wait(&Core::s_frame_gate);
    if (Core::FieldGranted() || cpu_state(cpu) != CPU_STATE_RUNNING ||
        (leave_for_jobs && cpu_has_pending_jobs(cpu)))
    {
      retro_eventcount_cancel_wait(&Core::s_frame_gate);
      continue;
    }
    retro_eventcount_commit_wait(&Core::s_frame_gate, key);
  }
}

bool core_frame_gate_owed(void)
{
  return Core::s_frame_gate_owed;
}

void core_frame_gate_kick(void)
{
  if (Core::s_frame_gate_ready)
    retro_eventcount_notify(&Core::s_frame_gate);
}

void core_step_frame(core_system_t* system)
{
  Core::s_frame_step = true;
  Core::SetState(*system, Core::State::Running, false, true);
}

void core_on_new_field(core_system_t* system)
{
  if (Core::s_frame_step)
  {
    Core::s_frame_step = false;
    cpu_break(&system->GetCPU());
  }

  // Sealed before the GPU loop is let go, so the retro_run this field ends finds it.
  Core::SealFieldAudio(*system);

  if (system->IsDualCoreMode())
  {
    /* fields before the CPU thread reaches its run loop are boot work
     * (the FIFO player clearing the EFB), not the frontend's frames */
    const bool gated = cpu_run_state_reached(&system->GetCPU());
    /* Counted ended before the GPU loop is let go: the frontend's thread
     * learns of the field from the GPU loop, and the next retro_run must
     * find it ended, or it grants nothing and waits for a field the CPU
     * thread, parked at the gate, never runs. */
    if (gated)
      retro_atomic_fetch_add_int(&Core::s_fields_ended, 1);
    fifo_stop_gpu_loop(&system->GetFifo());
    if (gated)
      core_frame_gate_wait(system, false);
  }
}

void core_update_input_gate(bool require_focus, bool require_full_focus)
{
  // If the user accepts background input, controls should pass even if an on screen interface is on
  const bool focus_passes =
      !require_focus || ((host_renderer_has_focus() || host_tas_input_has_focus()) &&
                         !host_ui_blocks_controller_state());
  // Ignore full focus if we don't require basic focus
  const bool full_focus_passes =
      !require_focus || !require_full_focus || (focus_passes && host_renderer_has_full_focus());
  ControlReference::SetInputGate(focus_passes && full_focus_passes);
}

bool core_has_fake_video_mode(core_system_t* system)
{
  return fifop_is_running_with_fake_vi_updates(system->GetFifoPlayer());
}

void core_display_message(const char* format, ...)
{
  // Nothing is drawn over the game: the message goes to the log.
  char message[1024];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);
  NOTICE_LOG(CORE, "%s", message);
}
