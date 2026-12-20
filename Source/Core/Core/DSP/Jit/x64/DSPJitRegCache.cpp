// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/Jit/x64/DSPJitRegCache.h"

#include <cinttypes>
#include <cstddef>
#include <utility>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/Jit/x64/DSPEmitter.h"


namespace DSP::JIT::x64
{
// Ordered in order of preferred use.
// Not all of these are actually available
static const X64Reg s_allocation_order[15] = {R8,  R9,  R10, R11, R12, R13, R14, R15,
                                              RSI, RDI, RBX, RCX, RDX, RAX, RBP};

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
#endif
static x64_oparg_t GetRegisterPointer(size_t reg)
{
  switch (reg)
  {
  case DSP_REG_AR0:
  case DSP_REG_AR1:
  case DSP_REG_AR2:
  case DSP_REG_AR3:
    return common_x64_mdisp(
        R15, static_cast<int>(offsetof(SDSP, r.ar) + sizeof(SDSP::r.ar[0]) * (reg - DSP_REG_AR0)));
  case DSP_REG_IX0:
  case DSP_REG_IX1:
  case DSP_REG_IX2:
  case DSP_REG_IX3:
    return common_x64_mdisp(
        R15, static_cast<int>(offsetof(SDSP, r.ix) + sizeof(SDSP::r.ix[0]) * (reg - DSP_REG_IX0)));
  case DSP_REG_WR0:
  case DSP_REG_WR1:
  case DSP_REG_WR2:
  case DSP_REG_WR3:
    return common_x64_mdisp(
        R15, static_cast<int>(offsetof(SDSP, r.wr) + sizeof(SDSP::r.wr[0]) * (reg - DSP_REG_WR0)));
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    return common_x64_mdisp(
        R15, static_cast<int>(offsetof(SDSP, r.st) + sizeof(SDSP::r.st[0]) * (reg - DSP_REG_ST0)));
  case DSP_REG_ACH0:
  case DSP_REG_ACH1:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ac[0].h) +
                                                  sizeof(SDSP::r.ac[0]) * (reg - DSP_REG_ACH0)));
  case DSP_REG_CR:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.cr)));
  case DSP_REG_SR:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.sr)));
  case DSP_REG_PRODL:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.prod.l)));
  case DSP_REG_PRODM:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.prod.m)));
  case DSP_REG_PRODH:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.prod.h)));
  case DSP_REG_PRODM2:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.prod.m2)));
  case DSP_REG_AXL0:
  case DSP_REG_AXL1:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ax[0].l) +
                                                  sizeof(SDSP::r.ax[0]) * (reg - DSP_REG_AXL0)));
  case DSP_REG_AXH0:
  case DSP_REG_AXH1:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ax[0].h) +
                                                  sizeof(SDSP::r.ax[0]) * (reg - DSP_REG_AXH0)));
  case DSP_REG_ACL0:
  case DSP_REG_ACL1:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ac[0].l) +
                                                  sizeof(SDSP::r.ac[0]) * (reg - DSP_REG_ACL0)));
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ac[0].m) +
                                                  sizeof(SDSP::r.ac[0]) * (reg - DSP_REG_ACM0)));
  case DSP_REG_AX0_32:
  case DSP_REG_AX1_32:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ax[0].val) +
                                                  sizeof(SDSP::r.ax[0]) * (reg - DSP_REG_AX0_32)));
  case DSP_REG_ACC0_64:
  case DSP_REG_ACC1_64:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.ac[0].val) +
                                                  sizeof(SDSP::r.ac[0]) * (reg - DSP_REG_ACC0_64)));
  case DSP_REG_PROD_64:
    return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, r.prod.val)));
  default:
    ASSERT_MSG(DSPLLE, 0, "cannot happen");
    return common_x64_m(static_cast<void*>(nullptr));
  }
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#define STATIC_REG_ACCS
// #undef STATIC_REG_ACCS

