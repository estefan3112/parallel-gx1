/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"

/* A GQR's scale, 6 bits with a sign: a store multiplies by 2 to the power of it, and a load
 * divides */
static INLINE s32 get_scale(u32 scale)
{
   return (s32)(scale ^ 0x20) - 0x20;
}

static INLINE float power_of_two(s32 exponent)
{
   return common_float_from_bits((u32)(exponent + 127) << 23);
}

static void unknown_type(void)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
         "PS dequantize - unknown type to read\n\nIgnore and continue?"))
      Crash();
}

/* The value scaled, held to what the type holds and cut to an integer; 0 for a NaN */
static INLINE s32 scale_and_clamp(double value, float scale, s32 min, s32 max)
{
   const float scaled = (float)value * scale;
   if (scaled >= (float)max)
      return max;
   if (scaled > (float)min)
      return (s32)scaled;
   return scaled <= (float)min ? min : 0;
}

/* Stores one register, or its first half for a single, as the GQR has it. The two halves are
 * written as one access. */
static void quantize(mmu_t *mmu, const ppc_state_t *state, u32 addr, u32 gqr_index, u32 reg,
      bool single)
{
   const ppc_ps_t *ps = &state->ps[reg];
   s32 min, max, ps0;
   float scale;
   UGQR gqr;
   gqr.Hex = state->spr[SPR_GQR0 + gqr_index];

   switch (gqr.st_type)
   {
      case QUANTIZE_FLOAT:
         if (single)
            mmu_write_u32(mmu, convert_to_single_ftz(ps->ps0), addr);
         else
            mmu_write_u64(mmu, (u64)convert_to_single_ftz(ps->ps0) << 32
                  | convert_to_single_ftz(ps->ps1), addr);
         return;
      case QUANTIZE_U8:
         min = 0;
         max = 0xff;
         break;
      case QUANTIZE_U16:
         min = 0;
         max = 0xffff;
         break;
      case QUANTIZE_S8:
         min = -0x80;
         max = 0x7f;
         break;
      case QUANTIZE_S16:
         min = -0x8000;
         max = 0x7fff;
         break;
      default:
         unknown_type();
         return;
   }

   scale = power_of_two(get_scale(gqr.st_scale));
   ps0   = scale_and_clamp(ppc_bits_double(ps->ps0), scale, min, max);
   if (gqr.st_type == QUANTIZE_U8 || gqr.st_type == QUANTIZE_S8)
   {
      if (single)
         mmu_write_u8(mmu, (u32)ps0 & 0xff, addr);
      else
      {
         const s32 ps1 = scale_and_clamp(ppc_bits_double(ps->ps1), scale, min, max);
         mmu_write_u16(mmu, ((u32)ps0 & 0xff) << 8 | ((u32)ps1 & 0xff), addr);
      }
   }
   else if (single)
      mmu_write_u16(mmu, (u32)ps0 & 0xffff, addr);
   else
   {
      const s32 ps1 = scale_and_clamp(ppc_bits_double(ps->ps1), scale, min, max);
      mmu_write_u32(mmu, (u32)ps0 << 16 | ((u32)ps1 & 0xffff), addr);
   }
}

/* Loads a register, or its first half for a single, and a 1 in the other. Nothing changes at a
 * DSI: false. */
