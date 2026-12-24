// Copyright 2008 Dolphin Emulator Project
// Copyright 2004 Duddie & Tratax
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPCoreAPI.h"

#include "Core/DSP/DSPCaptureLogger.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Hash.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"

#include "Core/DSP/DSPAccelerator.h"
#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"
#if defined(_M_X86_64)
#include "Core/DSP/Jit/x64/DSPEmitter.h"
#endif
#include "Core/HW/DSP.h"
#include "Core/System.h"

namespace DSP
{
// Returns false if the hash fails and the user hits "Yes"
static bool VerifyRoms(const SDSP& dsp)
{
  struct DspRomHashes
  {
    u32 hash_irom;  // dsp_rom.bin
    u32 hash_drom;  // dsp_coef.bin
  };

  static const DspRomHashes known_roms[7] = {
      // Official Nintendo ROM
      {0x66f334fe, 0xf3b93527},

      // v0.1: LM1234 replacement ROM (Zelda UCode only)
      {0x9c8f593c, 0x10000001},

      // v0.2: delroth's improvement on LM1234 replacement ROM (Zelda and AX only,
      // IPL/Card/GBA still broken)
      {0xd9907f71, 0xb019c2fb},

      // v0.2.1: above with improved resampling coefficients
      {0xd9907f71, 0xdb6880c1},

      // v0.3: above with support for GBA ucode
      {0x3aa4a793, 0xa4a575f5},

      // v0.3.1: above with fix to skip bootucode_ax when running from ROM entrypoint
      {0x128ea7a2, 0xa4a575f5},

      // v0.4: above with fixes for invalid use of SRS instruction
      {0xe789b5a5, 0xa4a575f5},
  };

  const u32 hash_irom =
      common_hash_adler32(reinterpret_cast<const u8*>(dsp.irom), DSP_IROM_BYTE_SIZE);
  const u32 hash_drom =
      common_hash_adler32(reinterpret_cast<const u8*>(dsp.coef), DSP_COEF_BYTE_SIZE);
  int rom_idx = -1;

  for (size_t i = 0; i < sizeof(known_roms) / sizeof(known_roms[0]); ++i)
  {
    const DspRomHashes& rom = known_roms[i];
    if (hash_irom == rom.hash_irom && hash_drom == rom.hash_drom)
      rom_idx = static_cast<int>(i);
  }

  if (rom_idx < 0)
  {
    if (AskYesNo("Your DSP ROMs have incorrect hashes.\n\n"
                 "Delete the dsp_rom.bin and dsp_coef.bin files in the GC folder in the User "
                 "folder to use the free DSP ROM, or replace them with good dumps from a real "
                 "GameCube/Wii.\n\n"
                 "Would you like to stop now to fix the problem?\n"
                 "If you select \"No\", audio might be garbled."))
    {
      return false;
    }
  }

  if (rom_idx >= 1 && rom_idx <= 5)
  {
    if (AskYesNo(
            "You are using an old free DSP ROM made by the Dolphin Team.\n"
            "Due to emulation accuracy improvements, this ROM no longer works correctly.\n\n"
            "Delete the dsp_rom.bin and dsp_coef.bin files in the GC folder in the User folder "
            "to use the most recent free DSP ROM, or replace them with good dumps from a real "
            "GameCube/Wii.\n\n"
            "Would you like to stop now to fix the problem?\n"
            "If you select \"No\", audio might be garbled."))
    {
      return false;
    }
  }

  return true;
}

SDSP::SDSP(DSPCore& core) : m_dsp_core{core}
{
}

SDSP::~SDSP() = default;

bool SDSP::Initialize(const DSPInitOptions& opts)
{
  m_step_counter = 0;
  /* the ARAM, through the DSP manager */
  dsp_accel_init(&m_accelerator, &Core::System::GetInstance().GetDSP(), DSP_ACCEL_LLE, this);

  irom = static_cast<u16*>(common_allocate_memory_pages(DSP_IROM_BYTE_SIZE));
  iram = static_cast<u16*>(common_allocate_memory_pages(DSP_IRAM_BYTE_SIZE));
  dram = static_cast<u16*>(common_allocate_memory_pages(DSP_DRAM_BYTE_SIZE));
  coef = static_cast<u16*>(common_allocate_memory_pages(DSP_COEF_BYTE_SIZE));

  std::memcpy(irom, opts.irom_contents, DSP_IROM_BYTE_SIZE);
  std::memcpy(coef, opts.coef_contents, DSP_COEF_BYTE_SIZE);

  // Try to load real ROM contents.
  if (!VerifyRoms(*this))
  {
    FreeMemoryPages();
    return false;
  }

  std::memset(&r, 0, sizeof(r));

  std::ranges::fill(reg_stack_ptrs, 0);

  for (auto& stack : reg_stacks)
    std::ranges::fill(stack, 0);

  // Fill IRAM with HALT opcodes.
  std::ranges::fill_n(iram, DSP_IRAM_SIZE, 0x0021);

  // Just zero out DRAM.
  std::ranges::fill_n(dram, DSP_DRAM_SIZE, 0);

  // Copied from a real console after the custom UCode has been loaded.
  // These are the indexing wrapping registers.
  std::ranges::fill(r.wr, 0xffff);

  r.sr |= SR_INT_ENABLE;
  r.sr |= SR_EXT_INT_ENABLE;

  control_reg = CR_INIT | CR_HALT;
  InitializeIFX();
  // Mostly keep IRAM write protected. We unprotect only when DMA-ing
  // in new ucodes.
  common_write_protect_memory(iram, DSP_IRAM_BYTE_SIZE, false);
  return true;
}

void SDSP::Reset()
{
  pc = DSP_RESET_VECTOR;
  std::ranges::fill(r.wr, 0xffff);
}

void SDSP::Shutdown()
{
  FreeMemoryPages();
}

void SDSP::FreeMemoryPages()
{
  common_free_memory_pages(irom, DSP_IROM_BYTE_SIZE);
  common_free_memory_pages(iram, DSP_IRAM_BYTE_SIZE);
  common_free_memory_pages(dram, DSP_DRAM_BYTE_SIZE);
  common_free_memory_pages(coef, DSP_COEF_BYTE_SIZE);
  irom = nullptr;
  iram = nullptr;
  dram = nullptr;
  coef = nullptr;
}

void SDSP::SetException(ExceptionType exception)
{
  exceptions |= 1 << static_cast<std::underlying_type_t<ExceptionType>>(exception);
}

void SDSP::SetExternalInterrupt(bool val)
{
  retro_atomic_store_release_int(&external_interrupt_waiting, val ? 1 : 0);
}

void SDSP::CheckExternalInterrupt()
{
  if ((control_reg & CR_EXTERNAL_INT) == 0 || !IsSRFlagSet(SR_EXT_INT_ENABLE))
    return;

  // Signal the SPU about new mail
  SetException(ExceptionType::ExternalInterrupt);

  control_reg &= ~CR_EXTERNAL_INT;
}

bool SDSP::CheckExceptions()
{
  // Early out to skip the loop in the common case.
  if (exceptions == 0)
    return false;

  for (int i = 7; i > 0; i--)
  {
    // Seems exp int are not masked by sr_int_enable
    if ((exceptions & (1U << i)) != 0)
    {
      if (IsSRFlagSet(SR_INT_ENABLE) || i == static_cast<int>(ExceptionType::ExternalInterrupt))
      {
        // store pc and sr until RTI
        StoreStack(StackRegister::Call, pc);
        StoreStack(StackRegister::Data, r.sr);

        pc = static_cast<u16>(i * 2);
        exceptions &= ~(1 << i);
        if (i == 7)
          r.sr &= ~SR_EXT_INT_ENABLE;
        else
          r.sr &= ~SR_INT_ENABLE;
        return true;
      }
      else
      {
#if defined(_DEBUG) || defined(DEBUGFAST)
        ERROR_LOG(DSPLLE, "Firing exception %d failed", static_cast<int>(i));
#endif
      }
    }
  }

  return false;
}

u16 SDSP::ReadRegister(size_t reg) const
{
  switch (reg)
  {
  case DSP_REG_AR0:
  case DSP_REG_AR1:
  case DSP_REG_AR2:
  case DSP_REG_AR3:
    return r.ar[reg - DSP_REG_AR0];
  case DSP_REG_IX0:
  case DSP_REG_IX1:
  case DSP_REG_IX2:
  case DSP_REG_IX3:
    return r.ix[reg - DSP_REG_IX0];
  case DSP_REG_WR0:
  case DSP_REG_WR1:
  case DSP_REG_WR2:
  case DSP_REG_WR3:
    return r.wr[reg - DSP_REG_WR0];
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    return r.st[reg - DSP_REG_ST0];
  case DSP_REG_ACH0:
  case DSP_REG_ACH1:
    return r.ac[reg - DSP_REG_ACH0].h;
  case DSP_REG_CR:
    return r.cr;
  case DSP_REG_SR:
    return r.sr;
  case DSP_REG_PRODL:
    return r.prod.l;
  case DSP_REG_PRODM:
    return r.prod.m;
  case DSP_REG_PRODH:
    return r.prod.h;
  case DSP_REG_PRODM2:
    return r.prod.m2;
  case DSP_REG_AXL0:
  case DSP_REG_AXL1:
    return r.ax[reg - DSP_REG_AXL0].l;
  case DSP_REG_AXH0:
  case DSP_REG_AXH1:
    return r.ax[reg - DSP_REG_AXH0].h;
  case DSP_REG_ACL0:
  case DSP_REG_ACL1:
    return r.ac[reg - DSP_REG_ACL0].l;
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
    return r.ac[reg - DSP_REG_ACM0].m;
  default:
    ASSERT_MSG(DSPLLE, 0, "cannot happen");
    return 0;
  }
}

void SDSP::WriteRegister(size_t reg, u16 val)
{
  switch (reg)
  {
  case DSP_REG_AR0:
  case DSP_REG_AR1:
  case DSP_REG_AR2:
  case DSP_REG_AR3:
    r.ar[reg - DSP_REG_AR0] = val;
    break;
  case DSP_REG_IX0:
  case DSP_REG_IX1:
  case DSP_REG_IX2:
  case DSP_REG_IX3:
    r.ix[reg - DSP_REG_IX0] = val;
    break;
  case DSP_REG_WR0:
  case DSP_REG_WR1:
  case DSP_REG_WR2:
  case DSP_REG_WR3:
    r.wr[reg - DSP_REG_WR0] = val;
    break;
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    r.st[reg - DSP_REG_ST0] = val;
    break;
  case DSP_REG_ACH0:
  case DSP_REG_ACH1:
    r.ac[reg - DSP_REG_ACH0].h = val;
    break;
  case DSP_REG_CR:
    r.cr = val;
    break;
  case DSP_REG_SR:
    r.sr = val;
    break;
  case DSP_REG_PRODL:
    r.prod.l = val;
    break;
  case DSP_REG_PRODM:
    r.prod.m = val;
    break;
  case DSP_REG_PRODH:
    r.prod.h = val;
    break;
  case DSP_REG_PRODM2:
    r.prod.m2 = val;
    break;
  case DSP_REG_AXL0:
  case DSP_REG_AXL1:
    r.ax[reg - DSP_REG_AXL0].l = val;
    break;
  case DSP_REG_AXH0:
  case DSP_REG_AXH1:
    r.ax[reg - DSP_REG_AXH0].h = val;
    break;
  case DSP_REG_ACL0:
  case DSP_REG_ACL1:
    r.ac[reg - DSP_REG_ACL0].l = val;
    break;
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
    r.ac[reg - DSP_REG_ACM0].m = val;
    break;
  }
}

void SDSP::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, r);
  POINTER_WRAP_DO(p, pc);
  POINTER_WRAP_DO(p, control_reg);
  POINTER_WRAP_DO(p, control_reg_init_code_clear_time);
  POINTER_WRAP_DO(p, reg_stack_ptrs);
  POINTER_WRAP_DO(p, exceptions);
  pointer_wrap_do_atomic_int(p, &external_interrupt_waiting);

  for (auto& stack : reg_stacks)
  {
    POINTER_WRAP_DO(p, stack);
  }

  POINTER_WRAP_DO(p, m_step_counter);
  pointer_wrap_do(p, m_ifx_regs, sizeof(m_ifx_regs));
  dsp_accel_do_state(&m_accelerator, p);
  pointer_wrap_do_atomic_int(p, &m_mailbox[0]);
  pointer_wrap_do_atomic_int(p, &m_mailbox[1]);
  common_unwrite_protect_memory(iram, DSP_IRAM_BYTE_SIZE, false);
  pointer_wrap_do(p, iram, DSP_IRAM_SIZE * sizeof(*iram));
  common_write_protect_memory(iram, DSP_IRAM_BYTE_SIZE, false);
  // TODO: This uses the wrong endianness (producing bad disassembly)
  // and a bogus byte count (producing bad hashes)
  if (pointer_wrap_is_read(p))
    Host::CodeLoaded(m_dsp_core, reinterpret_cast<const u8*>(iram), DSP_IRAM_BYTE_SIZE);
  pointer_wrap_do(p, dram, DSP_DRAM_SIZE * sizeof(*dram));
}