DSPJitRegCache::DSPJitRegCache(DSPEmitter& emitter) : m_emitter(emitter), m_is_temporary(false)
{
  for (X64CachedReg& xreg : m_xregs)
  {
    xreg.guest_reg = DSP_REG_STATIC;
    xreg.pushed = false;
  }

  m_xregs[RAX].guest_reg = DSP_REG_STATIC;  // reserved for MUL/DIV
  m_xregs[RDX].guest_reg = DSP_REG_STATIC;  // reserved for MUL/DIV
  m_xregs[RCX].guest_reg = DSP_REG_STATIC;  // reserved for shifts

  m_xregs[RBX].guest_reg = DSP_REG_STATIC;  // extended op backing store

  m_xregs[RSP].guest_reg = DSP_REG_STATIC;  // stack pointer

  m_xregs[RBP].guest_reg = DSP_REG_NONE;  // definitely usable in dsplle because
                                          // all external calls are protected

  m_xregs[RSI].guest_reg = DSP_REG_NONE;
  m_xregs[RDI].guest_reg = DSP_REG_NONE;

#ifdef STATIC_REG_ACCS
  m_xregs[R8].guest_reg = DSP_REG_STATIC;  // acc0
  m_xregs[R9].guest_reg = DSP_REG_STATIC;  // acc1
#else
  m_xregs[R8].guest_reg = DSP_REG_NONE;
  m_xregs[R9].guest_reg = DSP_REG_NONE;
#endif
  m_xregs[R10].guest_reg = DSP_REG_NONE;
  m_xregs[R11].guest_reg = DSP_REG_NONE;
  m_xregs[R12].guest_reg = DSP_REG_NONE;
  m_xregs[R13].guest_reg = DSP_REG_NONE;
  m_xregs[R14].guest_reg = DSP_REG_NONE;
  m_xregs[R15].guest_reg = DSP_REG_STATIC;  // reserved for SDSP pointer

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    m_regs[i].mem = GetRegisterPointer(i);
    m_regs[i].size = 0;
    m_regs[i].dirty = false;
    m_regs[i].used = false;
    m_regs[i].last_use_ctr = -1;
    m_regs[i].parentReg = DSP_REG_NONE;
    m_regs[i].shift = 0;
    m_regs[i].host_reg = INVALID_REG;
    m_regs[i].loc = m_regs[i].mem;
  }

  for (unsigned int i = 0; i < 32; i++)
  {
    m_regs[i].size = 2;
  }
// special composite registers
#ifdef STATIC_REG_ACCS
  m_regs[DSP_REG_ACC0_64].host_reg = R8;
  m_regs[DSP_REG_ACC1_64].host_reg = R9;
#endif
  for (unsigned int i = 0; i < 2; i++)
  {
    m_regs[i + DSP_REG_ACC0_64].size = 8;
    m_regs[i + DSP_REG_ACL0].parentReg = i + DSP_REG_ACC0_64;
    m_regs[i + DSP_REG_ACM0].parentReg = i + DSP_REG_ACC0_64;
    m_regs[i + DSP_REG_ACH0].parentReg = i + DSP_REG_ACC0_64;
    m_regs[i + DSP_REG_ACL0].shift = 0;
    m_regs[i + DSP_REG_ACM0].shift = 16;
    m_regs[i + DSP_REG_ACH0].shift = 32;
  }

  m_regs[DSP_REG_PROD_64].size = 8;
  m_regs[DSP_REG_PRODL].parentReg = DSP_REG_PROD_64;
  m_regs[DSP_REG_PRODM].parentReg = DSP_REG_PROD_64;
  m_regs[DSP_REG_PRODH].parentReg = DSP_REG_PROD_64;
  m_regs[DSP_REG_PRODM2].parentReg = DSP_REG_PROD_64;
  m_regs[DSP_REG_PRODL].shift = 0;
  m_regs[DSP_REG_PRODM].shift = 16;
  m_regs[DSP_REG_PRODH].shift = 32;
  m_regs[DSP_REG_PRODM2].shift = 48;

  for (unsigned int i = 0; i < 2; i++)
  {
    m_regs[i + DSP_REG_AX0_32].size = 4;
    m_regs[i + DSP_REG_AXL0].parentReg = i + DSP_REG_AX0_32;
    m_regs[i + DSP_REG_AXH0].parentReg = i + DSP_REG_AX0_32;
    m_regs[i + DSP_REG_AXL0].shift = 0;
    m_regs[i + DSP_REG_AXH0].shift = 16;
  }
}

DSPJitRegCache::DSPJitRegCache(const DSPJitRegCache& cache)
    : m_emitter(cache.m_emitter), m_is_temporary(true)
{
  for (size_t i = 0; i < NUM_REGS; i++)
    m_regs[i] = cache.m_regs[i];
  for (size_t i = 0; i < NUM_XREGS; i++)
    m_xregs[i] = cache.m_xregs[i];
}

DSPJitRegCache& DSPJitRegCache::operator=(const DSPJitRegCache& cache)
{
  ASSERT_MSG(DSPLLE, &m_emitter == &cache.m_emitter, "emitter does not match");
  ASSERT_MSG(DSPLLE, m_is_temporary, "register cache not temporary??");
  m_is_merged = false;

  for (size_t i = 0; i < NUM_XREGS; i++)
    m_xregs[i] = cache.m_xregs[i];
  for (size_t i = 0; i < NUM_REGS; i++)
    m_regs[i] = cache.m_regs[i];

  return *this;
}

DSPJitRegCache::~DSPJitRegCache()
{
  ASSERT_MSG(DSPLLE, !m_is_temporary || m_is_merged, "temporary cache not merged");
}

void DSPJitRegCache::Drop()
{
  m_is_merged = true;
}