static bool dequantize(mmu_t *mmu, ppc_state_t *state, u32 addr, u32 gqr_index, u32 reg,
      bool single)
{
   u32 half0 = 0;
   u32 half1 = 0;
   float scale;
   UGQR gqr;
   gqr.Hex = state->spr[SPR_GQR0 + gqr_index];

   /* The two halves are read as one access */
   switch (gqr.ld_type)
   {
      case QUANTIZE_FLOAT:
         if (single)
         {
            half0 = mmu_read_u32(mmu, addr);
            half1 = 0x3f800000; /* 1.0 */
         }
         else
         {
            const u64 value = mmu_read_u64(mmu, addr);
            half0           = (u32)(value >> 32);
            half1           = (u32)value;
         }
         if (state->Exceptions & EXCEPTION_DSI)
            return false;
         ppc_set_ps_bits(&state->ps[reg], convert_to_double(half0), convert_to_double(half1));
         return true;
      case QUANTIZE_U8:
      case QUANTIZE_S8:
         if (single)
            half0 = mmu_read_u8(mmu, addr);
         else
         {
            const u32 value = mmu_read_u16(mmu, addr);
            half0           = value >> 8;
            half1           = value & 0xff;
         }
         if (gqr.ld_type == QUANTIZE_S8)
         {
            half0 = (u32)(s32)(s8)half0;
            half1 = (u32)(s32)(s8)half1;
         }
         break;
      case QUANTIZE_U16:
      case QUANTIZE_S16:
         if (single)
            half0 = mmu_read_u16(mmu, addr);
         else
         {
            const u32 value = mmu_read_u32(mmu, addr);
            half0           = value >> 16;
            half1           = value & 0xffff;
         }
         if (gqr.ld_type == QUANTIZE_S16)
         {
            half0 = (u32)(s32)(s16)half0;
            half1 = (u32)(s32)(s16)half1;
         }
         break;
      default:
         unknown_type();
         if (state->Exceptions & EXCEPTION_DSI)
            return false;
         ppc_set_ps_bits(&state->ps[reg], 0, 0);
         return true;
   }

   if (state->Exceptions & EXCEPTION_DSI)
      return false;

   /* The results are finite and normal numbers, so they can just be made doubles */
   scale = power_of_two(-get_scale(gqr.ld_scale));
   ppc_set_ps(&state->ps[reg], (float)(s32)half0 * scale,
         single ? 1.0 : (float)(s32)half1 * scale);
   return true;
}

static INLINE u32 get_ea_x(const ppc_state_t *state, UGeckoInstruction inst)
{
   return (inst.RA ? state->gpr[inst.RA] : 0) + state->gpr[inst.RB];
}

/* Whether the forms that are not indexed may run; raises the exception where not */
static INLINE bool is_lsqe(ppc_state_t *state)
{
   if (HID2(*state).LSQE)
      return true;
   raise_program(state, PROGRAM_EXCEPTION_ILLEGAL);
   return false;
}

void interp_psq_l(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = (inst.RA ? state->gpr[inst.RA] : 0) + (u32)inst.SIMM_12;
   if (is_lsqe(state))
      dequantize(interpreter->mmu, state, ea, inst.I, inst.RD, inst.W);
}

void interp_psq_lu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = state->gpr[inst.RA] + (u32)inst.SIMM_12;
   if (is_lsqe(state) && dequantize(interpreter->mmu, state, ea, inst.I, inst.RD, inst.W))
      state->gpr[inst.RA] = ea;
}

void interp_psq_st(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = (inst.RA ? state->gpr[inst.RA] : 0) + (u32)inst.SIMM_12;
   if (is_lsqe(state))
      quantize(interpreter->mmu, state, ea, inst.I, inst.RS, inst.W);
}

void interp_psq_stu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = state->gpr[inst.RA] + (u32)inst.SIMM_12;
   if (!is_lsqe(state))
      return;
   quantize(interpreter->mmu, state, ea, inst.I, inst.RS, inst.W);
   if (!(state->Exceptions & EXCEPTION_DSI))
      state->gpr[inst.RA] = ea;
}

void interp_psq_lx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   dequantize(interpreter->mmu, state, get_ea_x(state, inst), inst.Ix, inst.RD, inst.Wx);
}

void interp_psq_stx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   quantize(interpreter->mmu, state, get_ea_x(state, inst), inst.Ix, inst.RS, inst.Wx);
}

void interp_psq_lux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = state->gpr[inst.RA] + state->gpr[inst.RB];
   if (dequantize(interpreter->mmu, state, ea, inst.Ix, inst.RD, inst.Wx))
      state->gpr[inst.RA] = ea;
}

void interp_psq_stux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = state->gpr[inst.RA] + state->gpr[inst.RB];
   quantize(interpreter->mmu, state, ea, inst.Ix, inst.RS, inst.Wx);
   if (!(state->Exceptions & EXCEPTION_DSI))
      state->gpr[inst.RA] = ea;
}
