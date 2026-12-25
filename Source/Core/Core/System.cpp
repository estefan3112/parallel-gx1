// Copyright 2020 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/System.h"
#include "Core/PowerPC/MMU.h"
#include "Core/SystemC.h"

#include <memory>

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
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
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "IOS/USB/Emulated/InfinityBase.h"
#include "IOS/USB/Emulated/Skylanders/SkylanderPortal.h"
#include "IOS/USB/UsbScan.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Resources/CustomResourceManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/XFStateManager.h"

namespace Core
{
struct System::Impl
{
  explicit Impl(System& system)
      : m_audio_interface(system), m_core_timing(system), m_command_processor(system, this),
        m_cpu(system, this), m_dsp(system, this), m_dvd_interface(system), m_dvd_thread(system),
        m_expansion_interface(system), m_fifo(this), m_gp_fifo(this),
        m_wii_ipc(system), m_memory(system), m_pixel_engine{system}, m_power_pc(system),
        m_mmu(system, &m_memory.mem, &m_power_pc.ppc),
        m_processor_interface(system, &m_power_pc.ppc.ppc_state.Exceptions),
        m_serial_interface(system),
        m_system_timers(system, &m_power_pc.ppc.ppc_state.spr[SPR_DEC],
                        &m_power_pc.ppc.ppc_state.Exceptions),
        m_video_interface(system, this),
        m_interpreter(system, &m_power_pc.ppc.ppc_state, &m_mmu.mmu, &m_power_pc.ppc.symbol_db),
        m_jit_interface(system), m_fifo_player(system)
  {
    /* the timing counts the slice down in the PPC's downcount */
    ct_attach(&m_core_timing.ct, &m_power_pc.ppc, &m_power_pc.ppc.ppc_state.downcount,
              &m_fifo.fifo);
  }

  // Built first since other constructors may register hooks right away.
  struct OwnedVideoEvents
  {
    video_events_t events;
    OwnedVideoEvents()
    {
      hookable_event_init(&events.config_changed_event);
      hookable_event_init(&events.after_frame_event);
      hookable_event_init(&events.after_present_event);
      hookable_event_init(&events.vi_end_field_event);
    }
    ~OwnedVideoEvents()
    {
      hookable_event_free(&events.config_changed_event);
      hookable_event_free(&events.after_frame_event);
      hookable_event_free(&events.after_present_event);
      hookable_event_free(&events.vi_end_field_event);
    }
    OwnedVideoEvents(const OwnedVideoEvents&) = delete;
    OwnedVideoEvents& operator=(const OwnedVideoEvents&) = delete;
  } m_video_events;

  // SetIOS's kernel, deleted where the other members go, in their order
  struct OwnedIOS
  {
    ios_kernel_t* kernel = nullptr;
    ~OwnedIOS() { ios_kernel_free(kernel); }
  } m_ios;