void DSPJitRegCache::FlushRegs(DSPJitRegCache& cache, bool emit)
{
  cache.m_is_merged = true;

  // drop all guest register not used by cache
  for (size_t i = 0; i < NUM_REGS; i++)
  {
    m_regs[i].used = false;  // used is restored later
    if (common_x64_oparg_is_simple_reg(m_regs[i].loc) &&
        !common_x64_oparg_is_simple_reg(cache.m_regs[i].loc))
    {
      MovToMemory(i);
    }
  }

  // try to move guest regs in the wrong host reg to the correct one
  int movcnt;
  do
  {
    movcnt = 0;
    for (size_t i = 0; i < NUM_REGS; i++)
    {
      X64Reg simple = common_x64_oparg_get_simple_reg(m_regs[i].loc);
      X64Reg simple_cache = common_x64_oparg_get_simple_reg(cache.m_regs[i].loc);

      if (simple_cache != simple && m_xregs[simple_cache].guest_reg == DSP_REG_NONE)
      {
        MovToHostReg(i, simple_cache, true);
        movcnt++;
      }
    }
  } while (movcnt != 0);

  // free all host regs that are not used for the same guest reg
  for (size_t i = 0; i < NUM_REGS; i++)
  {
    const auto& reg = m_regs[i];
    const auto& cached_reg = cache.m_regs[i];

    if (common_x64_oparg_get_simple_reg(cached_reg.loc) !=
            common_x64_oparg_get_simple_reg(reg.loc) &&
        common_x64_oparg_is_simple_reg(reg.loc))
    {
      MovToMemory(i);
    }
  }

  // load all guest regs that are in memory and should be in host reg
  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (common_x64_oparg_is_simple_reg(cache.m_regs[i].loc))
    {
      MovToHostReg(i, common_x64_oparg_get_simple_reg(cache.m_regs[i].loc), true);
      RotateHostReg(i, cache.m_regs[i].shift, true);
    }
    else if (common_x64_oparg_is_imm(cache.m_regs[i].loc))
    {
      // TODO: Immediates?
    }

    m_regs[i].used = cache.m_regs[i].used;
    m_regs[i].dirty |= cache.m_regs[i].dirty;
    m_regs[i].last_use_ctr = cache.m_regs[i].last_use_ctr;
  }

  // sync the freely used xregs
  if (!emit)
  {
    for (size_t i = 0; i < NUM_XREGS; i++)
    {
      if (cache.m_xregs[i].guest_reg == DSP_REG_USED && m_xregs[i].guest_reg == DSP_REG_NONE)
      {
        m_xregs[i].guest_reg = DSP_REG_USED;
      }
      if (cache.m_xregs[i].guest_reg == DSP_REG_NONE && m_xregs[i].guest_reg == DSP_REG_USED)
      {
        m_xregs[i].guest_reg = DSP_REG_NONE;
      }
    }
  }

  // consistency checks
  for (size_t i = 0; i < NUM_XREGS; i++)
  {
    ASSERT_MSG(DSPLLE, m_xregs[i].guest_reg == cache.m_xregs[i].guest_reg,
               "cache and current xreg guest_reg mismatch for %" PRIu64, (u64)i);
  }

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    ASSERT_MSG(DSPLLE,
               common_x64_oparg_is_imm(m_regs[i].loc) ==
                   common_x64_oparg_is_imm(cache.m_regs[i].loc),
               "cache and current reg loc mismatch for %" PRIu64, (u64)i);
    ASSERT_MSG(DSPLLE,
               common_x64_oparg_get_simple_reg(m_regs[i].loc) ==
                   common_x64_oparg_get_simple_reg(cache.m_regs[i].loc),
               "cache and current reg loc mismatch for %" PRIu64, (u64)i);
    ASSERT_MSG(DSPLLE, m_regs[i].dirty || !cache.m_regs[i].dirty,
               "cache and current reg dirty mismatch for %" PRIu64, (u64)i);
    ASSERT_MSG(DSPLLE, m_regs[i].used == cache.m_regs[i].used,
               "cache and current reg used mismatch for %" PRIu64, (u64)i);
    ASSERT_MSG(DSPLLE, m_regs[i].shift == cache.m_regs[i].shift,
               "cache and current reg shift mismatch for %" PRIu64, (u64)i);
  }

  m_use_ctr = cache.m_use_ctr;
}

void DSPJitRegCache::FlushMemBackedRegs()
{
  // also needs to undo any dynamic changes to static allocated regs
  // this should have the same effect as
  // merge(DSPJitRegCache(emitter));

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    ASSERT_MSG(DSPLLE, !m_regs[i].used, "register %u still in use", static_cast<u32>(i));

    if (m_regs[i].used)
    {
      common_x64_int3(&m_emitter.m_code.emit);
    }

    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToHostReg(i, m_regs[i].host_reg, true);
      RotateHostReg(i, 0, true);
    }
    else if (m_regs[i].parentReg == DSP_REG_NONE)
    {
      MovToMemory(i);
    }
  }
}

