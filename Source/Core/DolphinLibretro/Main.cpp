
#include <features/features_cpu.h>
#include <libretro.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/Event.h"
#include "Common/FPURoundMode.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/GL/GLContext.h"
#include "Common/HttpService.h"
#include "Common/Logging/LogManager.h"
#include "Common/MemoryUtil.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/Thread.h"
#include "Common/scmrev.h"
#include "Core/ActionReplay.h"
#include "Core/Boot/Boot.h"
#include "Core/BootManager.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/GeckoCode.h"
#include "Core/GeckoCodeConfig.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/PatchEngine.h"
#include "Core/State.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Audio.h"
#include "DolphinLibretro/Common/Globals.h"
#include "DolphinLibretro/Common/Options.h"
#include "DolphinLibretro/Common/PatchManager.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/Log.h"
#include "DolphinLibretro/VR.h"
#include "DolphinLibretro/Video.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoBackends/OGL/OGLTexture.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/TextureConfig.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/Widescreen.h"

#ifdef PERF_TEST
static struct retro_perf_callback perf_cb;

/* make PERF_TEST=1: counters the frontend shows (RetroArch: Settings >
 * Logging > Performance Counters, then the quick menu): retro_run whole,
 * the field (dolphin_main_func: starting it and waiting for the emulation
 * threads to finish it) and handing the frame over (dolphin_end_frame). */
#define RETRO_PERFORMANCE_INIT(name)                                                               \
  static struct retro_perf_counter name = {#name};                                                 \
  if (!name.registered && perf_cb.perf_register)                                                   \
    perf_cb.perf_register(&(name))

#define RETRO_PERFORMANCE_START(name)                                                              \
  do                                                                                               \
  {                                                                                                \
    if (perf_cb.perf_start)                                                                        \
      perf_cb.perf_start(&(name));                                                                 \
  } while (0)
#define RETRO_PERFORMANCE_STOP(name)                                                               \
  do                                                                                               \
  {                                                                                                \
    if (perf_cb.perf_stop)                                                                         \
      perf_cb.perf_stop(&(name));                                                                  \
  } while (0)
#else
#define RETRO_PERFORMANCE_INIT(name)
#define RETRO_PERFORMANCE_START(name)
#define RETRO_PERFORMANCE_STOP(name)
#endif

namespace Libretro
{
static bool widescreen;
// The aspect ratio last reported to the frontend (FrameAspect)
static float frame_aspect;
// Whether the geometry last reported to the frontend was sized for VR
static bool vr_frame;
double g_core_refresh_rate{0};
// Reset per game (see retro_run): the first refresh-rate settle after boot must not
// trigger a mode-family reinit, only a real in-game 50<->60 switch should.
static bool s_refresh_rate_settled = false;
// The rate the frontend paces by: what it was last given with the AV info
static double s_frontend_fps = 0.0;
extern void reload_cheats_from_ini();

// Dolphin stretches its picture over the frame and the frontend gets the
// Aspect Ratio mode's ratio, so the picture is not scaled twice; Stretch and
// VR give 4:3 or 16:9 by whether the game runs widescreen.
static float FrameAspect()
{
  const auto aspect_mode = static_cast<aspect_mode_t>(
      Options::GetCached<int>(Options::gfx_settings::ASPECT_RATIO, ASPECT_MODE_STRETCH));
  if (aspect_mode == ASPECT_MODE_STRETCH || libretro_vr_enabled() || !g_presenter || !g_widescreen)
    return widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
  const float aspect = g_presenter->CalculateDrawAspectRatio(aspect_mode, false);
  return aspect > 0.0f ? aspect : (widescreen ? 16.0f / 9.0f : 4.0f / 3.0f);
}

static void ApplyAspectMode()
{
  if (libretro_vr_enabled())
    libretro_vr_apply_config();
  else
    config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_ASPECT_RATIO, ASPECT_MODE_STRETCH);
}

void FinishFieldInFlight()
{
  Core::System& system = Core::System::GetInstance();

  /* without the video backend, after the context is gone, there is no
   * GPU to run */
  if (!system.IsDualCoreMode() || !Core::IsRunning(system) || !g_vertex_manager)
    return;
  if (Libretro::Video::GpuThreadRunning())
  {
    /* the GPU thread finishes the field; parked then, until
     * ResumeAfterField, so this thread has the video state */
    while (Core::IsFieldInFlight() && Core::GetState(system) == Core::State::Running)
      Libretro::Video::GpuThreadWaitField(Libretro::Video::FIELD_WEDGE_US, nullptr);
    Libretro::Video::GpuThreadPark();
    return;
  }
  /* stepping is what the end of a field leaves; a field's end already
   * asked for stops the loop at once, so it is run until the CPU thread
   * has really stopped */
  while (Core::IsFieldInFlight() && Core::GetState(system) == Core::State::Running)
    fifo_run_gpu_loop(&system.GetFifo(), 0);
}

void ResumeAfterField()
{
  Libretro::Video::GpuThreadUnpark();
}
}  // namespace Libretro

