/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/ConstantPropagation.h"

#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/PPCTables.h"

/* No result: the instruction has to be compiled */
static const_prop_result_t not_evaluated(void)
{
   const_prop_result_t result;
   result.gpr_value                  = 0;
   result.gpr                        = -1;
   result.instruction_fully_executed = false;
   result.compute_rc                 = false;
   result.carry                      = FLAG_UNWRITTEN;
   result.overflow                   = FLAG_UNWRITTEN;
   return result;
}

/* The instruction changes nothing */
static const_prop_result_t do_nothing(void)
{
   const_prop_result_t result        = not_evaluated();
   result.instruction_fully_executed = true;
   return result;
}

static const_prop_result_t write_gpr(u32 gpr, u32 value, bool rc)
{
   const_prop_result_t result = do_nothing();
   result.gpr_value           = value;
   result.gpr                 = (s8)gpr;
   result.compute_rc          = rc;
   return result;
}

static u8 write_flag(bool value)
{
   return value ? FLAG_SET : FLAG_CLEAR;
}

static u32 rotate_left(u32 value, u32 amount)
{
   return (value << amount) | (value >> ((32 - amount) & 31));
}

static const_prop_result_t eval_mul_imm(const const_prop_t *cp, UGeckoInstruction inst)
{
   if (inst.SIMM_16 == 0)
      return write_gpr(inst.RD, 0, false);

   if (!const_prop_has(cp, inst.RA))
      return not_evaluated();

   return write_gpr(inst.RD, cp->gpr_values[inst.RA] * (u32)(s32)inst.SIMM_16, false);
}

static const_prop_result_t eval_sub_imm_carry(const const_prop_t *cp, UGeckoInstruction inst)
{
   const_prop_result_t result;
   const u32 a   = cp->gpr_values[inst.RA];
   const u32 imm = (u32)(s32)inst.SIMM_16;

   if (!const_prop_has(cp, inst.RA))
      return not_evaluated();

   result       = write_gpr(inst.RD, imm - a, false);
   result.carry = write_flag(imm >= a);
   return result;
}

static const_prop_result_t eval_add_imm(const const_prop_t *cp, UGeckoInstruction inst)
{
   const u32 imm = (u32)(s32)inst.SIMM_16 << ((inst.OPCD & 1) ? 16 : 0);

   if (inst.RA == 0)
      return write_gpr(inst.RD, imm, false);

   if (!const_prop_has(cp, inst.RA))
      return not_evaluated();

   return write_gpr(inst.RD, cp->gpr_values[inst.RA] + imm, false);
}

static const_prop_result_t eval_add_imm_carry(const const_prop_t *cp, UGeckoInstruction inst)
{
   const_prop_result_t result;
   const u32 a   = cp->gpr_values[inst.RA];
   const u32 imm = (u32)(s32)inst.SIMM_16;

   if (!const_prop_has(cp, inst.RA))
      return not_evaluated();

   result       = write_gpr(inst.RD, a + imm, inst.OPCD & 1);
   result.carry = write_flag(interp_helper_carry(a, imm));
   return result;
}

static const_prop_result_t eval_rlwimix(const const_prop_t *cp, UGeckoInstruction inst)
{
   const u32 mask    = MakeRotationMask(inst.MB, inst.ME);
   const u32 rotated = rotate_left(cp->gpr_values[inst.RS], inst.SH);

   /* what is kept of rA has to be known, if any is */
   if (!const_prop_has(cp, inst.RS) || (mask != 0xFFFFFFFF && !const_prop_has(cp, inst.RA)))
      return not_evaluated();

   return write_gpr(inst.RA, (cp->gpr_values[inst.RA] & ~mask) | (rotated & mask), inst.Rc);
}

static const_prop_result_t eval_rlwinmx_rlwnmx(const const_prop_t *cp, UGeckoInstruction inst,
                                               u32 shift)
{
   if (!const_prop_has(cp, inst.RS))
      return not_evaluated();

   return write_gpr(inst.RA,
                    rotate_left(cp->gpr_values[inst.RS], shift)
                          & MakeRotationMask(inst.MB, inst.ME),
                    inst.Rc);
}