void DSPJitRegCache::FlushRegs()
{
  FlushMemBackedRegs();

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToMemory(i);
    }

    ASSERT_MSG(DSPLLE, !common_x64_oparg_is_simple_reg(m_regs[i].loc),
               "register %" PRIu64 " is still a simple reg", (u64)i);
  }

  ASSERT_MSG(DSPLLE, m_xregs[RSP].guest_reg == DSP_REG_STATIC, "wrong xreg state for %u",
             std::to_underlying(RSP));
  ASSERT_MSG(DSPLLE, m_xregs[RBX].guest_reg == DSP_REG_STATIC, "wrong xreg state for %u",
             std::to_underlying(RBX));
  ASSERT_MSG(DSPLLE, m_xregs[RBP].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(RBP));
  ASSERT_MSG(DSPLLE, m_xregs[RSI].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(RSI));
  ASSERT_MSG(DSPLLE, m_xregs[RDI].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(RDI));
#ifdef STATIC_REG_ACCS
  ASSERT_MSG(DSPLLE, m_xregs[R8].guest_reg == DSP_REG_STATIC, "wrong xreg state for %u",
             std::to_underlying(R8));
  ASSERT_MSG(DSPLLE, m_xregs[R9].guest_reg == DSP_REG_STATIC, "wrong xreg state for %u",
             std::to_underlying(R9));
#else
  ASSERT_MSG(DSPLLE, m_xregs[R8].guest_reg == DSP_REG_NONE, "wrong xreg state for %d",
             static_cast<int>(std::to_underlying(R8)));
  ASSERT_MSG(DSPLLE, m_xregs[R9].guest_reg == DSP_REG_NONE, "wrong xreg state for %d",
             static_cast<int>(std::to_underlying(R9)));
#endif
  ASSERT_MSG(DSPLLE, m_xregs[R10].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(R10));
  ASSERT_MSG(DSPLLE, m_xregs[R11].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(R11));
  ASSERT_MSG(DSPLLE, m_xregs[R12].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(R12));
  ASSERT_MSG(DSPLLE, m_xregs[R13].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(R13));
  ASSERT_MSG(DSPLLE, m_xregs[R14].guest_reg == DSP_REG_NONE, "wrong xreg state for %u",
             std::to_underlying(R14));
  ASSERT_MSG(DSPLLE, m_xregs[R15].guest_reg == DSP_REG_STATIC, "wrong xreg state for %u",
             std::to_underlying(R15));

  m_use_ctr = 0;
}

void DSPJitRegCache::LoadRegs(bool emit)
{
  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToHostReg(i, m_regs[i].host_reg, emit);
    }
  }
}

void DSPJitRegCache::SaveRegs()
{
  FlushRegs();

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToMemory(i);
    }

    ASSERT_MSG(DSPLLE, !common_x64_oparg_is_simple_reg(m_regs[i].loc),
               "register %" PRIu64 " is still a simple reg", (u64)i);
  }
}

void DSPJitRegCache::PushRegs()
{
  FlushMemBackedRegs();

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToMemory(i);
    }

    ASSERT_MSG(DSPLLE, !common_x64_oparg_is_simple_reg(m_regs[i].loc),
               "register %" PRIu64 " is still a simple reg", (u64)i);
  }

  int push_count = 0;
  for (X64CachedReg& xreg : m_xregs)
  {
    if (xreg.guest_reg == DSP_REG_USED)
      push_count++;
  }

  // hardcoding alignment to 16 bytes
  if (push_count & 1)
  {
    common_x64_sub(&m_emitter.m_code.emit, 64, common_x64_r(RSP), common_x64_imm32(8));
  }

  for (size_t i = 0; i < NUM_XREGS; i++)
  {
    if (m_xregs[i].guest_reg == DSP_REG_USED)
    {
      common_x64_push_r(&m_emitter.m_code.emit, static_cast<X64Reg>(i));
      m_xregs[i].pushed = true;
      m_xregs[i].guest_reg = DSP_REG_NONE;
    }

    ASSERT_MSG(DSPLLE,
               m_xregs[i].guest_reg == DSP_REG_NONE || m_xregs[i].guest_reg == DSP_REG_STATIC,
               "register %" PRIu64 " is still used", (u64)i);
  }
}

void DSPJitRegCache::PopRegs()
{
  int push_count = 0;
  for (int i = static_cast<int>(NUM_XREGS - 1); i >= 0; i--)
  {
    if (m_xregs[i].pushed)
    {
      push_count++;

      common_x64_pop_r(&m_emitter.m_code.emit, static_cast<X64Reg>(i));
      m_xregs[i].pushed = false;
      m_xregs[i].guest_reg = DSP_REG_USED;
    }
  }

  // hardcoding alignment to 16 bytes
  if (push_count & 1)
  {
    common_x64_add(&m_emitter.m_code.emit, 64, common_x64_r(RSP), common_x64_imm32(8));
  }

  for (size_t i = 0; i < NUM_REGS; i++)
  {
    if (m_regs[i].host_reg != INVALID_REG)
    {
      MovToHostReg(i, m_regs[i].host_reg, true);
    }
  }
}