extern "C" {

void retro_set_environment(retro_environment_t cb)
{
  Libretro::environ_cb = cb;
  gbp_hle_set_environment(cb);
#ifdef IPHONEOS
  common_memory_set_environment(cb);
#endif
#ifdef PERF_TEST
  cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &perf_cb);
#endif
static const struct retro_subsystem_memory_info gbp_gba_memory[] = {
  {"srm", RETRO_MEMORY_SAVE_RAM},
};
static const struct retro_subsystem_rom_info gbp_roms[] = {
  {"GBA ROM", "gba|gbc|gb|zip|7z",
    true,
    true,
    false,
    gbp_gba_memory, 1},
  {"GameCube Disc", "rvz|gcm|iso|ciso|wbfs|gcz|tgc|m3u",
    true,
    false,
    true,
    nullptr, 0},
};
static const struct retro_subsystem_info subsystems[] = {
  {
    "Game Boy Player",
    "GBP",
    gbp_roms, 2,
    Libretro::g_gbplayer_subsystem_id
  },
  {nullptr, nullptr, nullptr, 0, 0}};
cb(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void*)subsystems);

  // Declared before any game loads, so a frontend can list them without one
  Libretro::Options::SetVariables();
}

/* The video thread, before it runs what the CPU thread asked: what was drawn goes first */
static void FlushBeforeRequests(void)
{
  g_vertex_manager->Flush();
}

/* The CPU thread, after it asked something of the video thread */
static void WakeForRequest(void)
{
  fifo_run_gpu(&Core::System::GetInstance().GetFifo());
}

void retro_init(void)
{
  common_cpu_detect();
  /* the frontend thread's SIMD state is the default the GPU decodes with */
  common_fpu_init();
  async_requests_init();
  async_requests_set_hooks(FlushBeforeRequests, WakeForRequest);

  uint64_t serialization_quirks = RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE;
  Libretro::environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &serialization_quirks);

  enum retro_pixel_format xrgb888 = RETRO_PIXEL_FORMAT_XRGB8888;
  Libretro::environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &xrgb888);

  Libretro::environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION,
                       &libretro_msg_interface_version);

  http_service_init();
  Libretro::InitDiskControlInterface();
}

void retro_deinit(void)
{
  Libretro::g_emuthread_launched = false;
  parallel_for_deinit();
  http_service_deinit();
  Libretro::Options::FreePatchOptions();
  async_requests_free();
#ifdef __SWITCH__
  common_executable_memory_release();
#endif
#ifdef PERF_TEST
  if (perf_cb.perf_log)
    perf_cb.perf_log();
#endif
}

void retro_get_system_info(retro_system_info* info)
{
  // Build a semver string from SCM_DESC_STR (e.g. "2512-226" -> "2512.0.226")
  // with the short git hash as build metadata (e.g. "+13192dec3d")
  static char version_str[128];
  if (!version_str[0])
  {
    const char* const desc = SCM_DESC_STR;
    const char* const dash = strchr(desc, '-');
    if (dash)
    {
      const char* const dash2 = strchr(dash + 1, '-');
      const int commits_len =
          dash2 ? static_cast<int>(dash2 - dash - 1) : static_cast<int>(strlen(dash + 1));
      snprintf(version_str, sizeof(version_str), "%.*s.0.%.*s+%.10s", static_cast<int>(dash - desc),
               desc, commits_len, dash + 1, SCM_REV_STR);
    }
    else
    {
      snprintf(version_str, sizeof(version_str), "%s.0.0+%.10s", desc, SCM_REV_STR);
    }
  }

  info->need_fullpath = true;
  info->valid_extensions = "elf|dol|gcm|iso|tgc|wbfs|ciso|gcz|wad|wia|rvz|m3u|gba|gbc|gb";
  info->library_version = version_str;
  info->library_name = "ParaLLEl GX1";
  info->block_extract = true;
}

/* the EFB scale the frontend was last told the frame size for */
static int s_announced_scale;

void retro_get_system_av_info(retro_system_av_info* info)
{
  if (gbp_hle_active())
  {
    gbp_hle_get_av_info(info);
    return;
  }

  int efbScale = Libretro::Video::GetEFBScale();
  s_announced_scale = efbScale;

  int base_height = Libretro::Video::GetAdjustedBaseHeight();

  // Fixed max (>= any runtime height) so base can grow via SET_GEOMETRY alone.
  int max_height = base_height > 576 ? base_height : 576;

  info->geometry.base_width  = Libretro::Video::GetAdjustedBaseWidth() * efbScale;
  info->geometry.base_height = base_height * efbScale;

  info->geometry.max_width   = Libretro::Video::GetAdjustedBaseWidth() * efbScale;
  info->geometry.max_height  = max_height * efbScale;

  if (g_widescreen)
    Libretro::widescreen = g_widescreen->IsGameWidescreen() || g_Config.bWidescreenHack;
  else if (Core::System::GetInstance().IsWii())
    Libretro::widescreen = config_get_bool(&SYSCONF_WIDESCREEN);

  info->geometry.aspect_ratio = Libretro::frame_aspect = Libretro::FrameAspect();

  // The packed frame holds both eyes side by side
  Libretro::vr_frame = libretro_vr_enabled();
  if (Libretro::vr_frame)
    info->geometry.aspect_ratio *= 2.0;

  Core::System& system = Core::System::GetInstance();
  double fps = vi_target_refresh_rate(&system.GetVideoInterface());
  if (fps <= 0.0)
    fps = (retro_get_region() == RETRO_REGION_NTSC) ? (60.0 / 1.001) : 50.0;
  // Before the game runs the console has no fields yet: a patch that changes how many it has
  // a second gives the rate it will run at
  if (!Libretro::g_emuthread_launched)
  {
    const double rate = patch_manager_field_rate();
    if (rate != 1.0)
      fps = ((retro_get_region() == RETRO_REGION_NTSC) ? (60.0 / 1.001) : 50.0) * rate;
    Libretro::s_frontend_fps = fps;
  }
  info->timing.fps = fps;
  info->timing.sample_rate = libretro_audio_sample_rate();
}

