// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPHost.h"

#include <cinttypes>
#include <cstring>
#include <string>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPCodeUtil.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPCoreAPI.h"
#include "Core/DSP/DSPTables.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DSPLLE/DSPLLE.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

// The user of the DSPCore library must supply a few functions so that the
// emulation core can access the environment it runs in. If the emulation
// core isn't used, for example in an asm/disasm tool, then most of these
// can be stubbed out.

namespace DSP::Host
{
void DMAToDSP(u16* dst, u32 addr, u32 size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  mem_copy_from_emu_swapped16(&memory, dst, addr, size);
}

void DMAFromDSP(const u16* src, u32 addr, u32 size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  mem_copy_to_emu_swapped16(&memory, addr, src, size);
}

bool OnThread()
{
  return config_get_bool(&Config::MAIN_DSP_THREAD);
}

void InterruptRequest()
{
  // Fire an interrupt on the PPC ASAP.
  dspi_generate_interrupt_from_emu(&Core::System::GetInstance().GetDSP(), DSP::INT_DSP, 0);
}

void CodeLoaded(DSPCore& dsp, u32 addr, size_t size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  const u8* const code = mem_get_pointer_for_range(&memory, addr, size);
  // code that is not in emulated memory is not hashed: the last code's hash stays
  if (!code)
  {
    ERROR_LOG(DSPLLE, "DSP code at %#010x is not in emulated memory", addr);
    return;
  }
  CodeLoaded(dsp, code, size);
}

void CodeLoaded(DSPCore& dsp, const u8* ptr, size_t size)
{
  auto& state = dsp.DSPState();
  const u32 iram_crc = common_hash_ector(ptr, size);
  state.SetIRAMCRC(iram_crc);

  if (config_get_bool(&Config::MAIN_DUMP_UCODE))
  {
    DSP::DumpDSPCode(ptr, size, iram_crc);
  }

  NOTICE_LOG(DSPLLE, "g_dsp.iram_crc: %08x", iram_crc);

  dsp.ClearIRAM();
  dsp_analyzer_analyze(state.GetAnalyzer(), state.iram, state.irom, state.pc);
}
}  // namespace DSP::Host

/* The LLE's host (HW/DSPLLE/DSPLLE.h) */
namespace DSP
{
static bool LoadDSPRom(u16* rom, const std::string& filename, u32 size_in_bytes)
{
  RFILE* const file = rfile_open(filename.c_str(), "rb");
  if (!file)
    return false;

  const u64 size = rfile_size(file);
  if (size != size_in_bytes)
  {
    ERROR_LOG(DSPLLE, "%s has a wrong size (%" PRIu64 ", expected %u)", filename.c_str(), size,
              size_in_bytes);
    rfile_close(file);
    return false;
  }

  // swapped from the mapping where the file has one, else in place
  const u8* map = filestream_get_mapped_ptr(file, nullptr);
  bool ok = true;
  if (map)
    std::memcpy(rom, map, size_in_bytes);
  else
    ok = rfile_read(file, rom, size_in_bytes);
  rfile_close(file);
  if (!ok)
    return false;
  for (u32 i = 0; i < size_in_bytes / 2; ++i)
    rom[i] = common_swap16(rom[i]);

  return true;
}

static bool FillDSPInitOptions(DSPInitOptions* opts, u16* irom, u16* coef)
{
  std::string irom_file = std::string(common_file_user_path(D_GCUSER_IDX)) + DSP_IROM;
  std::string coef_file = std::string(common_file_user_path(D_GCUSER_IDX)) + DSP_COEF;

  if (!common_file_exists(irom_file.c_str()))
    irom_file = std::string(common_file_sys_directory()) + GC_SYS_DIR DIR_SEP DSP_IROM;
  if (!common_file_exists(coef_file.c_str()))
    coef_file = std::string(common_file_sys_directory()) + GC_SYS_DIR DIR_SEP DSP_COEF;

  if (!LoadDSPRom(irom, irom_file, DSP_IROM_BYTE_SIZE))
    return false;
  if (!LoadDSPRom(coef, coef_file, DSP_COEF_BYTE_SIZE))
    return false;
  opts->irom_contents = irom;
  opts->coef_contents = coef;

  opts->core_type = DSPInitOptions::CoreType::Interpreter;
#ifdef _M_X86_64
  if (config_get_bool(&Config::MAIN_DSP_JIT))
    opts->core_type = DSPInitOptions::CoreType::JIT64;
#endif

  if (config_get_bool(&Config::MAIN_DSP_CAPTURE_LOG))
    opts->capture_path = std::string(common_file_user_path(D_DUMPDSP_IDX)) + "dsp.pcap";

  return true;
}

}  // namespace DSP

bool dsp_lle_host_initialize_core(dsp_core_t* core)
{
  bool initialized;
  DSP::DSPInitOptions opts;
  /* The ROM images only live until the DSP core has copied them into its own memory. */
  u16* const rom_images =
      static_cast<u16*>(malloc(size_t(DSP::DSP_IROM_BYTE_SIZE) + size_t(DSP::DSP_COEF_BYTE_SIZE)));
  if (!rom_images)
    return false;

  initialized = DSP::FillDSPInitOptions(&opts, rom_images, rom_images + DSP::DSP_IROM_SIZE) &&
                reinterpret_cast<DSP::DSPCore*>(core)->Initialize(opts);
  free(rom_images);
  return initialized;
}

void dsp_lle_host_init_instruction_table(void)
{
  DSP::InitInstructionTable();
}

void dsp_lle_host_disable_dsp_thread(void)
{
  config_set_bool(config_base_or_current(&Config::MAIN_DSP_THREAD.at), &Config::MAIN_DSP_THREAD,
                  false);
}

void dsp_lle_do_state(dsp_lle_t* lle, pointer_wrap_t* p)
{
  bool is_hle = false;
  s32 cycle_count;
  pointer_wrap_do_bool(p, &is_hle);
  if (is_hle && pointer_wrap_is_read(p))
  {
    Core::DisplayMessage("State is incompatible with current DSP engine. Aborting load state.");
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }
  reinterpret_cast<DSP::DSPCore*>(dsp_lle_core(lle))->DoState(p);
  cycle_count = dsp_lle_cycle_count(lle);
  POINTER_WRAP_DO(p, cycle_count);
  if (pointer_wrap_is_read(p))
    dsp_lle_set_cycle_count(lle, cycle_count);
}