X64Reg DSPJitRegCache::MakeABICallSafe(X64Reg reg)
{
  return reg;
}

void DSPJitRegCache::MovToHostReg(size_t reg, X64Reg host_reg, bool load)
{
  ASSERT_MSG(DSPLLE, reg < NUM_REGS, "bad register name %" PRIu64, (u64)reg);
  ASSERT_MSG(DSPLLE, m_regs[reg].parentReg == DSP_REG_NONE, "register %" PRIu64 " is proxy for %d",
             (u64)reg, m_regs[reg].parentReg);
  ASSERT_MSG(DSPLLE, !m_regs[reg].used, "moving to host reg in use guest reg %" PRIu64, (u64)reg);
  X64Reg old_reg = common_x64_oparg_get_simple_reg(m_regs[reg].loc);
  if (old_reg == host_reg)
  {
    return;
  }

  if (m_xregs[host_reg].guest_reg != DSP_REG_STATIC)
  {
    m_xregs[host_reg].guest_reg = reg;
  }

  if (load)
  {
    switch (m_regs[reg].size)
    {
    case 2:
      common_x64_mov(&m_emitter.m_code.emit, 16, common_x64_r(host_reg), m_regs[reg].loc);
      break;
    case 4:
      common_x64_mov(&m_emitter.m_code.emit, 32, common_x64_r(host_reg), m_regs[reg].loc);
      break;
    case 8:
      common_x64_mov(&m_emitter.m_code.emit, 64, common_x64_r(host_reg), m_regs[reg].loc);
      break;
    default:
      ASSERT_MSG(DSPLLE, 0, "unsupported memory size");
      break;
    }
  }

  m_regs[reg].loc = common_x64_r(host_reg);
  if (old_reg != INVALID_REG && m_xregs[old_reg].guest_reg != DSP_REG_STATIC)
  {
    m_xregs[old_reg].guest_reg = DSP_REG_NONE;
  }
}

void DSPJitRegCache::MovToHostReg(size_t reg, bool load)
{
  ASSERT_MSG(DSPLLE, reg < NUM_REGS, "bad register name %" PRIu64, (u64)reg);
  ASSERT_MSG(DSPLLE, m_regs[reg].parentReg == DSP_REG_NONE, "register %" PRIu64 " is proxy for %d",
             (u64)reg, m_regs[reg].parentReg);
  ASSERT_MSG(DSPLLE, !m_regs[reg].used, "moving to host reg in use guest reg %" PRIu64, (u64)reg);

  if (common_x64_oparg_is_simple_reg(m_regs[reg].loc))
  {
    return;
  }

  X64Reg tmp;
  if (m_regs[reg].host_reg != INVALID_REG)
  {
    tmp = m_regs[reg].host_reg;
  }
  else
  {
    tmp = FindSpillFreeXReg();
  }

  if (tmp == INVALID_REG)
  {
    return;
  }

  MovToHostReg(reg, tmp, load);
}

void DSPJitRegCache::RotateHostReg(size_t reg, int shift, bool emit)
{
  ASSERT_MSG(DSPLLE, reg < NUM_REGS, "bad register name %" PRIu64, (u64)reg);
  ASSERT_MSG(DSPLLE, m_regs[reg].parentReg == DSP_REG_NONE, "register %" PRIu64 " is proxy for %d",
             (u64)reg, m_regs[reg].parentReg);
  ASSERT_MSG(DSPLLE, common_x64_oparg_is_simple_reg(m_regs[reg].loc),
             "register %" PRIu64 " is not a simple reg", (u64)reg);
  ASSERT_MSG(DSPLLE, !m_regs[reg].used, "rotating in use guest reg %" PRIu64, (u64)reg);

  if (shift > m_regs[reg].shift && emit)
  {
    switch (m_regs[reg].size)
    {
    case 2:
      common_x64_ror(&m_emitter.m_code.emit, 16, m_regs[reg].loc,
                     common_x64_imm8(shift - m_regs[reg].shift));
      break;
    case 4:
      common_x64_ror(&m_emitter.m_code.emit, 32, m_regs[reg].loc,
                     common_x64_imm8(shift - m_regs[reg].shift));
      break;
    case 8:
      common_x64_ror(&m_emitter.m_code.emit, 64, m_regs[reg].loc,
                     common_x64_imm8(shift - m_regs[reg].shift));
      break;
    }
  }
  else if (shift < m_regs[reg].shift && emit)
  {
    switch (m_regs[reg].size)
    {
    case 2:
      common_x64_rol(&m_emitter.m_code.emit, 16, m_regs[reg].loc,
                     common_x64_imm8(m_regs[reg].shift - shift));
      break;
    case 4:
      common_x64_rol(&m_emitter.m_code.emit, 32, m_regs[reg].loc,
                     common_x64_imm8(m_regs[reg].shift - shift));
      break;
    case 8:
      common_x64_rol(&m_emitter.m_code.emit, 64, m_regs[reg].loc,
                     common_x64_imm8(m_regs[reg].shift - shift));
      break;
    }
  }
  m_regs[reg].shift = shift;
}