DSPCore::DSPCore() : m_dsp{*this}
{
  dspint_init(&m_dsp_interpreter, this);
}

DSPCore::~DSPCore()
{
  common_pcap_close(&m_dsp_cap);
}

bool DSPCore::Initialize(const DSPInitOptions& opts)
{
  if (!m_dsp.Initialize(opts))
    return false;

  // Initialize JIT, if necessary
#if defined(_M_X86_64)
  if (opts.core_type == DSPInitOptions::CoreType::JIT64)
    m_dsp_jit = new JIT::x64::DSPEmitter(*this);
#endif

  if (!opts.capture_path.empty())
    common_pcap_open(&m_dsp_cap, opts.capture_path.c_str(), COMMON_PCAP_LINK_USER);

  m_core_state = State::Running;
  return true;
}

void DSPCore::Shutdown()
{
  if (m_core_state == State::Stopped)
    return;

  m_core_state = State::Stopped;

#if defined(_M_X86_64)
  delete m_dsp_jit;
#endif
  m_dsp_jit = nullptr;
  m_dsp.Shutdown();
  common_pcap_close(&m_dsp_cap);
}

// Delegate to JIT or interpreter as appropriate.
int DSPCore::RunCycles(int cycles)
{
  // One raised while the DSP had it masked waits until the DSP takes it.
  if ((m_dsp.control_reg & (CR_EXTERNAL_INT | CR_HALT)) == CR_EXTERNAL_INT)
  {
    m_dsp.CheckExternalInterrupt();
    m_dsp.CheckExceptions();
  }

#if defined(_M_X86_64)
  if (m_dsp_jit)
    return m_dsp_jit->RunCycles(static_cast<u16>(cycles));
#endif

  while (cycles > 0)
  {
    if (m_core_state == State::Running)
      cycles = dspint_run_cycles(&m_dsp_interpreter, cycles);
  }
  return cycles;
}