  struct OwnedAudioInterface
  {
    audio_interface_t ai;
    explicit OwnedAudioInterface(System& system) { ai_construct(&ai, &system); }
  } m_audio_interface;
  struct OwnedCoreTiming
  {
    core_timing_t ct;
    explicit OwnedCoreTiming(System& system) { ct_construct(&ct, &system); }
    ~OwnedCoreTiming() { ct_destroy(&ct); }
    OwnedCoreTiming(const OwnedCoreTiming&) = delete;
    OwnedCoreTiming& operator=(const OwnedCoreTiming&) = delete;
  } m_core_timing;
  struct OwnedCommandProcessor
  {
    command_processor_t cp;
    OwnedCommandProcessor(System& system, Impl* impl)
    {
      cp_construct(&cp, &system, &impl->m_fifo.fifo, &impl->m_processor_interface.pi,
                   &impl->m_core_timing.ct);
    }
  } m_command_processor;
  struct OwnedCPU
  {
    cpu_manager_t cpu;
    OwnedCPU(System& system, Impl* impl)
    {
      cpu_construct(&cpu, &system, &impl->m_power_pc.ppc, &impl->m_fifo.fifo);
    }
    ~OwnedCPU() { cpu_destroy(&cpu); }
    OwnedCPU(const OwnedCPU&) = delete;
    OwnedCPU& operator=(const OwnedCPU&) = delete;
  } m_cpu;
  struct OwnedDSP
  {
    dsp_interface_t dspi;
    OwnedDSP(System& system, Impl* impl)
    {
      dspi_construct(&dspi, &system, &impl->m_core_timing.ct, &impl->m_memory.mem,
                     &impl->m_processor_interface.pi, &impl->m_hsp.hsp);
    }
    ~OwnedDSP() { dspi_destroy(&dspi); }
    OwnedDSP(const OwnedDSP&) = delete;
    OwnedDSP& operator=(const OwnedDSP&) = delete;
  } m_dsp;
  struct OwnedDVDInterface
  {
    dvd_interface_t dvdi;
    explicit OwnedDVDInterface(System& system) { dvdi_construct(&dvdi, &system); }
    ~OwnedDVDInterface() { dvdi_destroy(&dvdi); }
    OwnedDVDInterface(const OwnedDVDInterface&) = delete;
    OwnedDVDInterface& operator=(const OwnedDVDInterface&) = delete;
  } m_dvd_interface;
  struct OwnedDVDThread
  {
    dvd_thread_t dvdt;
    explicit OwnedDVDThread(System& system) { dvdt_construct(&dvdt, &system); }
    ~OwnedDVDThread() { dvdt_destroy(&dvdt); }
    OwnedDVDThread(const OwnedDVDThread&) = delete;
    OwnedDVDThread& operator=(const OwnedDVDThread&) = delete;
  } m_dvd_thread;
  struct OwnedEXI
  {
    exi_t exi;
    explicit OwnedEXI(System& system) { exi_construct(&exi, &system); }
    ~OwnedEXI() { exi_destroy(&exi); }
    OwnedEXI(const OwnedEXI&) = delete;
    OwnedEXI& operator=(const OwnedEXI&) = delete;
  } m_expansion_interface;
  // made and gone where the other members are, in their order
  struct OwnedFifo
  {
    fifo_manager_t fifo;
    explicit OwnedFifo(Impl* impl)
    {
      fifo_construct(&fifo, &impl->m_command_processor.cp, &impl->m_core_timing.ct,
                     &impl->m_memory.mem);
    }
    ~OwnedFifo() { fifo_destroy(&fifo); }
    OwnedFifo(const OwnedFifo&) = delete;
    OwnedFifo& operator=(const OwnedFifo&) = delete;
  } m_fifo;
  geometry_shader_manager_t m_geometry_shader_manager{};
  struct OwnedGPFifo
  {
    alignas(GATHER_PIPE_SIZE) gp_fifo_t gp;
    explicit OwnedGPFifo(Impl* impl)
    {
      gp_fifo_construct(&gp, &impl->m_power_pc.ppc.ppc_state.gather_pipe_ptr,
                        &impl->m_power_pc.ppc.ppc_state.gather_pipe_base_ptr,
                        &impl->m_processor_interface.pi, &impl->m_memory.mem,
                        &impl->m_command_processor.cp, &impl->m_jit_interface.jiti);
    }
  } m_gp_fifo;
  struct OwnedHSP
  {
    hsp_t hsp = {};
    ~OwnedHSP() { hsp_destroy(&hsp); }
    OwnedHSP() = default;
    OwnedHSP(const OwnedHSP&) = delete;
    OwnedHSP& operator=(const OwnedHSP&) = delete;
  } m_hsp;
  struct OwnedInfinityBase
  {
    infinity_base_t base;
    OwnedInfinityBase() { infinity_base_init(&base); }
    ~OwnedInfinityBase() { infinity_base_deinit(&base); }
    OwnedInfinityBase(const OwnedInfinityBase&) = delete;
    OwnedInfinityBase& operator=(const OwnedInfinityBase&) = delete;
  } m_infinity_base;
  struct OwnedSkylanderPortal
  {
    sky_portal_t portal;
    OwnedSkylanderPortal() { sky_portal_init(&portal); }
    ~OwnedSkylanderPortal() { sky_portal_deinit(&portal); }
    OwnedSkylanderPortal(const OwnedSkylanderPortal&) = delete;
    OwnedSkylanderPortal& operator=(const OwnedSkylanderPortal&) = delete;
  } m_skylander_portal;
  struct OwnedWiiIPC
  {
    wii_ipc_t ipc;
    explicit OwnedWiiIPC(System& system) { wii_ipc_construct(&ipc, &system); }
  } m_wii_ipc;
  struct OwnedMemory
  {
    memory_manager_t mem;
    explicit OwnedMemory(System& system) { mem_construct(&mem, &system); }
    ~OwnedMemory() { mem_destroy(&mem); }
    OwnedMemory(const OwnedMemory&) = delete;
    OwnedMemory& operator=(const OwnedMemory&) = delete;
  } m_memory;
  memory_interface_t m_memory_interface{};
  struct OwnedPixelEngine
  {
    pixel_engine_t pe;
    explicit OwnedPixelEngine(System& system) { pe_construct(&pe, &system); }
  } m_pixel_engine;
  pixel_shader_manager_t m_pixel_shader_manager{};
  struct OwnedPowerPC
  {
    power_pc_t ppc;
    explicit OwnedPowerPC(System& system) { ppc_construct(&ppc, &system); }
    ~OwnedPowerPC() { ppc_destroy(&ppc); }
    OwnedPowerPC(const OwnedPowerPC&) = delete;
    OwnedPowerPC& operator=(const OwnedPowerPC&) = delete;
  } m_power_pc;
  struct OwnedMMU
  {
    mmu_t mmu;
    OwnedMMU(System& system, memory_manager_t* memory, power_pc_t* power_pc)
    {
      mmu_construct(&mmu, &system, memory, power_pc);
    }
    ~OwnedMMU() { mmu_destroy(&mmu); }
    OwnedMMU(const OwnedMMU&) = delete;
    OwnedMMU& operator=(const OwnedMMU&) = delete;
  } m_mmu;
  struct OwnedProcessorInterface
  {
    processor_interface_t pi;
    OwnedProcessorInterface(System& system, u32* exceptions)
    {
      pi_construct(&pi, &system, exceptions);
    }
  } m_processor_interface;
  struct OwnedSerialInterface
  {
    serial_interface_t si;
    explicit OwnedSerialInterface(System& system) { si_construct(&si, &system); }
    ~OwnedSerialInterface() { si_destroy(&si); }
    OwnedSerialInterface(const OwnedSerialInterface&) = delete;
    OwnedSerialInterface& operator=(const OwnedSerialInterface&) = delete;
  } m_serial_interface;
  sram_t m_sram{};
  struct OwnedSystemTimers
  {
    system_timers_t st;
    OwnedSystemTimers(System& system, u32* decrementer, u32* exceptions)
    {
      st_construct(&st, &system, decrementer, exceptions);
    }
  } m_system_timers;
  struct OwnedUsbScan
  {
    usb_scan_t scan;
    OwnedUsbScan() { usb_scan_init(&scan); }
    ~OwnedUsbScan() { usb_scan_deinit(&scan); }
    OwnedUsbScan(const OwnedUsbScan&) = delete;
    OwnedUsbScan& operator=(const OwnedUsbScan&) = delete;
  } m_usb_scan;
  vertex_shader_manager_t m_vertex_shader_manager{};
  xf_state_t m_xf_state_manager;
  struct OwnedVI
  {
    video_interface_t vi;
    OwnedVI(System& system, Impl* impl)
    {
      vi_construct(&vi, &system, &impl->m_core_timing.ct, &impl->m_system_timers.st,
                   &impl->m_processor_interface.pi, &impl->m_serial_interface.si,
                   &impl->m_video_events.events.vi_end_field_event);
    }
    ~OwnedVI() { vi_destroy(&vi); }
    OwnedVI(const OwnedVI&) = delete;
    OwnedVI& operator=(const OwnedVI&) = delete;
  } m_video_interface;
  struct OwnedInterpreter
  {
    interpreter_t interpreter;
    OwnedInterpreter(System& system, ppc_state_t* ppc_state, mmu_t* mmu, symbol_db_t* ppc_symbol_db)
    {
      interp_construct(&interpreter, &system, ppc_state, mmu, ppc_symbol_db);
    }
    OwnedInterpreter(const OwnedInterpreter&) = delete;
    OwnedInterpreter& operator=(const OwnedInterpreter&) = delete;
  } m_interpreter;
  struct OwnedJitInterface
  {
    jit_interface_t jiti;
    explicit OwnedJitInterface(System& system) { jiti_construct(&jiti, &system); }
    ~OwnedJitInterface() { jiti_destroy(&jiti); }
    OwnedJitInterface(const OwnedJitInterface&) = delete;
    OwnedJitInterface& operator=(const OwnedJitInterface&) = delete;
  } m_jit_interface;
  VideoCommon::CustomResourceManager m_custom_resource_manager;
  struct OwnedFifoPlayer
  {
    fifo_player_t fp;
    explicit OwnedFifoPlayer(System& system) { fifop_construct(&fp, &system); }
    ~OwnedFifoPlayer() { fifop_destroy(&fp); }
    OwnedFifoPlayer(const OwnedFifoPlayer&) = delete;
    OwnedFifoPlayer& operator=(const OwnedFifoPlayer&) = delete;
  } m_fifo_player;
};

System::System() : m_impl{new Impl(*this)}
{
}

System::~System()
{
  delete m_impl;
}

void System::Initialize()
{
  m_separate_cpu_and_gpu_threads = config_get_bool(&MAIN_CPU_THREAD);
  m_mmu_enabled = config_get_bool(&MAIN_MMU);
  m_pause_on_panic_enabled = config_get_bool(&MAIN_PAUSE_ON_PANIC);
  m_simulated_memory_size = core_config_simulated_memory_size();
}

ios_kernel_t* System::GetIOS() const
{
  return m_impl->m_ios.kernel;
}

void System::SetIOS(ios_kernel_t* ios)
{
  // the new kernel is in place before the old one goes
  ios_kernel_t* const old_ios = m_impl->m_ios.kernel;
  m_impl->m_ios.kernel = ios;
  ios_kernel_free(old_ios);
}

audio_interface_t& System::GetAudioInterface() const
{
  return m_impl->m_audio_interface.ai;
}

cpu_manager_t& System::GetCPU() const
{
  return m_impl->m_cpu.cpu;
}

core_timing_t& System::GetCoreTiming() const
{
  return m_impl->m_core_timing.ct;
}

command_processor_t& System::GetCommandProcessor() const
{
  return m_impl->m_command_processor.cp;
}

dsp_interface_t& System::GetDSP() const
{
  return m_impl->m_dsp.dspi;
}

dvd_interface_t& System::GetDVDInterface() const
{
  return m_impl->m_dvd_interface.dvdi;
}

dvd_thread_t& System::GetDVDThread() const
{
  return m_impl->m_dvd_thread.dvdt;
}

exi_t& System::GetExpansionInterface() const
{
  return m_impl->m_expansion_interface.exi;
}

fifo_manager_t& System::GetFifo() const
{
  return m_impl->m_fifo.fifo;
}

fifo_player_t* System::GetFifoPlayer() const
{
  return &m_impl->m_fifo_player.fp;
}

geometry_shader_manager_t& System::GetGeometryShaderManager() const
{
  return m_impl->m_geometry_shader_manager;
}

gp_fifo_t& System::GetGPFifo() const
{
  return m_impl->m_gp_fifo.gp;
}

hsp_t& System::GetHSP() const
{
  return m_impl->m_hsp.hsp;
}

interpreter_t* System::GetInterpreter() const
{
  return &m_impl->m_interpreter.interpreter;
}

jit_interface_t* System::GetJitInterface() const
{
  return &m_impl->m_jit_interface.jiti;
}

sky_portal_t* System::GetSkylanderPortal() const
{
  return &m_impl->m_skylander_portal.portal;
}

infinity_base_t* System::GetInfinityBase() const
{
  return &m_impl->m_infinity_base.base;
}

wii_ipc_t& System::GetWiiIPC() const
{
  return m_impl->m_wii_ipc.ipc;
}

memory_manager_t& System::GetMemory() const
{
  return m_impl->m_memory.mem;
}

memory_interface_t& System::GetMemoryInterface() const
{
  return m_impl->m_memory_interface;
}

mmu_t& System::GetMMU() const
{
  return m_impl->m_mmu.mmu;
}


pixel_engine_t& System::GetPixelEngine() const
{
  return m_impl->m_pixel_engine.pe;
}

pixel_shader_manager_t& System::GetPixelShaderManager() const
{
  return m_impl->m_pixel_shader_manager;
}

power_pc_t* System::GetPowerPC() const
{
  return &m_impl->m_power_pc.ppc;
}

ppc_state_t& System::GetPPCState() const
{
  return m_impl->m_power_pc.ppc.ppc_state;
}

symbol_db_t& System::GetPPCSymbolDB() const
{
  return m_impl->m_power_pc.ppc.symbol_db;
}

processor_interface_t& System::GetProcessorInterface() const
{
  return m_impl->m_processor_interface.pi;
}

serial_interface_t& System::GetSerialInterface() const
{
  return m_impl->m_serial_interface.si;
}

sram_t& System::GetSRAM() const
{
  return m_impl->m_sram;
}

system_timers_t& System::GetSystemTimers() const
{
  return m_impl->m_system_timers.st;
}

usb_scan_t* System::GetUsbScan() const
{
  return &m_impl->m_usb_scan.scan;
}

vertex_shader_manager_t& System::GetVertexShaderManager() const
{
  return m_impl->m_vertex_shader_manager;
}

xf_state_t& System::GetXFState() const
{
  return m_impl->m_xf_state_manager;
}

video_interface_t& System::GetVideoInterface() const
{
  return m_impl->m_video_interface.vi;
}

VideoCommon::CustomResourceManager& System::GetCustomResourceManager() const
{
  return m_impl->m_custom_resource_manager;
}

video_events_t& System::GetVideoEvents() const
{
  return m_impl->m_video_events.events;
}
}  // namespace Core