void DSPJitRegCache::MovToMemory(size_t reg)
{
  ASSERT_MSG(DSPLLE, reg < NUM_REGS, "bad register name %" PRIu64, (u64)reg);
  ASSERT_MSG(DSPLLE, m_regs[reg].parentReg == DSP_REG_NONE, "register %" PRIu64 " is proxy for %d",
             (u64)reg, m_regs[reg].parentReg);
  ASSERT_MSG(DSPLLE, !m_regs[reg].used, "moving to memory in use guest reg %" PRIu64, (u64)reg);

  if (m_regs[reg].used)
  {
    common_x64_int3(&m_emitter.m_code.emit);
  }

  if (!common_x64_oparg_is_simple_reg(m_regs[reg].loc) && !common_x64_oparg_is_imm(m_regs[reg].loc))
  {
    return;
  }

  // but first, check for any needed rotations
  if (common_x64_oparg_is_simple_reg(m_regs[reg].loc))
  {
    RotateHostReg(reg, 0, true);
  }
  else
  {
    // TODO: Immediates?
  }

  ASSERT_MSG(DSPLLE, m_regs[reg].shift == 0, "still shifted??");

  // move to mem
  x64_oparg_t tmp = m_regs[reg].mem;

  if (m_regs[reg].dirty)
  {
    switch (m_regs[reg].size)
    {
    case 2:
      common_x64_mov(&m_emitter.m_code.emit, 16, tmp, m_regs[reg].loc);
      break;
    case 4:
      common_x64_mov(&m_emitter.m_code.emit, 32, tmp, m_regs[reg].loc);
      break;
    case 8:
      common_x64_mov(&m_emitter.m_code.emit, 64, tmp, m_regs[reg].loc);
      break;
    default:
      ASSERT_MSG(DSPLLE, 0, "unsupported memory size");
      break;
    }
    m_regs[reg].dirty = false;
  }

  if (common_x64_oparg_is_simple_reg(m_regs[reg].loc))
  {
    X64Reg hostreg = common_x64_oparg_get_simple_reg(m_regs[reg].loc);
    if (m_xregs[hostreg].guest_reg != DSP_REG_STATIC)
    {
      m_xregs[hostreg].guest_reg = DSP_REG_NONE;
    }
  }

  m_regs[reg].last_use_ctr = -1;
  m_regs[reg].loc = tmp;
}

x64_oparg_t DSPJitRegCache::GetReg(int reg, bool load)
{
  int real_reg;
  int shift;
  if (m_regs[reg].parentReg != DSP_REG_NONE)
  {
    real_reg = m_regs[reg].parentReg;

    // always load and rotate since we need the other
    // parts of the register
    load = true;

    shift = m_regs[reg].shift;
  }
  else
  {
    real_reg = reg;
    shift = 0;
  }

  ASSERT_MSG(DSPLLE, !m_regs[real_reg].used, "register %d already in use", real_reg);

  if (m_regs[real_reg].used)
  {
    common_x64_int3(&m_emitter.m_code.emit);
  }
  // no need to actually emit code for load or rotate if caller doesn't
  // use the contents, but see above for a reason to force the load
  MovToHostReg(real_reg, load);

  // TODO: actually handle INVALID_REG
  ASSERT_MSG(DSPLLE, common_x64_oparg_is_simple_reg(m_regs[real_reg].loc),
             "did not get host reg for %d", reg);

  RotateHostReg(real_reg, shift, load);
  const x64_oparg_t oparg = m_regs[real_reg].loc;
  m_regs[real_reg].used = true;

  // do some register specific fixup
  switch (reg)
  {
  case DSP_REG_ACC0_64:
  case DSP_REG_ACC1_64:
    if (load)
    {
      // need to do this because interpreter only does 48 bits
      // (and PutReg does the same)
      common_x64_shl(&m_emitter.m_code.emit, 64, oparg, common_x64_imm8(64 - 40));  // sign extend
      common_x64_sar(&m_emitter.m_code.emit, 64, oparg, common_x64_imm8(64 - 40));
    }
    break;
  default:
    break;
  }

  return oparg;
}

