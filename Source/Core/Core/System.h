// Copyright 2020 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"

typedef struct geometry_shader_manager geometry_shader_manager_t;
typedef struct interpreter interpreter_t;
typedef struct jit_interface jit_interface_t;
typedef struct pixel_shader_manager pixel_shader_manager_t;
typedef struct sram sram_t;
typedef struct vertex_shader_manager vertex_shader_manager_t;
struct VideoEvents;
typedef struct xf_state xf_state_t;

typedef struct audio_interface audio_interface_t;
typedef struct cpu_manager cpu_manager_t;
typedef struct command_processor command_processor_t;
typedef struct core_timing core_timing_t;
typedef struct dsp_interface dsp_interface_t;
typedef struct exi exi_t;
typedef struct wii_ipc wii_ipc_t;
typedef struct dvd_interface dvd_interface_t;
typedef struct dvd_thread dvd_thread_t;
typedef struct fifo_manager fifo_manager_t;
typedef struct fifo_player fifo_player_t;
typedef struct gp_fifo gp_fifo_t;
namespace IOS::HLE
{
class USBScanner;
}  // namespace IOS::HLE
typedef struct hsp hsp_t;
typedef struct infinity_base infinity_base_t;
typedef struct ios_kernel ios_kernel_t;
typedef struct sky_portal sky_portal_t;
typedef struct memory_interface memory_interface_t;
typedef struct memory_manager memory_manager_t;
typedef struct mmu mmu_t;
typedef struct pixel_engine pixel_engine_t;
namespace PowerPC
{
struct PowerPCState;
}  // namespace PowerPC
typedef struct power_pc power_pc_t;
typedef struct symbol_db symbol_db_t;
typedef struct processor_interface processor_interface_t;
typedef struct serial_interface serial_interface_t;
typedef struct system_timers system_timers_t;
namespace VideoCommon
{
class CustomResourceManager;
}  // namespace VideoCommon
typedef struct video_interface video_interface_t;

namespace Core
{
// Central class that encapsulates the running system.
class System
{
public:
  ~System();

  System(const System&) = delete;
  System& operator=(const System&) = delete;

  System(System&&) = delete;
  System& operator=(System&&) = delete;

  // Intermediate instance accessor until global state is eliminated.
  static System& GetInstance()
  {
    static System instance;
    return instance;
  }

  void Initialize();

  bool IsDualCoreMode() const { return m_separate_cpu_and_gpu_threads; }
  bool IsMMUMode() const { return m_mmu_enabled; }
  bool IsPauseOnPanicMode() const { return m_pause_on_panic_enabled; }
  bool IsMIOS() const { return m_is_mios; }
  bool IsTriforce() const { return m_is_triforce; }
  bool IsWii() const { return m_is_wii; }
  u32 GetSimulatedMemorySize() const { return m_simulated_memory_size; }

  void SetIsMIOS(bool is_mios) { m_is_mios = is_mios; }
  void SetIsTriforce(bool is_triforce) { m_is_triforce = is_triforce; }
  void SetIsWii(bool is_wii) { m_is_wii = is_wii; }

  ios_kernel_t* GetIOS() const;
  // takes the kernel, nullptr for none; the one it replaces is deleted
  void SetIOS(ios_kernel_t* ios);

  audio_interface_t& GetAudioInterface() const;
  cpu_manager_t& GetCPU() const;
  core_timing_t& GetCoreTiming() const;
  command_processor_t& GetCommandProcessor() const;
  dsp_interface_t& GetDSP() const;
  dvd_interface_t& GetDVDInterface() const;
  dvd_thread_t& GetDVDThread() const;
  exi_t& GetExpansionInterface() const;
  fifo_manager_t& GetFifo() const;
  fifo_player_t* GetFifoPlayer() const;
  geometry_shader_manager_t& GetGeometryShaderManager() const;
  gp_fifo_t& GetGPFifo() const;
  hsp_t& GetHSP() const;
  interpreter_t* GetInterpreter() const;
  jit_interface_t* GetJitInterface() const;
  sky_portal_t* GetSkylanderPortal() const;
  infinity_base_t* GetInfinityBase() const;
  wii_ipc_t& GetWiiIPC() const;
  memory_manager_t& GetMemory() const;
  memory_interface_t& GetMemoryInterface() const;
  mmu_t& GetMMU() const;
  pixel_engine_t& GetPixelEngine() const;
  pixel_shader_manager_t& GetPixelShaderManager() const;
  power_pc_t* GetPowerPC() const;
  PowerPC::PowerPCState& GetPPCState() const;
  symbol_db_t& GetPPCSymbolDB() const;
  processor_interface_t& GetProcessorInterface() const;
  serial_interface_t& GetSerialInterface() const;
  sram_t& GetSRAM() const;
  system_timers_t& GetSystemTimers() const;
  IOS::HLE::USBScanner& GetUSBScanner() const;
#if defined(__LIBUSB__)
  void ShutdownUSBScanner();
#endif
  vertex_shader_manager_t& GetVertexShaderManager() const;
  xf_state_t& GetXFState() const;
  video_interface_t& GetVideoInterface() const;
  VideoCommon::CustomResourceManager& GetCustomResourceManager() const;
  VideoEvents& GetVideoEvents() const;

private:
  System();

  struct Impl;
  Impl* const m_impl;

  bool m_separate_cpu_and_gpu_threads = false;
  bool m_mmu_enabled = false;
  bool m_pause_on_panic_enabled = false;
  bool m_is_mios = false;
  bool m_is_triforce = false;
  bool m_is_wii = false;
  u32 m_simulated_memory_size{0};
};
}  // namespace Core