video_events_t* video_events_get(void)
{
  return &Core::System::GetInstance().GetVideoEvents();
}

core_system_t* core_system_instance(void)
{
  return &Core::System::GetInstance();
}

bool core_system_is_wii(void)
{
  return Core::System::GetInstance().IsWii();
}

bool core_system_is_triforce(void)
{
  return Core::System::GetInstance().IsTriforce();
}

bool core_system_is_mios(void)
{
  return Core::System::GetInstance().IsMIOS();
}

bool core_system_is_dual_core(const core_system_t* system)
{
  return system->IsDualCoreMode();
}

bool core_system_is_mmu_enabled(const core_system_t* system)
{
  return system->IsMMUMode();
}

bool core_system_is_pause_on_panic(const core_system_t* system)
{
  return system->IsPauseOnPanicMode();
}

u32 core_system_simulated_memory_size(const core_system_t* system)
{
  return system->GetSimulatedMemorySize();
}

void core_system_set_is_wii(bool is_wii)
{
  Core::System::GetInstance().SetIsWii(is_wii);
}

void core_system_set_is_triforce(bool is_triforce)
{
  Core::System::GetInstance().SetIsTriforce(is_triforce);
}

void core_system_set_is_mios(bool is_mios)
{
  Core::System::GetInstance().SetIsMIOS(is_mios);
}