void DSPJitRegCache::PutReg(int reg, bool dirty)
{
  int real_reg = reg;
  if (m_regs[reg].parentReg != DSP_REG_NONE)
    real_reg = m_regs[reg].parentReg;

  x64_oparg_t oparg = m_regs[real_reg].loc;

  switch (reg)
  {
  case DSP_REG_ACH0:
  case DSP_REG_ACH1:
    if (dirty)
    {
      // no need to extend to full 64bit here until interpreter
      // uses that
      if (common_x64_oparg_is_simple_reg(oparg))
      {
        // register is already shifted correctly
        // (if at all)

        // sign extend from the bottom 8 bits.
        common_x64_movsx(&m_emitter.m_code.emit, 16, 8, common_x64_oparg_get_simple_reg(oparg),
                         oparg);
      }
      else if (common_x64_oparg_is_imm(oparg))
      {
        // TODO: Immediates?
        ASSERT(false);
      }
      else
      {
        // This works on the memory, so use reg instead
        // of real_reg, since it has the right loc
        X64Reg tmp = GetFreeXReg();
        // Sign extend from the bottom 8 bits.
        common_x64_movsx(&m_emitter.m_code.emit, 16, 8, tmp, m_regs[reg].loc);
        common_x64_mov(&m_emitter.m_code.emit, 16, m_regs[reg].loc, common_x64_r(tmp));
        PutXReg(tmp);
      }
    }
    break;
  case DSP_REG_ACC0_64:
  case DSP_REG_ACC1_64:
    if (dirty)
    {
      common_x64_shl(&m_emitter.m_code.emit, 64, oparg, common_x64_imm8(64 - 40));  // sign extend
      common_x64_sar(&m_emitter.m_code.emit, 64, oparg, common_x64_imm8(64 - 40));
    }
    break;
  case DSP_REG_CR:
  case DSP_REG_PRODH:
    if (dirty)
    {
      if (common_x64_oparg_is_simple_reg(oparg))
      {
        // register is already shifted correctly
        // (if at all)

        // Zero extend from the bottom 8 bits.
        common_x64_movzx(&m_emitter.m_code.emit, 16, 8, common_x64_oparg_get_simple_reg(oparg),
                         oparg);
      }
      else if (common_x64_oparg_is_imm(oparg))
      {
        // TODO: Immediates?
        ASSERT(false);
      }
      else
      {
        // This works on the memory, so use reg instead
        // of real_reg, since it has the right loc
        X64Reg tmp = GetFreeXReg();
        // Zero extend from the bottom 8 bits.
        common_x64_movzx(&m_emitter.m_code.emit, 16, 8, tmp, m_regs[reg].loc);
        common_x64_mov(&m_emitter.m_code.emit, 16, m_regs[reg].loc, common_x64_r(tmp));
        PutXReg(tmp);
      }
    }
    break;
  case DSP_REG_SR:
    if (dirty)
    {
      if (common_x64_oparg_is_simple_reg(oparg))
      {
        // register is already shifted correctly
        // (if at all)

        // Clear SR_100, which always reads back as 0
        common_x64_and(&m_emitter.m_code.emit, 16,
                       common_x64_r(common_x64_oparg_get_simple_reg(oparg)),
                       common_x64_imm16(~SR_100));
      }
      else if (common_x64_oparg_is_imm(oparg))
      {
        // TODO: Immediates?
        ASSERT(false);
      }
      else
      {
        // Clear SR_100, which always reads back as 0
        common_x64_and(&m_emitter.m_code.emit, 16, m_regs[reg].loc, common_x64_imm16(~SR_100));
      }
    }
    break;
  default:
    break;
  }

  m_regs[real_reg].used = false;

  if (common_x64_oparg_is_simple_reg(m_regs[real_reg].loc))
  {
    m_regs[real_reg].dirty |= dirty;
    m_regs[real_reg].last_use_ctr = m_use_ctr;
    m_use_ctr++;
  }
}

void DSPJitRegCache::ReadReg(int sreg, X64Reg host_dreg, RegisterExtension extend)
{
  const x64_oparg_t reg = GetReg(sreg);

  switch (m_regs[sreg].size)
  {
  case 2:
    switch (extend)
    {
    case RegisterExtension::Sign:
      common_x64_movsx(&m_emitter.m_code.emit, 64, 16, host_dreg, reg);
      break;
    case RegisterExtension::Zero:
      common_x64_movzx(&m_emitter.m_code.emit, 64, 16, host_dreg, reg);
      break;
    case RegisterExtension::None:
      common_x64_mov(&m_emitter.m_code.emit, 16, common_x64_r(host_dreg), reg);
      break;
    }
    break;
  case 4:
    switch (extend)
    {
    case RegisterExtension::Sign:
      common_x64_movsx(&m_emitter.m_code.emit, 64, 32, host_dreg, reg);
      break;
    case RegisterExtension::Zero:
      common_x64_movzx(&m_emitter.m_code.emit, 64, 32, host_dreg, reg);
      break;
    case RegisterExtension::None:
      common_x64_mov(&m_emitter.m_code.emit, 32, common_x64_r(host_dreg), reg);
      break;
    }
    break;
  case 8:
    common_x64_mov(&m_emitter.m_code.emit, 64, common_x64_r(host_dreg), reg);
    break;
  default:
    ASSERT_MSG(DSPLLE, 0, "unsupported memory size");
    break;
  }
  PutReg(sreg, false);
}

