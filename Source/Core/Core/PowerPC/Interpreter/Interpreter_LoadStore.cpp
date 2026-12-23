// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

static u32 Helper_Get_EA(const PowerPC::PowerPCState& ppcs, const UGeckoInstruction inst)
{
  return inst.RA ? (ppcs.gpr[inst.RA] + u32(inst.SIMM_16)) : u32(inst.SIMM_16);
}

static u32 Helper_Get_EA_U(const PowerPC::PowerPCState& ppcs, const UGeckoInstruction inst)
{
  return (ppcs.gpr[inst.RA] + u32(inst.SIMM_16));
}

static u32 Helper_Get_EA_X(const PowerPC::PowerPCState& ppcs, const UGeckoInstruction inst)
{
  return inst.RA ? (ppcs.gpr[inst.RA] + ppcs.gpr[inst.RB]) : ppcs.gpr[inst.RB];
}

static u32 Helper_Get_EA_UX(const PowerPC::PowerPCState& ppcs, const UGeckoInstruction inst)
{
  return (ppcs.gpr[inst.RA] + ppcs.gpr[inst.RB]);
}

void interp_lbz(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = mmu_read_u8(interpreter->mmu, Helper_Get_EA(ppc_state, inst));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
    ppc_state.gpr[inst.RD] = temp;
}