void retro_reset(void)
{
  if (gbp_hle_active())
  {
    gbp_hle_reset();
    return;
  }
  pi_reset_button_tap(&Core::System::GetInstance().GetProcessorInterface());
}

void retro_run(void)
{
  if (gbp_hle_active())
  {
    gbp_hle_run();
    return;
  }

  // One retro_run is one frame of the core's timebase, as long as the frontend was told.
  const double frame_hz = Libretro::g_core_refresh_rate > 1.0 ? Libretro::g_core_refresh_rate : 60.0;
  frame_clock_advance(static_cast<unsigned>(lround(1e6 / frame_hz)));
  upscaler_frame_shown(frame_hz);

  if (Libretro::TakeShutdownRequest())
    Libretro::environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);

  Libretro::Input::InitSensors();
  Libretro::Options::CheckForUpdatedVariables();
  if (Libretro::Options::IsUpdated(Libretro::Options::main_interface::LOG_LEVEL))
  {
#if defined(_DEBUG)
    common_log_set_config_level(COMMON_LOG_LDEBUG);
#else
    common_log_set_config_level(Libretro::Options::GetCached<int>(
        Libretro::Options::main_interface::LOG_LEVEL, COMMON_LOG_LINFO));
#endif
  }

  if (Libretro::Options::IsUpdated(Libretro::Options::core::CPU_CLOCK_RATE))
  {
    double cpuClock = patch_manager_cpu_clock(
        Libretro::Options::GetCached<double>(Libretro::Options::core::CPU_CLOCK_RATE, 0.0));
    config_set_float(CONFIG_LAYER_CURRENT_RUN, &MAIN_OVERCLOCK, cpuClock);
    config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_OVERCLOCK_ENABLE, cpuClock != 1.0);
  }

  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf_gc::GBA_SCREENS))
  {
    GBAScreensSetShown(Libretro::Options::GetCached<bool>(
      Libretro::Options::sysconf_gc::GBA_SCREENS, true));
  }

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::WIDESCREEN_HACK))
  {
    g_Config.bWidescreenHack = Libretro::Options::GetCached<bool>(
      Libretro::Options::gfx_settings::WIDESCREEN_HACK);
  }

  // Crop to 4:3 when advertising 480-line geometry (NTSC / PAL60), tracked per frame.
  g_Config.bCropToAspectRatio = (Libretro::Video::GetAdjustedBaseHeight() == 480);

  Libretro::Input::Update();

  Core::System& system = Core::System::GetInstance();

  if (Core::GetState(system) == Core::State::Starting &&
      !Libretro::g_emuthread_launched)
  {
    /* The video backend did not come up (the log says why): booting would
     * draw through it at once, so stop here instead. */
    if (!g_vertex_manager)
    {
      ERROR_LOG(BOOT, "The video backend failed to initialize; not booting.");
      libretro_log_frontend(RETRO_LOG_ERROR, "The video driver failed to initialize; see the log.",
                            5000);
      Libretro::environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      return;
    }
    if (system.IsDualCoreMode())
    {
      Core::StartEmuThread(system, Core::g_boot_params);
      Core::g_boot_params = nullptr;

      /* until the CPU thread has reached its run loop, this thread runs
       * the GPU: what the CPU thread does first may wait on it, as the
       * FIFO player clearing the EFB does */
      Libretro::Video::D3D11Lock();
      /* the CPU thread interrupts the loop as it gets there */
      while (!cpu_run_state_reached(&system.GetCPU()) &&
             Core::GetState(system) != Core::State::Uninitialized)
        fifo_run_gpu_loop(&system.GetFifo(), Libretro::Video::FIELD_WEDGE_US);
      Libretro::Video::D3D11Unlock();
    }
    else
    {
      boot_parameters_t* const boot = Core::g_boot_params;
      Core::g_boot_params = nullptr;
      Core::EmuThread(system, boot);
    }

    /* The boot failed, the DSP or the disc not coming up (the log says
     * why): the emulation thread has shut the hardware down again, so
     * stop here instead of running a CPU that is not there. */
    if (Core::GetState(system) == Core::State::Uninitialized)
    {
      ERROR_LOG(BOOT, "The boot failed; not running.");
      libretro_log_frontend(RETRO_LOG_ERROR, "The boot failed; see the log.", 5000);
      Libretro::environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      return;
    }

    Libretro::g_emuthread_launched = true;

    Libretro::g_core_refresh_rate = vi_target_refresh_rate(&system.GetVideoInterface());
    Libretro::s_refresh_rate_settled = false;

    // Expose GameCube and Wii memory maps to libretro
    {
      auto& memory = system.GetMemory();
      struct retro_memory_descriptor descs[2] = {};
      unsigned num_descs = 0;

      descs[num_descs].ptr = memory.ram;
      descs[num_descs].start = 0x80000000;
      descs[num_descs].len = memory.ram_size_real;
      descs[num_descs].flags = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
      descs[num_descs].addrspace = "MEM1";

      num_descs++;

      if (system.IsWii())
      {
        descs[num_descs].ptr = memory.exram;
        descs[num_descs].start = 0x90000000;
        descs[num_descs].len = memory.exram_size_real;
        descs[num_descs].flags = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
        descs[num_descs].addrspace = "MEM2";
        num_descs++;
      }

      struct retro_memory_map mmap = {descs, num_descs};
      Libretro::environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &mmap);
    }
  }

  if(!Libretro::g_emuthread_launched)
  {
    DEBUG_LOG(BOOT, "retro_run() - waiting for g_emuthread_launched");
    return;
  }

  /* by the backend's kind: its name is a string the config hands out a copy of, and the
   * software renderer's is too long to be kept in the string itself */
  if (g_gfx && g_video_backend_kind == VIDEO_BACKEND_OGL)
  {
    static_cast<OGL::OGLGfx*>(g_gfx)
        ->SetSystemFrameBuffer((GLuint)Libretro::Video::hw_render.get_current_framebuffer());
  }

  // Turning VR on or off doubles or halves the frame width, so resize it as for EFB scale.
  bool vr_resized = false;
  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::VR_MODE))
  {
    const bool vr_enabled = libretro_vr_enabled();
    if (vr_enabled || Libretro::vr_frame)
      libretro_vr_apply_config();
    vr_resized = vr_enabled != Libretro::vr_frame;
  }

  // The frontend's temporal upscaler: while it asks, frames are drawn at the size it wants,
  // jittered, with motion vectors and without MSAA of their own
  // The frame size follows (Video::GetEFBScale), so the pictures go to the frontend as drawn.
  bool upscaler_resized = false;
  {
    int scale = 0;
    upscaler_poll((g_video_backend_kind == VIDEO_BACKEND_VULKAN ||
                   g_video_backend_kind == VIDEO_BACKEND_D3D12) &&
                      !libretro_vr_enabled(),
                  EFB_WIDTH, Libretro::Video::GetAdjustedBaseHeight());
    if (upscaler_requested())
      scale = upscaler_efb_scale(EFB_WIDTH, Libretro::Video::GetAdjustedBaseHeight());
    if (scale > 0)
    {
      g_Config.bMotionVectors = true;
      g_Config.iMultisamples = 1;
      g_Config.iEFBScale = scale;
    }
    else if (g_Config.bMotionVectors)
    {
      g_Config.bMotionVectors = false;
      g_Config.iMultisamples = config_get_uint(&GFX_MSAA);
      video_config_verify_validity(&g_Config);
    }
    Libretro::Video::SetUpscalerScale(scale);
    upscaler_resized = Libretro::Video::GetEFBScale() != s_announced_scale;
  }

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::EFB_SCALE) || vr_resized ||
      upscaler_resized)
  {
    g_Config.iEFBScale = Libretro::Video::GetEFBScale();

    unsigned cmd = RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO;
    if (Libretro::Video::hw_render.context_type == RETRO_HW_CONTEXT_D3D11 ||
        Libretro::Video::hw_render.context_type == RETRO_HW_CONTEXT_D3D12)
      cmd = RETRO_ENVIRONMENT_SET_GEOMETRY;
    retro_system_av_info info;
    retro_get_system_av_info(&info);
    Libretro::environ_cb(cmd, &info);
  }

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::CROP_OVERSCAN))
  {
    retro_system_av_info info;
    retro_get_system_av_info(&info);
    // SET_GEOMETRY, not SET_SYSTEM_AV_INFO: the reinit would drop KMS to 240p.
    Libretro::environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
  }

  if ((g_widescreen &&
       Libretro::widescreen != (g_widescreen->IsGameWidescreen() || g_Config.bWidescreenHack)) ||
      fabsf(Libretro::FrameAspect() - Libretro::frame_aspect) > 0.001f)
  {
    retro_system_av_info info;
    retro_get_system_av_info(&info);
    Libretro::environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
  }

  // target refresh rate has changed - e.g. user has chosen 60 Hz for a PAL game
  double new_rate = vi_target_refresh_rate(&system.GetVideoInterface());

  if (round(Libretro::g_core_refresh_rate * 1e6) != round(new_rate * 1e6))
  {
    const double old_rate = Libretro::g_core_refresh_rate;

    NOTICE_LOG(VIDEO, "Target refresh rate changed: %.4f Hz -> %.4f Hz", old_rate, new_rate);

    Libretro::g_core_refresh_rate = new_rate;

    retro_system_av_info info;
    retro_get_system_av_info(&info);

    // A rate other than the one the frontend paces by, a 50<->60 switch or a savestate of
    // another rate, needs SET_SYSTEM_AV_INFO: only that carries the fps, which switchres
    // uses too; then SET_GEOMETRY rebuilds the surface its reinit drops.
    // First settle after boot keeps the initial mode, so geometry-only (no reinit flash).
    const bool new_fps =
      Libretro::s_refresh_rate_settled && fabs(new_rate - Libretro::s_frontend_fps) > 1.0;
    Libretro::s_refresh_rate_settled = true;

    if (new_fps)
    {
      Libretro::s_frontend_fps = new_rate;
      Libretro::environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
    }
    Libretro::environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
  }

  WiimoteUpdateFlags flags;

  if (system.IsWii())
  {
    flags.irMode  = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_MODE);
    flags.irOffset = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_OFFSET);
    flags.irYaw = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_YAW);
    flags.irPitch = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_PITCH);
    flags.irDeadzone = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_DEADZONE);
    flags.irModifier = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_MODIFIER);
    flags.swingModifier = Libretro::Options::IsUpdated(Libretro::Options::wiimote::SWING_MODIFIER);
    flags.swingAngle = Libretro::Options::IsUpdated(Libretro::Options::wiimote::SWING_ANGLE);
    flags.sideways = Libretro::Options::IsUpdated(Libretro::Options::wiimote::HOTKEY_SIDEWAYS_TOGGLE);
    flags.upright = Libretro::Options::IsUpdated(Libretro::Options::wiimote::HOTKEY_UPRIGHT_TOGGLE);
    flags.irPassthrough = Libretro::Options::IsUpdated(Libretro::Options::wiimote::IR_PASSTHROUGH);
  }

  flags.rumble = Libretro::Options::IsUpdated(Libretro::Options::sysconf::ENABLE_RUMBLE);
  flags.gcMicBtn = Libretro::Options::IsUpdated(Libretro::Options::sysconf_gc::HOTKEY_ACTIVATE_MICROPHONE);

  if (flags.any())
    Libretro::Input::ResetControllers(flags);

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::ASPECT_RATIO))
  {
    // VR sets the aspect ratio together with its stereoscopy settings
    Libretro::ApplyAspectMode();
    retro_system_av_info info;
    retro_get_system_av_info(&info);
    Libretro::environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
  }

  if (Libretro::Options::IsUpdated(
          Libretro::Options::gfx_enhancements::FORCE_TEXTURE_FILTERING_MODE))
    config_set_int(CONFIG_LAYER_BASE, &GFX_ENHANCE_FORCE_TEXTURE_FILTERING,
                   Libretro::Options::GetCached<int>(
                       Libretro::Options::gfx_enhancements::FORCE_TEXTURE_FILTERING_MODE,
                       TEXTURE_FILTERING_DEFAULT));
  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_enhancements::MAX_ANISOTROPY))
    config_set_int(
        CONFIG_LAYER_BASE, &GFX_ENHANCE_MAX_ANISOTROPY,
        Libretro::Options::GetCached<int>(Libretro::Options::gfx_enhancements::MAX_ANISOTROPY,
                                          ANISOTROPIC_FILTERING_1X));
  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_enhancements::FORCE_TRUE_COLOR))
    config_set_bool(CONFIG_LAYER_BASE, &GFX_ENHANCE_FORCE_TRUE_COLOR,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::gfx_enhancements::FORCE_TRUE_COLOR, true));
  if (Libretro::Options::IsUpdated(
          Libretro::Options::gfx_enhancements::GFX_ENHANCE_DISABLE_COPY_FILTER))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_ENHANCE_DISABLE_COPY_FILTER,
        Libretro::Options::GetCached<bool>(
            Libretro::Options::gfx_enhancements::GFX_ENHANCE_DISABLE_COPY_FILTER, true));
  if (Libretro::Options::IsUpdated(
          Libretro::Options::gfx_enhancements::GFX_ARBITRARY_MIPMAP_DETECTION))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION,
        Libretro::Options::GetCached<bool>(
            Libretro::Options::gfx_enhancements::GFX_ARBITRARY_MIPMAP_DETECTION, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_TO_TEXTURE))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_SKIP_EFB_COPY_TO_RAM,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::EFB_TO_TEXTURE, true));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_ACCESS_ENABLE))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_EFB_ACCESS_ENABLE,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::EFB_ACCESS_ENABLE, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_ACCESS_DEFER_INVALIDATION))
    config_set_bool(CONFIG_LAYER_BASE, &GFX_HACK_EFB_DEFER_INVALIDATION,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::gfx_hacks::EFB_ACCESS_DEFER_INVALIDATION, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_ACCESS_TILE_SIZE))
    config_set_int(
        CONFIG_LAYER_BASE, &GFX_HACK_EFB_ACCESS_TILE_SIZE,
        Libretro::Options::GetCached<int>(Libretro::Options::gfx_hacks::EFB_ACCESS_TILE_SIZE, 64));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::BBOX_ENABLED))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_BBOX_ENABLE,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::BBOX_ENABLED, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::XFB_TO_TEXTURE_ENABLE))
    config_set_bool(CONFIG_LAYER_BASE, &GFX_HACK_SKIP_XFB_COPY_TO_RAM,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::gfx_hacks::XFB_TO_TEXTURE_ENABLE, true));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_TO_VRAM))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_DISABLE_COPY_TO_VRAM,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::EFB_TO_VRAM, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::DEFER_EFB_COPIES))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_DEFER_EFB_COPIES,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::DEFER_EFB_COPIES, true));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::IMMEDIATE_XFB))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_IMMEDIATE_XFB,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::IMMEDIATE_XFB, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::SKIP_DUPE_FRAMES))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_SKIP_DUPLICATE_XFBS,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::SKIP_DUPE_FRAMES, true));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_SCALED_COPY))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_COPY_EFB_SCALED,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::EFB_SCALED_COPY, true));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::EFB_EMULATE_FORMAT_CHANGES))
    config_set_bool(CONFIG_LAYER_BASE, &GFX_HACK_EFB_EMULATE_FORMAT_CHANGES,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::gfx_hacks::EFB_EMULATE_FORMAT_CHANGES, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::VERTEX_ROUNDING))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_VERTEX_ROUNDING,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::VERTEX_ROUNDING, false));

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::FAST_TEXTURE_SAMPLING))
    config_set_bool(CONFIG_LAYER_BASE, &GFX_HACK_FAST_TEXTURE_SAMPLING,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::gfx_hacks::FAST_TEXTURE_SAMPLING, true));

