// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <bit>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

void interp_helper_update_cr0(PowerPC::PowerPCState& ppc_state, u32 value)
{
  const s64 sign_extended = s64{s32(value)};
  u64 cr_val = u64(sign_extended);

  if (value == 0)
  {
    // GT is considered unset if cr_val is zero or if bit 63 of cr_val is set.
    // If we're about to turn cr_val from zero to non-zero by setting the SO bit,
    // we need to set bit 63 so we don't accidentally change GT.
    cr_val |= 1ULL << 63;
  }

  cr_val = (cr_val & ~(1ULL << PowerPC::CR_EMU_SO_BIT)) |
           (u64{ppc_state.GetXER_SO()} << PowerPC::CR_EMU_SO_BIT);

  ppc_state.cr.fields[0] = cr_val;
}

u32 interp_helper_carry(u32 value1, u32 value2)
{
  return value2 > (~value1);
}

void interp_addi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (inst.RA)
    ppc_state.gpr[inst.RD] = ppc_state.gpr[inst.RA] + u32(inst.SIMM_16);
  else
    ppc_state.gpr[inst.RD] = u32(inst.SIMM_16);
}

void interp_addic(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 imm = u32(s32{inst.SIMM_16});

  ppc_state.gpr[inst.RD] = a + imm;
  ppc_state.SetCarry(interp_helper_carry(a, imm));
}

void interp_addic_rc(interpreter_t* interpreter, UGeckoInstruction inst)
{
  interp_addic(interpreter, inst);
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RD]);
}

void interp_addis(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  if (inst.RA)
    ppc_state.gpr[inst.RD] = ppc_state.gpr[inst.RA] + u32(inst.SIMM_16 << 16);
  else
    ppc_state.gpr[inst.RD] = u32(inst.SIMM_16 << 16);
}

void interp_andi_rc(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] & inst.UIMM;
  interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_andis_rc(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] & (u32{inst.UIMM} << 16);
  interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

/* The compare's CR field: less, greater or equal, and summary overflow */
static inline void interp_set_compare_field(PowerPC::PowerPCState& ppc_state,
                                            UGeckoInstruction inst, bool less, bool greater)
{
  u32 cr_field;

  if (less)
    cr_field = PowerPC::CR_LT;
  else if (greater)
    cr_field = PowerPC::CR_GT;
  else
    cr_field = PowerPC::CR_EQ;

  if (ppc_state.GetXER_SO())
    cr_field |= PowerPC::CR_SO;

  ppc_state.cr.SetField(inst.CRFD, cr_field);
}

static inline void interp_helper_int_compare_signed(PowerPC::PowerPCState& ppc_state,
                                                    UGeckoInstruction inst, s32 a, s32 b)
{
  interp_set_compare_field(ppc_state, inst, a<b, a> b);
}

static inline void interp_helper_int_compare_unsigned(PowerPC::PowerPCState& ppc_state,
                                                      UGeckoInstruction inst, u32 a, u32 b)
{
  interp_set_compare_field(ppc_state, inst, a<b, a> b);
}

void interp_cmpi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 a = static_cast<s32>(ppc_state.gpr[inst.RA]);
  const s32 b = inst.SIMM_16;
  interp_helper_int_compare_signed(ppc_state, inst, a, b);
}

void interp_cmpli(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = inst.UIMM;
  interp_helper_int_compare_unsigned(ppc_state, inst, a, b);
}

void interp_mulli(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RD] = u32(s32(ppc_state.gpr[inst.RA]) * inst.SIMM_16);
}

void interp_ori(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] | inst.UIMM;
}

void interp_oris(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] | (u32{inst.UIMM} << 16);
}

void interp_subfic(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 a = s32(ppc_state.gpr[inst.RA]);
  const s32 immediate = inst.SIMM_16;
  ppc_state.gpr[inst.RD] = u32(immediate - a);
  ppc_state.SetCarry((a == 0) || (interp_helper_carry(0 - u32(a), u32(immediate))));
}

void interp_twi(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 a = s32(ppc_state.gpr[inst.RA]);
  const s32 b = inst.SIMM_16;
  const u32 TO = inst.TO;

  DEBUG_LOG(POWERPC, "twi rA %x SIMM %x TO %x", (unsigned)a, (unsigned)b, TO);

  if ((a < b && (TO & 0x10) != 0) || (a > b && (TO & 0x08) != 0) || (a == b && (TO & 0x04) != 0) ||
      (u32(a) < u32(b) && (TO & 0x02) != 0) || (u32(a) > u32(b) && (TO & 0x01) != 0))
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::Trap);
    ppc_check_exceptions(interpreter->system->GetPowerPC());
    interpreter->end_block = true;  // Dunno about this
  }
}