void interp_lbzu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);
  const u32 temp = mmu_read_u8(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lfd(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u64 temp = mmu_read_u64(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
    ppc_state.ps[inst.FD].SetPS0(temp);
}

void interp_lfdu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u64 temp = mmu_read_u64(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.ps[inst.FD].SetPS0(temp);
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lfdux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u64 temp = mmu_read_u64(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.ps[inst.FD].SetPS0(temp);
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lfdx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u64 temp = mmu_read_u64(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
    ppc_state.ps[inst.FD].SetPS0(temp);
}

void interp_lfs(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    const u64 value = ConvertToDouble(temp);
    ppc_state.ps[inst.FD].Fill(value);
  }
}

void interp_lfsu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    const u64 value = ConvertToDouble(temp);
    ppc_state.ps[inst.FD].Fill(value);
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lfsux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    const u64 value = ConvertToDouble(temp);
    ppc_state.ps[inst.FD].Fill(value);
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lfsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    const u64 value = ConvertToDouble(temp);
    ppc_state.ps[inst.FD].Fill(value);
  }
}

void interp_lha(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = u32(s32(s16(mmu_read_u16(interpreter->mmu, Helper_Get_EA(ppc_state, inst)))));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lhau(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);
  const u32 temp = u32(s32(s16(mmu_read_u16(interpreter->mmu, address))));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lhz(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = mmu_read_u16(interpreter->mmu, Helper_Get_EA(ppc_state, inst));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lhzu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);
  const u32 temp = mmu_read_u16(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

// FIXME: lmw should do a total rollback if a DSI occurs
void interp_lmw(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0 || ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  for (u32 i = inst.RD; i <= 31; i++, address += 4)
  {
    const u32 temp_reg = mmu_read_u32(interpreter->mmu, address);

    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
    {
      PanicAlert("DSI exception in lmw");
      NOTICE_LOG(POWERPC, "DSI exception in lmw");
      return;
    }
    else
    {
      ppc_state.gpr[i] = temp_reg;
    }
  }
}

// FIXME: stmw should do a total rollback if a DSI occurs
void interp_stmw(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0 || ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  for (u32 i = inst.RS; i <= 31; i++, address += 4)
  {
    mmu_write_u32(interpreter->mmu, ppc_state.gpr[i], address);
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
    {
      PanicAlert("DSI exception in stmw");
      NOTICE_LOG(POWERPC, "DSI exception in stmw");
      return;
    }
  }
}

void interp_lwz(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA(ppc_state, inst);
  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lwzu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);
  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stb(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u8(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA(ppc_state, inst));
}

void interp_stbu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  mmu_write_u8(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stfd(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u64(interpreter->mmu, ppc_state.ps[inst.FS].PS0AsU64(), address);
}

void interp_stfdu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u64(interpreter->mmu, ppc_state.ps[inst.FS].PS0AsU64(), address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stfs(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u32(interpreter->mmu, ConvertToSingle(ppc_state.ps[inst.FS].PS0AsU64()), address);
}

void interp_stfsu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u32(interpreter->mmu, ConvertToSingle(ppc_state.ps[inst.FS].PS0AsU64()), address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_sth(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u16(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA(ppc_state, inst));
}

void interp_sthu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  mmu_write_u16(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stw(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA(ppc_state, inst));
}

void interp_stwu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_U(ppc_state, inst);

  mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_dcba(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ASSERT_MSG(POWERPC, 0, "dcba - Not implemented - not a Gekko instruction");
}

void interp_dcbf(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);
  if (!ppc_state.m_enable_dcache)
  {
    // Invalidate the JIT cache here as a heuristic to compensate for
    // the lack of precise L1 icache emulation in the JIT. (Portable software
    // should use icbi consistently, but games aren't portable.)
    jiti_invalidate_icache_line(interpreter->system->GetJitInterface(), address);
    return;
  }

  mmu_flush_dcache_line(interpreter->mmu, address);
}

void interp_dcbi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (ppc_state.msr.PR)
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::PrivilegedInstruction);
    return;
  }

  const u32 address = Helper_Get_EA_X(ppc_state, inst);
  if (!ppc_state.m_enable_dcache)
  {
    // Invalidate the JIT cache here as a heuristic to compensate for
    // the lack of precise L1 icache emulation in the JIT. (Portable software
    // should use icbi consistently, but games aren't portable.)
    jiti_invalidate_icache_line(interpreter->system->GetJitInterface(), address);
    return;
  }

  mmu_invalidate_dcache_line(interpreter->mmu, address);
}

void interp_dcbst(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);
  if (!ppc_state.m_enable_dcache)
  {
    // Invalidate the JIT cache here as a heuristic to compensate for
    // the lack of precise L1 icache emulation in the JIT. (Portable software
    // should use icbi consistently, but games aren't portable.)
    jiti_invalidate_icache_line(interpreter->system->GetJitInterface(), address);
    return;
  }

  mmu_store_dcache_line(interpreter->mmu, address);
}

// These instructions hint that it might be optimal to prefetch the specified cache line into the
// data cache. But the CPU is never guaranteed to do this fetch, and in practice it's not more
// performant to emulate it.

void interp_dcbt(interpreter_t* interpreter, UGeckoInstruction inst)
{
}

void interp_dcbtst(interpreter_t* interpreter, UGeckoInstruction inst)
{
}

void interp_dcbz(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 dcbz_addr = Helper_Get_EA_X(ppc_state, inst);

  if (!HID0(ppc_state).DCE)
  {
    GenerateAlignmentException(ppc_state, dcbz_addr);
    return;
  }

  if (!ppc_state.m_enable_dcache)
  {
    // Hack to stop dcbz/dcbi over low MEM1 trashing memory. This is not needed if data cache
    // emulation is enabled.
    if ((dcbz_addr < 0x80008000) && (dcbz_addr >= 0x80000000) &&
        config_get_bool(&Config::MAIN_LOW_DCBZ_HACK))
    {
      return;
    }
  }

  mmu_clear_dcache_line(interpreter->mmu, dcbz_addr & (~31));
}

void interp_dcbz_l(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (!HID2(ppc_state).LCE)
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::IllegalInstruction);
    return;
  }

  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if (!HID0(ppc_state).DCE)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_clear_dcache_line(interpreter->mmu, address & (~31));
}

// eciwx/ecowx technically should access the specified device
// We just do it instantly from ppc...and hey, it works! :D
void interp_eciwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 EA = Helper_Get_EA_X(ppc_state, inst);

  if ((ppc_state.spr[SPR_EAR] & 0x80000000) == 0)
  {
    GenerateDSIException(ppc_state, EA);
    return;
  }

  if ((EA & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  ppc_state.gpr[inst.RD] = mmu_read_u32(interpreter->mmu, EA);
}

void interp_ecowx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 EA = Helper_Get_EA_X(ppc_state, inst);

  if ((ppc_state.spr[SPR_EAR] & 0x80000000) == 0)
  {
    GenerateDSIException(ppc_state, EA);
    return;
  }

  if ((EA & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], EA);
}

void interp_eieio(interpreter_t* interpreter, UGeckoInstruction inst)
{
  // Basically ensures that loads/stores before this instruction
  // have completed (in order) before executing the next op.
  // Prevents real ppc from "smartly" reordering loads/stores
  // But (at least in interpreter) we do everything realtime anyways.
}