static const_prop_result_t eval_bitwise_imm(const const_prop_t *cp, UGeckoInstruction inst)
{
   const u32 s       = cp->gpr_values[inst.RS];
   const u32 imm     = (u32)inst.UIMM << ((inst.OPCD & 1) ? 16 : 0);
   const bool is_and = inst.OPCD >= 28;

   if (inst.UIMM == 0 && !is_and && inst.RA == inst.RS)
      return do_nothing();

   if (!const_prop_has(cp, inst.RS))
      return not_evaluated();

   if (is_and) /* andi., andis. */
      return write_gpr(inst.RA, s & imm, true);
   if (inst.OPCD >= 26) /* xori, xoris */
      return write_gpr(inst.RA, s ^ imm, false);
   return write_gpr(inst.RA, s | imm, false); /* ori, oris */
}

/* input a -> output d */
static const_prop_result_t eval_negx(const const_prop_t *cp, UGeckoInstruction inst, u64 flags)
{
   const_prop_result_t result;
   const u32 a = cp->gpr_values[inst.RA];

   if (!const_prop_has(cp, inst.RA))
      return not_evaluated();

   result = write_gpr(inst.RD, 0 - a, inst.Rc);
   if (flags & FL_SET_OE)
      result.overflow = write_flag(a == 0x80000000);
   return result;
}

/* input s -> output a */
static const_prop_result_t eval_s(const const_prop_t *cp, UGeckoInstruction inst)
{
   const_prop_result_t result;
   const u32 s = cp->gpr_values[inst.RS];

   if (!const_prop_has(cp, inst.RS))
      return not_evaluated();

   switch (inst.SUBOP10)
   {
      case 26: /* cntlzwx */
         return write_gpr(inst.RA, common_clz32(s), inst.Rc);
      case 824: /* srawix */
         result       = write_gpr(inst.RA, (u32)((s32)s >> inst.SH), inst.Rc);
         result.carry = write_flag((s32)s < 0 && (s & ((1u << inst.SH) - 1)) != 0);
         return result;
      case 922: /* extshx */
         return write_gpr(inst.RA, (u32)(s32)(s16)s, inst.Rc);
      case 954: /* extsbx */
         return write_gpr(inst.RA, (u32)(s32)(s8)s, inst.Rc);
      default:
         return not_evaluated();
   }
}

static const_prop_result_t eval_ab_one_known(UGeckoInstruction inst, u64 flags, u32 value,
                                             bool known_reg_is_b)
{
   const_prop_result_t result;

   switch (inst.SUBOP10)
   {
      case 11:  /* mulhwux */
      case 75:  /* mulhwx */
      case 235: /* mullwx */
      case 747: /* mullwox */
         if (value != 0)
            break;
         result = write_gpr(inst.RD, 0, inst.Rc);
         if (flags & FL_SET_OE)
            result.overflow = FLAG_CLEAR;
         return result;
      case 459: /* divwux */
      case 971: /* divwuox */
         if (known_reg_is_b && value == 0)
         {
            result = write_gpr(inst.RD, 0, inst.Rc);
            if (flags & FL_SET_OE)
               result.overflow = FLAG_SET;
            return result;
         }
         /* fall through */
      case 491:  /* divwx */
      case 1003: /* divwox */
         /* with OE, the overflow depends on the divisor being zero */
         if (!known_reg_is_b && value == 0 && !(flags & FL_SET_OE))
            return write_gpr(inst.RD, 0, inst.Rc);
         break;
      default:
         break;
   }

   return not_evaluated();
}

static const_prop_result_t eval_ab_identical(UGeckoInstruction inst, u64 flags)
{
   const_prop_result_t result;

   switch (inst.SUBOP10)
   {
      case 8:   /* subfcx */
      case 40:  /* subfx */
      case 520: /* subfcox */
      case 552: /* subfox */
         result = write_gpr(inst.RD, 0, inst.Rc);
         if (flags & FL_SET_CA)
            result.carry = FLAG_SET;
         if (flags & FL_SET_OE)
            result.overflow = FLAG_CLEAR;
         return result;
      default:
         return not_evaluated();
   }
}