void DSPCore::Reset()
{
  m_dsp.Reset();
  dsp_analyzer_analyze(m_dsp.GetAnalyzer(), m_dsp.iram, m_dsp.irom, m_dsp.pc);
}

void DSPCore::ClearIRAM()
{
#if defined(_M_X86_64)
  if (m_dsp_jit)
    m_dsp_jit->ClearIRAM();
#endif
}

void DSPCore::SetException(ExceptionType exception)
{
  m_dsp.SetException(exception);
}

void DSPCore::SetExternalInterrupt(bool val)
{
  m_dsp.SetExternalInterrupt(val);
}

void DSPCore::CheckExternalInterrupt()
{
  m_dsp.CheckExternalInterrupt();
}

bool DSPCore::CheckExceptions()
{
  return m_dsp.CheckExceptions();
}

u16 DSPCore::ReadRegister(size_t reg) const
{
  return m_dsp.ReadRegister(reg);
}

void DSPCore::WriteRegister(size_t reg, u16 val)
{
  m_dsp.WriteRegister(reg, val);
}

u32 DSPCore::PeekMailbox(Mailbox mailbox) const
{
  return m_dsp.PeekMailbox(mailbox);
}

u16 DSPCore::ReadMailboxLow(Mailbox mailbox)
{
  return m_dsp.ReadMailboxLow(mailbox);
}