void core_system_initialize(void)
{
  auto& system = Core::System::GetInstance();
  system.Initialize();
  fifo_update_deterministic_gpu_thread(&system.GetFifo(), system.IsDualCoreMode());
}

memory_manager_t* core_system_memory(core_system_t* system)
{
  return &system->GetMemory();
}

memory_interface_t* core_system_memory_interface(core_system_t* system)
{
  return &system->GetMemoryInterface();
}

cpu_manager_t* core_system_cpu(core_system_t* system)
{
  return &system->GetCPU();
}

pixel_engine_t* core_system_pixel_engine(core_system_t* system)
{
  return &system->GetPixelEngine();
}

pixel_shader_manager_t* core_system_pixel_shader_manager(core_system_t* system)
{
  return &system->GetPixelShaderManager();
}

vertex_shader_manager_t* core_system_vertex_shader_manager(core_system_t* system)
{
  return &system->GetVertexShaderManager();
}

geometry_shader_manager_t* core_system_geometry_shader_manager(core_system_t* system)
{
  return &system->GetGeometryShaderManager();
}

xf_state_t* core_system_xf_state(core_system_t* system)
{
  return &system->GetXFState();
}

core_timing_t* core_system_timing(core_system_t* system)
{
  return &system->GetCoreTiming();
}