void interp_xori(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] ^ inst.UIMM;
}

void interp_xoris(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] ^ (u32{inst.UIMM} << 16);
}

void interp_rlwimix(interpreter_t* interpreter, UGeckoInstruction inst)
{
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] =
      (ppc_state.gpr[inst.RA] & ~mask) | (std::rotl(ppc_state.gpr[inst.RS], inst.SH) & mask);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_rlwinmx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = std::rotl(ppc_state.gpr[inst.RS], inst.SH) & mask;

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_rlwnmx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = std::rotl(ppc_state.gpr[inst.RS], ppc_state.gpr[inst.RB] & 0x1F) & mask;

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_andx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] & ppc_state.gpr[inst.RB];

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_andcx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] & ~ppc_state.gpr[inst.RB];

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_cmp(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 a = static_cast<s32>(ppc_state.gpr[inst.RA]);
  const s32 b = static_cast<s32>(ppc_state.gpr[inst.RB]);
  interp_helper_int_compare_signed(ppc_state, inst, a, b);
}

void interp_cmpl(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  interp_helper_int_compare_unsigned(ppc_state, inst, a, b);
}

void interp_cntlzwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = u32(std::countl_zero(ppc_state.gpr[inst.RS]));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_eqvx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ~(ppc_state.gpr[inst.RS] ^ ppc_state.gpr[inst.RB]);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_extsbx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = u32(s32(s8(ppc_state.gpr[inst.RS])));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_extshx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = u32(s32(s16(ppc_state.gpr[inst.RS])));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_nandx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ~(ppc_state.gpr[inst.RS] & ppc_state.gpr[inst.RB]);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_norx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ~(ppc_state.gpr[inst.RS] | ppc_state.gpr[inst.RB]);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_orx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] | ppc_state.gpr[inst.RB];

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_orcx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] | (~ppc_state.gpr[inst.RB]);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_slwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 amount = ppc_state.gpr[inst.RB];
  ppc_state.gpr[inst.RA] = (amount & 0x20) != 0 ? 0 : ppc_state.gpr[inst.RS] << (amount & 0x1f);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_srawx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 rb = ppc_state.gpr[inst.RB];

  if ((rb & 0x20) != 0)
  {
    if ((ppc_state.gpr[inst.RS] & 0x80000000) != 0)
    {
      ppc_state.gpr[inst.RA] = 0xFFFFFFFF;
      ppc_state.SetCarry(1);
    }
    else
    {
      ppc_state.gpr[inst.RA] = 0x00000000;
      ppc_state.SetCarry(0);
    }
  }
  else
  {
    const u32 amount = rb & 0x1f;
    const s32 rrs = s32(ppc_state.gpr[inst.RS]);
    ppc_state.gpr[inst.RA] = u32(rrs >> amount);

    ppc_state.SetCarry(rrs < 0 && amount > 0 && (u32(rrs) << (32 - amount)) != 0);
  }

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_srawix(interpreter_t* interpreter, UGeckoInstruction inst)
{
  const u32 amount = inst.SH;
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 rrs = s32(ppc_state.gpr[inst.RS]);

  ppc_state.gpr[inst.RA] = u32(rrs >> amount);
  ppc_state.SetCarry(rrs < 0 && amount > 0 && (u32(rrs) << (32 - amount)) != 0);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_srwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 amount = ppc_state.gpr[inst.RB];
  ppc_state.gpr[inst.RA] = (amount & 0x20) != 0 ? 0 : (ppc_state.gpr[inst.RS] >> (amount & 0x1f));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

void interp_tw(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s32 a = s32(ppc_state.gpr[inst.RA]);
  const s32 b = s32(ppc_state.gpr[inst.RB]);
  const u32 TO = inst.TO;

  DEBUG_LOG(POWERPC, "tw rA %x rB %x TO %x", (unsigned)a, (unsigned)b, TO);

  if ((a < b && (TO & 0x10) != 0) || (a > b && (TO & 0x08) != 0) || (a == b && (TO & 0x04) != 0) ||
      ((u32(a) < u32(b)) && (TO & 0x02) != 0) || ((u32(a) > u32(b)) && (TO & 0x01) != 0))
  {
    GenerateProgramException(ppc_state, ProgramExceptionCause::Trap);
    ppc_check_exceptions(interpreter->system->GetPowerPC());
    interpreter->end_block = true;  // Dunno about this
  }
}

void interp_xorx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  ppc_state.gpr[inst.RA] = ppc_state.gpr[inst.RS] ^ ppc_state.gpr[inst.RB];

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RA]);
}

static bool HasAddOverflowed(u32 x, u32 y, u32 result)
{
  // If x and y have the same sign, but the result is different
  // then an overflow has occurred.
  return (((x ^ result) & (y ^ result)) >> 31) != 0;
}