/* input a, b -> output d */
static const_prop_result_t eval_ab(const const_prop_t *cp, UGeckoInstruction inst, u64 flags)
{
   const_prop_result_t result;
   const bool has_a  = const_prop_has(cp, inst.RA);
   const bool has_b  = const_prop_has(cp, inst.RB);
   const u32 a       = cp->gpr_values[inst.RA];
   const u32 b       = cp->gpr_values[inst.RB];
   const s64 a_s     = (s32)a;
   const s64 b_s     = (s32)b;
   u64 d             = 0; /* the carry out in bit 32 */
   s64 wide          = 0; /* what an addition, subtraction or multiplication would give */
   bool div_overflow = false;

   if (!has_a || !has_b)
   {
      if (has_a)
         return eval_ab_one_known(inst, flags, a, false);
      if (has_b)
         return eval_ab_one_known(inst, flags, b, true);
      if (inst.RA == inst.RB)
         return eval_ab_identical(inst, flags);
      return not_evaluated();
   }

   switch (inst.SUBOP10)
   {
      case 8:   /* subfcx */
      case 40:  /* subfx */
      case 520: /* subfcox */
      case 552: /* subfox */
         d    = (u64)(u32)~a + (u64)b + 1;
         wide = b_s - a_s;
         break;
      case 10:  /* addcx */
      case 522: /* addcox */
      case 266: /* addx */
      case 778: /* addox */
         d    = (u64)a + (u64)b;
         wide = a_s + b_s;
         break;
      case 11: /* mulhwux */
         d = ((u64)a * (u64)b) >> 32;
         break;
      case 75: /* mulhwx */
         d = (u64)(a_s * b_s) >> 32;
         break;
      case 235: /* mullwx */
      case 747: /* mullwox */
         wide = a_s * b_s;
         d    = (u64)wide;
         break;
      case 459: /* divwux */
      case 971: /* divwuox */
         div_overflow = b == 0;
         d            = div_overflow ? 0 : a / b;
         break;
      case 491:  /* divwx */
      case 1003: /* divwox */
         div_overflow = b == 0 || (a == 0x80000000 && b == 0xFFFFFFFF);
         if (div_overflow)
            d = (a & 0x80000000) ? 0xFFFFFFFF : 0;
         else
            d = (u32)((s32)a / (s32)b);
         break;
      default:
         return not_evaluated();
   }

   result = write_gpr(inst.RD, (u32)d, inst.Rc);
   if (flags & FL_SET_CA)
      result.carry = write_flag((d >> 32) != 0);
   if (flags & FL_SET_OE)
      result.overflow = write_flag(div_overflow || wide != (s64)(s32)wide);
   return result;
}

static const_prop_result_t eval_sb_one_known(UGeckoInstruction inst, u32 value,
                                             bool known_reg_is_b)
{
   const_prop_result_t result;

   switch (inst.SUBOP10)
   {
      case 24:  /* slwx */
      case 536: /* srwx */
         if (known_reg_is_b ? (value & 0x20) != 0 : value == 0)
            return write_gpr(inst.RA, 0, inst.Rc);
         break;
      case 60: /* andcx */
         if ((known_reg_is_b ? ~value : value) == 0)
            return write_gpr(inst.RA, 0, inst.Rc);
         break;
      case 28: /* andx */
         if (value == 0)
            return write_gpr(inst.RA, 0, inst.Rc);
         break;
      case 124: /* norx */
         if (value == 0xFFFFFFFF)
            return write_gpr(inst.RA, 0, inst.Rc);
         break;
      case 412: /* orcx */
         if ((known_reg_is_b ? ~value : value) == 0xFFFFFFFF)
            return write_gpr(inst.RA, 0xFFFFFFFF, inst.Rc);
         break;
      case 444: /* orx */
         if (value == 0xFFFFFFFF)
            return write_gpr(inst.RA, 0xFFFFFFFF, inst.Rc);
         break;
      case 476: /* nandx */
         if (value == 0)
            return write_gpr(inst.RA, 0xFFFFFFFF, inst.Rc);
         break;
      case 792: /* srawx */
         if (known_reg_is_b || value != 0)
            break;
         result       = write_gpr(inst.RA, 0, inst.Rc);
         result.carry = FLAG_CLEAR;
         return result;
      default:
         break;
   }

   return not_evaluated();
}