system_timers_t* core_system_timers(core_system_t* system)
{
  return &system->GetSystemTimers();
}

dvd_interface_t* core_system_dvd_interface(core_system_t* system)
{
  return &system->GetDVDInterface();
}

dvd_thread_t* core_system_dvd_thread(core_system_t* system)
{
  return &system->GetDVDThread();
}

exi_t* core_system_exi(core_system_t* system)
{
  return &system->GetExpansionInterface();
}

hsp_t* core_system_hsp(core_system_t* system)
{
  return &system->GetHSP();
}

sram_t* core_system_sram(core_system_t* system)
{
  return &system->GetSRAM();
}

processor_interface_t* core_system_processor_interface(core_system_t* system)
{
  return &system->GetProcessorInterface();
}

audio_interface_t* core_system_audio_interface(core_system_t* system)
{
  return &system->GetAudioInterface();
}

command_processor_t* core_system_command_processor(core_system_t* system)
{
  return &system->GetCommandProcessor();
}

dsp_interface_t* core_system_dsp(core_system_t* system)
{
  return &system->GetDSP();
}

fifo_manager_t* core_system_fifo(core_system_t* system)
{
  return &system->GetFifo();
}

gp_fifo_t* core_system_gp_fifo(core_system_t* system)
{
  return &system->GetGPFifo();
}