#ifdef __APPLE__
  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_hacks::NO_MIPMAPPING))
    config_set_bool(
        CONFIG_LAYER_BASE, &GFX_HACK_NO_MIPMAPPING,
        Libretro::Options::GetCached<bool>(Libretro::Options::gfx_hacks::NO_MIPMAPPING, false));
#endif

  if (Libretro::Options::IsUpdated(Libretro::Options::gfx_settings::TEXTURE_CACHE_ACCURACY))
    config_set_int(CONFIG_LAYER_BASE, &GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES,
                   Libretro::Options::GetCached<int>(
                       Libretro::Options::gfx_settings::TEXTURE_CACHE_ACCURACY, 128));

  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf::WII_SPEAK_MUTED))
    config_set_bool(
        CONFIG_LAYER_CURRENT_RUN, &MAIN_WII_SPEAK_MUTED,
        Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::WII_SPEAK_MUTED));

  const bool wiimoteDeviceUpdated =
    Libretro::Options::IsUpdated(Libretro::Options::wiimote::DEFAULT_DEVICE);
  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf::WIIMOTE_CONTINUOUS_SCANNING) ||
      wiimoteDeviceUpdated)
  {
    config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WIIMOTE_CONTINUOUS_SCANNING,
                    Libretro::Options::GetCached<bool>(
                        Libretro::Options::sysconf::WIIMOTE_CONTINUOUS_SCANNING) ||
                        !strcmp(Libretro::Options::GetCached<const char*>(
                                    Libretro::Options::wiimote::DEFAULT_DEVICE, ""),
                                "real"));
    WiimoteReal::Initialize(Wiimote::InitializeMode::DO_NOT_WAIT_FOR_WIIMOTES);
  }

  if (wiimoteDeviceUpdated)
    Libretro::Input::ResetControllers(WiimoteUpdateFlags{});

  if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    Libretro::Input::BluetoothPassthroughBind();

  libretro_vr_update(Libretro::widescreen ? 16.0f / 9.0f : 4.0f / 3.0f);

  RETRO_PERFORMANCE_INIT(dolphin_main_func);
  RETRO_PERFORMANCE_START(dolphin_main_func);

  if (system.IsDualCoreMode())
  {
    /* The field is waited for as long as it takes: the frontend owns the
     * pace, and nothing here decides it by the clock. Only a wedged
     * thread, nothing for FIELD_WEDGE_US, leaves this run a repeat and
     * the field to a later one. */
    if (Libretro::Video::GpuThreadWanted())
    {
      /* the GPU thread runs the field, and EndFrame hands it over */
      Libretro::Video::GpuThreadEnsure();
      if (Libretro::Video::GpuThreadRunning())
        fifo_arm_gpu_loop(&system.GetFifo());
      Core::RunField(system);
      Libretro::Video::GpuThreadWaitField(Libretro::Video::FIELD_WEDGE_US,
                                          libretro_audio_push_fields_early);
    }
    else
    {
      Libretro::Video::D3D11Lock();
      VideoCommon::g_frontend_takes_frames = true;
      fifo_arm_gpu_loop(&system.GetFifo());
      Core::RunField(system);
      while (fifo_run_gpu_loop(&system.GetFifo(), Libretro::Video::FIELD_WEDGE_US) ==
             FIFO_GPU_LOOP_INTERRUPTED)
      {
      }
      VideoCommon::g_frontend_takes_frames = false;
      Libretro::Video::D3D11Unlock();
    }
  }
  else
  {
    Libretro::Video::D3D11Lock();
    VideoCommon::g_frontend_takes_frames = true;
    cpu_run_single_frame(&system.GetCPU());
    VideoCommon::g_frontend_takes_frames = false;
    Libretro::Video::D3D11Unlock();
  }

  RETRO_PERFORMANCE_STOP(dolphin_main_func);

  /* The field's audio before its picture: handing the picture over can take the frontend
   * a while, and the sound is already late by then. */
  libretro_audio_push_fields_early();

  RETRO_PERFORMANCE_INIT(dolphin_end_frame);
  RETRO_PERFORMANCE_START(dolphin_end_frame);
  Libretro::Video::EndFrame();
  RETRO_PERFORMANCE_STOP(dolphin_end_frame);

  if (Libretro::Input::g_has_microphone_support)
  {
    // As the field was run, which can have changed the rate
    const double field_rate = vi_target_refresh_rate(&system.GetVideoInterface());
    poll_microphone(field_rate > 1.0 ? field_rate : 60.0);
  }

  // What the frame produced for the frontend, handed over from its own thread: the rumble
  // asked for and the field's audio.
  Libretro::Input::FlushOutputs();
  libretro_audio_push_fields();
}