void interp_icbi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  // TODO: Raise DSI if translation fails (except for direct-store segments).
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);
  auto& memory = interpreter->system->GetMemory();
  jit_interface_t* const jit_interface = interpreter->system->GetJitInterface();
  ppc_icache_invalidate(&ppc_state.iCache, memory, jit_interface, address);
}

void interp_lbzux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);
  const u32 temp = mmu_read_u8(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lbzx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = mmu_read_u8(interpreter->mmu, Helper_Get_EA_X(ppc_state, inst));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lhaux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);
  const s32 temp = s32{s16(mmu_read_u16(interpreter->mmu, address))};

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = u32(temp);
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lhax(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 temp = s32{s16(mmu_read_u16(interpreter->mmu, Helper_Get_EA_X(ppc_state, inst)))};

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = u32(temp);
  }
}

void interp_lhbrx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = common_swap16(mmu_read_u16(interpreter->mmu, Helper_Get_EA_X(ppc_state, inst)));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lhzux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);
  const u32 temp = mmu_read_u16(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lhzx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = mmu_read_u16(interpreter->mmu, Helper_Get_EA_X(ppc_state, inst));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

// FIXME: Should rollback if a DSI occurs
void interp_lswx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  u32 EA = Helper_Get_EA_X(ppc_state, inst);

  if (ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  // Confirmed by hardware test that the zero case doesn't zero gpr[r]
  for (u32 n = 0; n < static_cast<u8>(ppc_state.xer_stringctrl); n++)
  {
    const u32 reg = (inst.RD + (n >> 2)) & 0x1f;
    const u32 offset = (n & 3) << 3;

    if ((n & 0b11) == 0)
      ppc_state.gpr[reg] = 0;

    const u32 temp_value = mmu_read_u8(interpreter->mmu, EA) << (24 - offset);
    // Not64 (Homebrew N64 Emulator for Wii) triggers the following case.
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
    {
      NOTICE_LOG(POWERPC, "DSI exception in lswx");
      return;
    }
    ppc_state.gpr[reg] |= temp_value;

    EA++;
  }
}

void interp_lwbrx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 temp = common_swap32(mmu_read_u32(interpreter->mmu, Helper_Get_EA_X(ppc_state, inst)));

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_lwzux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);
  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_lwzx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);
  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
  }
}

void interp_stbux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  mmu_write_u8(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stbx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u8(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA_X(ppc_state, inst));
}

void interp_stfdux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u64(interpreter->mmu, ppc_state.ps[inst.FS].PS0AsU64(), address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stfdx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u64(interpreter->mmu, ppc_state.ps[inst.FS].PS0AsU64(), address);
}

// Stores Floating points into Integers indeXed
void interp_stfiwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u32(interpreter->mmu, ppc_state.ps[inst.FS].PS0AsU32(), address);
}

void interp_stfsux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u32(interpreter->mmu, ConvertToSingle(ppc_state.ps[inst.FS].PS0AsU64()), address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stfsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  mmu_write_u32(interpreter->mmu, ConvertToSingle(ppc_state.ps[inst.FS].PS0AsU64()), address);
}

void interp_sthbrx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u16_swap(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA_X(ppc_state, inst));
}

void interp_sthux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  mmu_write_u16(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_sthx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  mmu_write_u16(interpreter->mmu, ppc_state.gpr[inst.RS], Helper_Get_EA_X(ppc_state, inst));
}

// lswi - bizarro string instruction
// FIXME: Should rollback if a DSI occurs
void interp_lswi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  u32 EA = 0;
  if (inst.RA != 0)
    EA = ppc_state.gpr[inst.RA];

  if (ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  u32 n = 32;
  if (inst.NB != 0)
    n = inst.NB;

  u32 r = u32{inst.RD} - 1;
  u32 i = 0;
  while (n > 0)
  {
    if (i == 0)
    {
      r++;
      r &= 31;
      ppc_state.gpr[r] = 0;
    }

    const u32 temp_value = mmu_read_u8(interpreter->mmu, EA) << (24 - i);
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
    {
      PanicAlert("DSI exception in lsw.");
      return;
    }

    ppc_state.gpr[r] |= temp_value;

    i += 8;
    if (i == 32)
      i = 0;
    EA++;
    n--;
  }
}

void interp_stswi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  u32 EA = 0;
  if (inst.RA != 0)
    EA = ppc_state.gpr[inst.RA];

  if (ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  interp_helper_store_string(interpreter, EA, inst.NB == 0 ? 32 : inst.NB, inst.RS);
}