void DSPJitRegCache::WriteReg(int dreg, x64_oparg_t arg)
{
  const x64_oparg_t reg = GetReg(dreg, false);
  if (common_x64_oparg_is_imm(arg))
  {
    switch (m_regs[dreg].size)
    {
    case 2:
      common_x64_mov(&m_emitter.m_code.emit, 16, reg,
                     common_x64_imm16(common_x64_oparg_imm16(arg)));
      break;
    case 4:
      common_x64_mov(&m_emitter.m_code.emit, 32, reg,
                     common_x64_imm32(common_x64_oparg_imm32(arg)));
      break;
    case 8:
      common_x64_mov(&m_emitter.m_code.emit, 64, reg,
                     common_x64_imm64(common_x64_oparg_imm64(arg)));
      break;
    default:
      ASSERT_MSG(DSPLLE, 0, "unsupported memory size");
      break;
    }
  }
  else
  {
    switch (m_regs[dreg].size)
    {
    case 2:
      common_x64_mov(&m_emitter.m_code.emit, 16, reg, arg);
      break;
    case 4:
      common_x64_mov(&m_emitter.m_code.emit, 32, reg, arg);
      break;
    case 8:
      common_x64_mov(&m_emitter.m_code.emit, 64, reg, arg);
      break;
    default:
      ASSERT_MSG(DSPLLE, 0, "unsupported memory size");
      break;
    }
  }
  PutReg(dreg, true);
}

X64Reg DSPJitRegCache::SpillXReg()
{
  int max_use_ctr_diff = 0;
  X64Reg least_recent_use_reg = INVALID_REG;
  for (X64Reg reg : s_allocation_order)
  {
    if (m_xregs[reg].guest_reg <= DSP_REG_MAX_MEM_BACKED && !m_regs[m_xregs[reg].guest_reg].used)
    {
      int use_ctr_diff = m_use_ctr - m_regs[m_xregs[reg].guest_reg].last_use_ctr;
      if (use_ctr_diff >= max_use_ctr_diff)
      {
        max_use_ctr_diff = use_ctr_diff;
        least_recent_use_reg = reg;
      }
    }
  }

  if (least_recent_use_reg != INVALID_REG)
  {
    MovToMemory(m_xregs[least_recent_use_reg].guest_reg);
    return least_recent_use_reg;
  }

  // just choose one.
  for (X64Reg reg : s_allocation_order)
  {
    if (m_xregs[reg].guest_reg <= DSP_REG_MAX_MEM_BACKED && !m_regs[m_xregs[reg].guest_reg].used)
    {
      MovToMemory(m_xregs[reg].guest_reg);
      return reg;
    }
  }

  return INVALID_REG;
}

void DSPJitRegCache::SpillXReg(X64Reg reg)
{
  if (m_xregs[reg].guest_reg <= DSP_REG_MAX_MEM_BACKED)
  {
    ASSERT_MSG(DSPLLE, !m_regs[m_xregs[reg].guest_reg].used,
               "to be spilled host reg %#x (guest reg %#" PRIx64 ") still in use!",
               std::to_underlying(reg), (u64)m_xregs[reg].guest_reg);

    MovToMemory(m_xregs[reg].guest_reg);
  }
  else
  {
    ASSERT_MSG(DSPLLE, m_xregs[reg].guest_reg == DSP_REG_NONE,
               "to be spilled host reg %#x still in use!", std::to_underlying(reg));
  }
}

X64Reg DSPJitRegCache::FindFreeXReg() const
{
  for (X64Reg x : s_allocation_order)
  {
    if (m_xregs[x].guest_reg == DSP_REG_NONE)
    {
      return x;
    }
  }

  return INVALID_REG;
}

X64Reg DSPJitRegCache::FindSpillFreeXReg()
{
  X64Reg reg = FindFreeXReg();
  if (reg == INVALID_REG)
  {
    reg = SpillXReg();
  }
  return reg;
}

X64Reg DSPJitRegCache::GetFreeXReg()
{
  X64Reg reg = FindSpillFreeXReg();

  ASSERT_MSG(DSPLLE, reg != INVALID_REG, "could not find register");
  if (reg == INVALID_REG)
  {
    common_x64_int3(&m_emitter.m_code.emit);
  }

  m_xregs[reg].guest_reg = DSP_REG_USED;
  return reg;
}

void DSPJitRegCache::PutXReg(X64Reg reg)
{
  if (m_xregs[reg].guest_reg == DSP_REG_STATIC)
  {
    ERROR_LOG(DSPLLE, "Trying to put statically used XReg %u", std::to_underlying(reg));
    return;
  }

  ASSERT_MSG(DSPLLE, m_xregs[reg].guest_reg == DSP_REG_USED, "PutXReg without get(Free)XReg");

  m_xregs[reg].guest_reg = DSP_REG_NONE;
}

}  // namespace DSP::JIT::x64