/* CPU thread: the state's size, counted up from 0 in the size_t the context points at */
static void MeasureState(void* context)
{
  pointer_wrap_t p;
  pointer_wrap_init(&p, (u8**)context, sizeof(size_t), POINTER_WRAP_MEASURE);
  core_do_state(&Core::System::GetInstance(), &p);
}

size_t retro_serialize_size(void)
{
  size_t size = 0;

  if (gbp_hle_active())
    return gbp_hle_serialize_size();

  Core::System& system = Core::System::GetInstance();
  if (!Core::IsRunning(system))
    return 0;

  Libretro::FinishFieldInFlight();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(true);

  Libretro::Video::D3D11Lock();
  Core::RunOnCPUThread(Core::System::GetInstance(), MeasureState, &size);
  Libretro::Video::D3D11Unlock();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(false);
  Libretro::ResumeAfterField();

  return size;
}

bool retro_serialize(void* data, size_t size)
{
  if (gbp_hle_active())
    return gbp_hle_serialize(data, size) != 0;
  Core::System& system = Core::System::GetInstance();
  if (!Core::IsRunning(system))
    return false;

  Libretro::FinishFieldInFlight();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(true);

  const bool was_cpu = core_is_cpu_thread();
  if (!was_cpu)
    Core::DeclareAsCPUThread();

  bool complete;
  Libretro::Video::D3D11Lock();
  {
    /* this thread is the CPU thread here: the state is written in place */
    pointer_wrap_t p;
    pointer_wrap_init(&p, (u8**)&data, size, POINTER_WRAP_WRITE);
    core_do_state(&system, &p);
    /* a state that did not fit, or that something in it refused, ends in another mode */
    complete = p.mode == POINTER_WRAP_WRITE;
  }
  Libretro::Video::D3D11Unlock();

  if (!was_cpu)
    Core::UndeclareAsCPUThread();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(false);
  Libretro::ResumeAfterField();

  return complete;
}