void interp_stswx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 EA = Helper_Get_EA_X(ppc_state, inst);

  if (ppc_state.msr.LE)
  {
    GenerateAlignmentException(ppc_state, EA);
    return;
  }

  interp_helper_store_string(interpreter, EA, u8(ppc_state.xer_stringctrl), inst.RS);
}

void interp_helper_store_string(interpreter_t* interpreter, const u32 EA, u32 n, u32 r)
{
  // Helper for stswi/stswx, the oddball store string instructions.
  //
  // If we ask the MMU code to write to uncached memory and the start or end address isn't divisible
  // by 4, it results in surrounding bytes getting overwritten. stswi/stswx should never trigger
  // this behavior, so we need to be careful to only use 32-bit writes with proper alignment here.
  //
  // TODO: How should DSI exceptions in the middle of the instruction be handled?

  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;

  const u32 misalignment_bytes = EA & 3;
  const u32 misalignment_bits = misalignment_bytes * 8;

  u32 current_address = EA & ~3;
  u64 current_value = 0;
  if (misalignment_bytes != 0)
  {
    // Handle misalignment at start
    current_value = mmu_read_u32(interpreter->mmu, current_address);
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
      return;
    current_value <<= misalignment_bits;
    current_value &= 0xFFFF'FFFF'0000'0000;
    n += misalignment_bytes;
  }

  while (n >= 4)
  {
    current_value |= ppc_state.gpr[r];
    mmu_write_u32(interpreter->mmu, static_cast<u32>(current_value >> misalignment_bits),
                  current_address);
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
      return;

    current_value <<= 32;
    current_address += 4;
    n -= 4;
    r = (r + 1) & 0x1f;  // wrap
  }

  if (n != 0)
  {
    // Handle misalignment at end
    if (n > misalignment_bytes)
    {
      current_value |= ppc_state.gpr[r];
      current_value <<= (n - misalignment_bytes) * 8;
    }
    else
    {
      current_value >>= (misalignment_bytes - n) * 8;
    }
    current_value &= 0xFFFF'FFFF'0000'0000;
    current_value |= (mmu_read_u32(interpreter->mmu, current_address) << (n * 8)) & 0xFFFF'FFFF;
    if ((ppc_state.Exceptions & EXCEPTION_DSI) != 0)
      return;
    mmu_write_u32(interpreter->mmu, static_cast<u32>(current_value >> (n * 8)), current_address);
  }
}

void interp_stwbrx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  mmu_write_u32_swap(interpreter->mmu, ppc_state.gpr[inst.RS], address);
}

// The following two instructions are for SMP communications. On a single
// CPU, they cannot fail unless an interrupt happens in between.

void interp_lwarx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  const u32 temp = mmu_read_u32(interpreter->mmu, address);

  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RD] = temp;
    ppc_state.reserve = true;
    ppc_state.reserve_address = address;
  }
}

// Stores Word Conditional indeXed
void interp_stwcxd(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  if ((address & 0b11) != 0)
  {
    GenerateAlignmentException(ppc_state, address);
    return;
  }

  if (ppc_state.reserve)
  {
    if (address == ppc_state.reserve_address)
    {
      mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], address);
      if (!(ppc_state.Exceptions & EXCEPTION_DSI))
      {
        ppc_state.reserve = false;
        ppc_state.cr.SetField(0, 2 | ppc_state.GetXER_SO());
        return;
      }
    }
  }

  ppc_state.cr.SetField(0, ppc_state.GetXER_SO());
}

void interp_stwux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_UX(ppc_state, inst);

  mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], address);
  if (!(ppc_state.Exceptions & EXCEPTION_DSI))
  {
    ppc_state.gpr[inst.RA] = address;
  }
}

void interp_stwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 address = Helper_Get_EA_X(ppc_state, inst);

  mmu_write_u32(interpreter->mmu, ppc_state.gpr[inst.RS], address);
}

void interp_sync(interpreter_t* interpreter, UGeckoInstruction inst)
{
  // ignored
}

void interp_tlbie(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (ppc_state.msr.PR)
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::PrivilegedInstruction);
    return;
  }

  // Invalidate TLB entry
  const u32 address = ppc_state.gpr[inst.RB];

  mmu_invalidate_tlb_entry(interpreter->mmu, address);
}

void interp_tlbsync(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (ppc_state.msr.PR)
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::PrivilegedInstruction);
  }

  // Ignored
}