void interp_addx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 result = a + b;

  ppc_state.gpr[inst.RD] = result;

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_addcx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 result = a + b;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(interp_helper_carry(a, b));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_addex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 carry = ppc_state.GetCarry();
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 result = a + b + carry;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(interp_helper_carry(a, b) ||
                     (carry != 0 && interp_helper_carry(a + b, carry)));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_addmex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 carry = ppc_state.GetCarry();
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = 0xFFFFFFFF;
  const u32 result = a + b + carry;

  ppc_state.gpr[inst.RD] = result;
  // a + 0xFFFFFFFF + 1 carries for every a, and a + 0xFFFFFFFF for every a but 0
  ppc_state.SetCarry(carry != 0 || a != 0);

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_addzex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 carry = ppc_state.GetCarry();
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 result = a + carry;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(interp_helper_carry(a, carry));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, 0, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_divwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const auto a = s32(ppc_state.gpr[inst.RA]);
  const auto b = s32(ppc_state.gpr[inst.RB]);
  const bool overflow = b == 0 || (static_cast<u32>(a) == 0x80000000 && b == -1);

  if (overflow)
  {
    if (a < 0)
      ppc_state.gpr[inst.RD] = UINT32_MAX;
    else
      ppc_state.gpr[inst.RD] = 0;
  }
  else
  {
    ppc_state.gpr[inst.RD] = static_cast<u32>(a / b);
  }

  if (inst.OE)
    ppc_state.SetXER_OV(overflow);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RD]);
}

void interp_divwux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const bool overflow = b == 0;

  if (overflow)
  {
    ppc_state.gpr[inst.RD] = 0;
  }
  else
  {
    ppc_state.gpr[inst.RD] = a / b;
  }

  if (inst.OE)
    ppc_state.SetXER_OV(overflow);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RD]);
}

void interp_mulhwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s64 a = static_cast<s32>(ppc_state.gpr[inst.RA]);
  const s64 b = static_cast<s32>(ppc_state.gpr[inst.RB]);
  const u32 d = static_cast<u32>((a * b) >> 32);

  ppc_state.gpr[inst.RD] = d;

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, d);
}

void interp_mulhwux(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u64 a = ppc_state.gpr[inst.RA];
  const u64 b = ppc_state.gpr[inst.RB];
  const u32 d = static_cast<u32>((a * b) >> 32);

  ppc_state.gpr[inst.RD] = d;

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, d);
}

void interp_mullwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const s64 a = static_cast<s32>(ppc_state.gpr[inst.RA]);
  const s64 b = static_cast<s32>(ppc_state.gpr[inst.RB]);
  const s64 result = a * b;

  ppc_state.gpr[inst.RD] = static_cast<u32>(result);

  if (inst.OE)
    ppc_state.SetXER_OV(result < -0x80000000LL || result > 0x7FFFFFFFLL);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RD]);
}

void interp_negx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ppc_state.gpr[inst.RA];

  ppc_state.gpr[inst.RD] = (~a) + 1;

  if (inst.OE)
    ppc_state.SetXER_OV(a == 0x80000000);

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, ppc_state.gpr[inst.RD]);
}

void interp_subfx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ~ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 result = a + b + 1;

  ppc_state.gpr[inst.RD] = result;

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_subfcx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ~ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 result = a + b + 1;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(a == 0xFFFFFFFF || interp_helper_carry(b, a + 1));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

void interp_subfex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ~ppc_state.gpr[inst.RA];
  const u32 b = ppc_state.gpr[inst.RB];
  const u32 carry = ppc_state.GetCarry();
  const u32 result = a + b + carry;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(interp_helper_carry(a, b) || interp_helper_carry(a + b, carry));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

// sub from minus one
void interp_subfmex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ~ppc_state.gpr[inst.RA];
  const u32 b = 0xFFFFFFFF;
  const u32 carry = ppc_state.GetCarry();
  const u32 result = a + b + carry;

  ppc_state.gpr[inst.RD] = result;
  // a + 0xFFFFFFFF + 1 carries for every a, and a + 0xFFFFFFFF for every a but 0
  ppc_state.SetCarry(carry != 0 || a != 0);

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, b, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}

// sub from zero
void interp_subfzex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  const u32 a = ~ppc_state.gpr[inst.RA];
  const u32 carry = ppc_state.GetCarry();
  const u32 result = a + carry;

  ppc_state.gpr[inst.RD] = result;
  ppc_state.SetCarry(interp_helper_carry(a, carry));

  if (inst.OE)
    ppc_state.SetXER_OV(HasAddOverflowed(a, 0, result));

  if (inst.Rc)
    interp_helper_update_cr0(ppc_state, result);
}