bool retro_unserialize(const void* data, size_t size)
{
  if (gbp_hle_active())
    return gbp_hle_unserialize(data, size) != 0;
  Core::System& system = Core::System::GetInstance();
  if (!Core::IsRunning(system))
    return false;

  Libretro::FinishFieldInFlight();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(true);

  const bool was_cpu = core_is_cpu_thread();
  if (!was_cpu)
    Core::DeclareAsCPUThread();

  bool complete;
  Libretro::Video::D3D11Lock();
  {
    /* this thread is the CPU thread here: the state is read in place */
    pointer_wrap_t p;
    pointer_wrap_init(&p, (u8**)&data, size, POINTER_WRAP_READ);
    core_do_state(&system, &p);
    /* a state that did not fit, or that something in it refused, ends in another mode */
    complete = p.mode == POINTER_WRAP_READ;
  }
  {
    /* run-ahead and netplay load what they ran before, a frame at a time: what is shown goes on */
    int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context) ||
        context == RETRO_SAVESTATE_CONTEXT_NORMAL)
      upscaler_reset();
    else
      upscaler_rewound();
  }
  Libretro::Video::D3D11Unlock();

  if (!was_cpu)
    Core::UndeclareAsCPUThread();

  if (system.IsDualCoreMode())
    async_requests_set_passthrough(false);
  Libretro::ResumeAfterField();

  return complete;
}