u16 DSPCore::ReadMailboxHigh(Mailbox mailbox)
{
  return m_dsp.ReadMailboxHigh(mailbox);
}

void DSPCore::WriteMailboxLow(Mailbox mailbox, u16 value)
{
  m_dsp.WriteMailboxLow(mailbox, value);
}

void DSPCore::WriteMailboxHigh(Mailbox mailbox, u16 value)
{
  m_dsp.WriteMailboxHigh(mailbox, value);
}

void DSPCore::LogIFXRead(u16 address, u16 read_value)
{
  if (m_dsp_cap.fp)
    dsp_capture_ifx_access(&m_dsp_cap, true, address, read_value);
}

void DSPCore::LogIFXWrite(u16 address, u16 written_value)
{
  if (m_dsp_cap.fp)
    dsp_capture_ifx_access(&m_dsp_cap, false, address, written_value);
}

void DSPCore::LogDMA(u16 control, u32 gc_address, u16 dsp_address, u16 length, const u8* data)
{
  if (m_dsp_cap.fp)
    dsp_capture_dma(&m_dsp_cap, control, gc_address, dsp_address, length, data);
}

bool DSPCore::IsJITCreated() const
{
  return m_dsp_jit != nullptr;
}

void DSPCore::DoState(pointer_wrap_t* p)
{
  m_dsp.DoState(p);

#if defined(_M_X86_64)
  if (m_dsp_jit)
    m_dsp_jit->DoState(p);
#endif
}
}  // namespace DSP