video_interface_t* core_system_video_interface(core_system_t* system)
{
  return &system->GetVideoInterface();
}

serial_interface_t* core_system_serial_interface(core_system_t* system)
{
  return &system->GetSerialInterface();
}

wii_ipc_t* core_system_wii_ipc(core_system_t* system)
{
  return &system->GetWiiIPC();
}

power_pc_t* core_system_ppc(core_system_t* system)
{
  return system->GetPowerPC();
}

mmu_t* core_system_mmu(core_system_t* system)
{
  return &system->GetMMU();
}

interpreter_t* core_system_interpreter(core_system_t* system)
{
  return system->GetInterpreter();
}

jit_interface_t* core_system_jit_interface(core_system_t* system)
{
  return system->GetJitInterface();
}

usb_scan_t* core_system_usb_scan(core_system_t* system)
{
  return system->GetUsbScan();
}

sky_portal_t* core_system_skylander_portal(core_system_t* system)
{
  return system->GetSkylanderPortal();
}

infinity_base_t* core_system_infinity_base(core_system_t* system)
{
  return system->GetInfinityBase();
}

ios_kernel_t* core_system_ios(const core_system_t* system)
{
  return system->GetIOS();
}

void core_system_set_ios(core_system_t* system, ios_kernel_t* ios)
{
  system->SetIOS(ios);
}