unsigned retro_get_region()
{
  if (gbp_hle_active())
    return RETRO_REGION_NTSC;
  Core::System& system = Core::System::GetInstance();

  if (disc_region_is_ntsc(g_core_config.region) ||
      (Core::System::GetInstance().IsWii() && config_get_bool(&SYSCONF_PAL60)) ||
      system.IsTriforce())
    return RETRO_REGION_NTSC;

  return RETRO_REGION_PAL;
}

unsigned retro_api_version()
{
  return RETRO_API_VERSION;
}

size_t retro_get_memory_size(unsigned id)
{
  if (gbp_hle_active())
    return gbp_hle_memory_size(id);
  auto& memory = Core::System::GetInstance().GetMemory();
  if (id == RETRO_MEMORY_SYSTEM_RAM)
    return memory.ram_size_real;
  return 0;
}

void* retro_get_memory_data(unsigned id)
{
  if (gbp_hle_active())
    return gbp_hle_memory_data(id);
  auto& memory = Core::System::GetInstance().GetMemory();
  if (id == RETRO_MEMORY_SYSTEM_RAM)
    return memory.ram;
  return NULL;
}

/* Whether @c, written as RetroArch's cheat file has it (each op "%08X %08X",
 * joined by '+'), is @code; nothing is built to compare. */