/* The core for C: a dsp_core_t is a DSP::DSPCore */
static DSP::DSPCore* dsp_core_cpp(dsp_core_t* core)
{
  return reinterpret_cast<DSP::DSPCore*>(core);
}

static DSP::Mailbox dsp_core_mailbox(bool cpu_mailbox)
{
  return cpu_mailbox ? DSP::Mailbox::CPU : DSP::Mailbox::DSP;
}

dsp_core_t* dsp_core_new(void)
{
  return reinterpret_cast<dsp_core_t*>(new (std::nothrow) DSP::DSPCore());
}

void dsp_core_delete(dsp_core_t* core)
{
  delete dsp_core_cpp(core);
}

void dsp_core_shutdown(dsp_core_t* core)
{
  dsp_core_cpp(core)->Shutdown();
}

void dsp_core_reset(dsp_core_t* core)
{
  dsp_core_cpp(core)->Reset();
}

bool dsp_core_is_jit_created(const dsp_core_t* core)
{
  return reinterpret_cast<const DSP::DSPCore*>(core)->IsJITCreated();
}

int dsp_core_run_cycles(dsp_core_t* core, int cycles)
{
  return dsp_core_cpp(core)->RunCycles(cycles);
}

int dsp_core_run_cycles_thread(dsp_core_t* core, int cycles)
{
  return DSP::dspint_run_cycles_thread(dsp_core_cpp(core)->GetInterpreter(), cycles);
}

void dsp_core_set_external_interrupt(dsp_core_t* core, bool val)
{
  dsp_core_cpp(core)->SetExternalInterrupt(val);
}

void dsp_core_check_external_interrupt(dsp_core_t* core)
{
  dsp_core_cpp(core)->CheckExternalInterrupt();
}

bool dsp_core_check_exceptions(dsp_core_t* core)
{
  return dsp_core_cpp(core)->CheckExceptions();
}

u32 dsp_core_peek_mailbox(const dsp_core_t* core, bool cpu_mailbox)
{
  return reinterpret_cast<const DSP::DSPCore*>(core)->PeekMailbox(dsp_core_mailbox(cpu_mailbox));
}

u16 dsp_core_read_mailbox_high(dsp_core_t* core, bool cpu_mailbox)
{
  return dsp_core_cpp(core)->ReadMailboxHigh(dsp_core_mailbox(cpu_mailbox));
}

u16 dsp_core_read_mailbox_low(dsp_core_t* core, bool cpu_mailbox)
{
  return dsp_core_cpp(core)->ReadMailboxLow(dsp_core_mailbox(cpu_mailbox));
}

void dsp_core_write_mailbox_high(dsp_core_t* core, bool cpu_mailbox, u16 value)
{
  dsp_core_cpp(core)->WriteMailboxHigh(dsp_core_mailbox(cpu_mailbox), value);
}

void dsp_core_write_mailbox_low(dsp_core_t* core, bool cpu_mailbox, u16 value)
{
  dsp_core_cpp(core)->WriteMailboxLow(dsp_core_mailbox(cpu_mailbox), value);
}

u16 dsp_core_read_control_register(dsp_core_t* core)
{
  return DSP::dspint_read_control_register(dsp_core_cpp(core)->GetInterpreter());
}

void dsp_core_write_control_register(dsp_core_t* core, u16 value)
{
  DSP::dspint_write_control_register(dsp_core_cpp(core)->GetInterpreter(), value);
}

void dsp_sdsp_set_exception(void* dsp, int type)
{
  static_cast<DSP::SDSP*>(dsp)->SetException(static_cast<DSP::ExceptionType>(type));
}

/* The accelerator's (DSPAccelerator.h) */
void dsp_accel_do_state(dsp_accelerator_t* acc, pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, acc->start_address);
  POINTER_WRAP_DO(p, acc->end_address);
  POINTER_WRAP_DO(p, acc->current_address);
  POINTER_WRAP_DO(p, acc->sample_format);
  POINTER_WRAP_DO(p, acc->yn1);
  POINTER_WRAP_DO(p, acc->yn2);
  POINTER_WRAP_DO(p, acc->pred_scale);
  pointer_wrap_do_bool(p, &acc->reads_stopped);
}