static const_prop_result_t eval_sb_identical(UGeckoInstruction inst)
{
   switch (inst.SUBOP10)
   {
      case 60:  /* andcx */
      case 316: /* xorx */
         return write_gpr(inst.RA, 0, inst.Rc);
      case 284: /* eqvx */
      case 412: /* orcx */
         return write_gpr(inst.RA, 0xFFFFFFFF, inst.Rc);
      default:
         return not_evaluated();
   }
}

/* input s, b -> output a */
static const_prop_result_t eval_sb(const const_prop_t *cp, UGeckoInstruction inst)
{
   const_prop_result_t result;
   const bool has_s = const_prop_has(cp, inst.RS);
   const bool has_b = const_prop_has(cp, inst.RB);
   const u32 s      = cp->gpr_values[inst.RS];
   const u32 b      = cp->gpr_values[inst.RB];
   u32 a;

   if (!has_s || !has_b)
   {
      if (has_s)
         return eval_sb_one_known(inst, s, false);
      if (has_b)
         return eval_sb_one_known(inst, b, true);
      if (inst.RS == inst.RB)
         return eval_sb_identical(inst);
      return not_evaluated();
   }

   switch (inst.SUBOP10)
   {
      case 24: /* slwx */
         a = (b & 0x20) ? 0 : s << (b & 0x1f);
         break;
      case 28: /* andx */
         a = s & b;
         break;
      case 60: /* andcx */
         a = s & ~b;
         break;
      case 124: /* norx */
         a = ~(s | b);
         break;
      case 284: /* eqvx */
         a = ~(s ^ b);
         break;
      case 316: /* xorx */
         a = s ^ b;
         break;
      case 412: /* orcx */
         a = s | ~b;
         break;
      case 444: /* orx */
         a = s | b;
         break;
      case 476: /* nandx */
         a = ~(s & b);
         break;
      case 536: /* srwx */
         a = (b & 0x20) ? 0 : s >> (b & 0x1f);
         break;
      case 792: /* srawx: the bits shifted out are left in the low half */
      {
         const u64 temp = (u64)((s64)((u64)s << 32) >> (b & 0x3f));
         a              = (u32)(temp >> 32);
         result         = write_gpr(inst.RA, a, inst.Rc);
         result.carry   = write_flag(((u32)temp & a) != 0);
         return result;
      }
      default:
         return not_evaluated();
   }

   return write_gpr(inst.RA, a, inst.Rc);
}

static const_prop_result_t eval_table31(const const_prop_t *cp, UGeckoInstruction inst, u64 flags)
{
   if (flags & FL_IN_B)
   {
      if (flags & FL_OUT_D)
         return eval_ab(cp, inst, flags);
      return eval_sb(cp, inst);
   }

   if (inst.SUBOP10 == 104 || inst.SUBOP10 == 616) /* negx, negox */
      return eval_negx(cp, inst, flags);
   return eval_s(cp, inst);
}

const_prop_result_t const_prop_evaluate(const const_prop_t *cp, UGeckoInstruction inst, u64 flags)
{
   switch (inst.OPCD)
   {
      case 7: /* mulli */
         return eval_mul_imm(cp, inst);
      case 8: /* subfic */
         return eval_sub_imm_carry(cp, inst);
      case 12: /* addic */
      case 13: /* addic. */
         return eval_add_imm_carry(cp, inst);
      case 14: /* addi */
      case 15: /* addis */
         return eval_add_imm(cp, inst);
      case 20: /* rlwimix */
         return eval_rlwimix(cp, inst);
      case 21: /* rlwinmx */
         return eval_rlwinmx_rlwnmx(cp, inst, inst.SH);
      case 23: /* rlwnmx */
         if (!const_prop_has(cp, inst.RB))
            return not_evaluated();
         return eval_rlwinmx_rlwnmx(cp, inst, cp->gpr_values[inst.RB] & 0x1F);
      case 24: /* ori */
      case 25: /* oris */
      case 26: /* xori */
      case 27: /* xoris */
      case 28: /* andi. */
      case 29: /* andis. */
         return eval_bitwise_imm(cp, inst);
      case 31:
         return eval_table31(cp, inst, flags);
      default:
         return not_evaluated();
   }
}