static bool ar_code_matches(const ActionReplay::ARCode& c, const char* code)
{
  bool first = true;
  for (u32 o = 0; o < c.num_ops; o++)
  {
    char text[24];
    const int n = snprintf(text, sizeof(text), "%s%08X %08X", first ? "" : "+", c.ops[o].cmd_addr,
                           c.ops[o].value);
    if (n <= 0 || strncmp(code, text, static_cast<size_t>(n)) != 0)
      return false;
    code += n;
    first = false;
  }
  return *code == '\0';
}

/* The same for a Gecko code: its lines as written, joined by '+'. */
static bool gecko_code_matches(const Gecko::GeckoCode& c, const char* code)
{
  bool first = true;
  for (u32 l = 0; l < c.num_lines; l++)
  {
    const char* const line = c.lines[l].original_line;
    const size_t len = strlen(line);
    if (!first && *code++ != '+')
      return false;
    if (strncmp(code, line, len) != 0)
      return false;
    code += len;
    first = false;
  }
  return *code == '\0';
}

static void enable_cheat_by_code(bool enabled, const char* code)
{
  for (u32 a = 0; a < Libretro::g_ar_codes.count; a++)
  {
    ActionReplay::ARCode& c = Libretro::g_ar_codes.codes[a];
    if (ar_code_matches(c, code))
    {
      c.enabled = enabled;
      return;
    }
  }

  for (u32 g = 0; g < Libretro::g_gecko_codes.count; g++)
  {
    Gecko::GeckoCode& c = Libretro::g_gecko_codes.codes[g];
    if (gecko_code_matches(c, code))
    {
      c.enabled = enabled;
      return;
    }
  }
}

// CPU thread: the cheats off
static void ShutdownPatches(void*)
{
  PatchEngine::Shutdown();
}

// CPU thread: the game's Action Replay and Gecko codes, as they are now
static void ApplyCheats(void*)
{
  ActionReplay::ApplyCodes(Libretro::g_ar_codes.codes, Libretro::g_ar_codes.count);
  Gecko::SetActiveCodes(Libretro::g_gecko_codes.codes, Libretro::g_gecko_codes.count);
}

// reset cheats to off
void retro_cheat_reset(void)
{
  if (gbp_hle_active())
  {
    gbp_hle_cheat_reset();
    return;
  }
  const bool importCheats = Libretro::GetOption<bool>(Libretro::Options::retroarch_core::CHEATS_IMPORT, true);

  if (!config_get_bool(&MAIN_ENABLE_CHEATS) || !importCheats)
    return;

  Libretro::FinishFieldInFlight();
  Core::RunOnCPUThread(Core::System::GetInstance(), ShutdownPatches, NULL);
  Libretro::ResumeAfterField();

  Libretro::reload_cheats_from_ini();
}

// Enable/disable a cheat
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
  if (gbp_hle_active())
  {
    gbp_hle_cheat_set(index, enabled, code);
    return;
  }
  if (!config_get_bool(&MAIN_ENABLE_CHEATS))
  {
    core_display_message("You cannot apply any cheats until you have enabled the following option:\n"
      "Core > Internal Cheats - set this to ON");
    return;
  }

  const bool importCheats = Libretro::GetOption<bool>(Libretro::Options::retroarch_core::CHEATS_IMPORT, true);
  if (!importCheats)
  {
    core_display_message("You cannot apply any cheats until you enabled the following option:\n"
      "Core > Automatically Import Cheats into RetroArch - set this to ON");
    return;
  }

  // Look up by code as index is unreliable
  enable_cheat_by_code(enabled, code);

  Libretro::FinishFieldInFlight();
  Core::RunOnCPUThread(Core::System::GetInstance(), ApplyCheats, NULL);
  Libretro::ResumeAfterField();
}
} // extern "C"
