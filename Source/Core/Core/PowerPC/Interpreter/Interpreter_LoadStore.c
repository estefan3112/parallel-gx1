/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"

#include "Core/Config/MainSettings.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* ---- Addresses: of an immediate or, in the forms ending in x, a register added to rA, or to 0
 * for r0 unless the form updates rA */

static INLINE u32 get_ea(const ppc_state_t *state, UGeckoInstruction inst)
{
   return (inst.RA ? state->gpr[inst.RA] : 0) + (u32)inst.SIMM_16;
}

static INLINE u32 get_ea_u(const ppc_state_t *state, UGeckoInstruction inst)
{
   return state->gpr[inst.RA] + (u32)inst.SIMM_16;
}

static INLINE u32 get_ea_x(const ppc_state_t *state, UGeckoInstruction inst)
{
   return (inst.RA ? state->gpr[inst.RA] : 0) + state->gpr[inst.RB];
}

static INLINE u32 get_ea_ux(const ppc_state_t *state, UGeckoInstruction inst)
{
   return state->gpr[inst.RA] + state->gpr[inst.RB];
}

/* Whether the address is a word's; raises the exception where not */
static INLINE bool is_aligned(ppc_state_t *state, u32 address)
{
   if (!(address & 3))
      return true;
   raise_alignment(state, address);
   return false;
}

/* ---- What a load or store ends with: nothing changes where it raised a DSI */

static INLINE void end_load(ppc_state_t *state, UGeckoInstruction inst, u32 value)
{
   if (!(state->Exceptions & EXCEPTION_DSI))
      state->gpr[inst.RD] = value;
}

static INLINE void end_load_u(ppc_state_t *state, UGeckoInstruction inst, u32 value, u32 address)
{
   if (!(state->Exceptions & EXCEPTION_DSI))
   {
      state->gpr[inst.RD] = value;
      state->gpr[inst.RA] = address;
   }
}

static INLINE void end_store_u(ppc_state_t *state, UGeckoInstruction inst, u32 address)
{
   if (!(state->Exceptions & EXCEPTION_DSI))
      state->gpr[inst.RA] = address;
}

static INLINE u32 sign_extend_u16(u32 value)
{
   return (u32)(s32)(s16)value;
}

/* ---- Integer loads */

void interp_lbz(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u8(interpreter->mmu, get_ea(state, inst)));
}

void interp_lbzx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u8(interpreter->mmu, get_ea_x(state, inst)));
}

void interp_lbzu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   end_load_u(state, inst, mmu_read_u8(interpreter->mmu, address), address);
}

void interp_lbzux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   end_load_u(state, inst, mmu_read_u8(interpreter->mmu, address), address);
}

void interp_lha(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, sign_extend_u16(mmu_read_u16(interpreter->mmu, get_ea(state, inst))));
}

void interp_lhax(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, sign_extend_u16(mmu_read_u16(interpreter->mmu, get_ea_x(state, inst))));
}

void interp_lhau(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   end_load_u(state, inst, sign_extend_u16(mmu_read_u16(interpreter->mmu, address)), address);
}

void interp_lhaux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   end_load_u(state, inst, sign_extend_u16(mmu_read_u16(interpreter->mmu, address)), address);
}

void interp_lhz(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u16(interpreter->mmu, get_ea(state, inst)));
}

void interp_lhzx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u16(interpreter->mmu, get_ea_x(state, inst)));
}

void interp_lhzu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   end_load_u(state, inst, mmu_read_u16(interpreter->mmu, address), address);
}

void interp_lhzux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   end_load_u(state, inst, mmu_read_u16(interpreter->mmu, address), address);
}

void interp_lhbrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst,
         common_swap16((u16)mmu_read_u16(interpreter->mmu, get_ea_x(state, inst))));
}

void interp_lwz(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u32(interpreter->mmu, get_ea(state, inst)));
}

void interp_lwzx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, mmu_read_u32(interpreter->mmu, get_ea_x(state, inst)));
}

void interp_lwzu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   end_load_u(state, inst, mmu_read_u32(interpreter->mmu, address), address);
}

void interp_lwzux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   end_load_u(state, inst, mmu_read_u32(interpreter->mmu, address), address);
}

void interp_lwbrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   end_load(state, inst, common_swap32(mmu_read_u32(interpreter->mmu, get_ea_x(state, inst))));
}

/* ---- Integer stores */

void interp_stb(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u8(interpreter->mmu, state->gpr[inst.RS], get_ea(state, inst));
}

void interp_stbx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u8(interpreter->mmu, state->gpr[inst.RS], get_ea_x(state, inst));
}

void interp_stbu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   mmu_write_u8(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_stbux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   mmu_write_u8(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_sth(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u16(interpreter->mmu, state->gpr[inst.RS], get_ea(state, inst));
}

void interp_sthx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u16(interpreter->mmu, state->gpr[inst.RS], get_ea_x(state, inst));
}

void interp_sthu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   mmu_write_u16(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_sthux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   mmu_write_u16(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_sthbrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u16_swap(interpreter->mmu, state->gpr[inst.RS], get_ea_x(state, inst));
}

void interp_stw(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], get_ea(state, inst));
}

void interp_stwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], get_ea_x(state, inst));
}

void interp_stwu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_stwux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], address);
   end_store_u(state, inst, address);
}

void interp_stwbrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   mmu_write_u32_swap(interpreter->mmu, state->gpr[inst.RS], get_ea_x(state, inst));
}

/* ---- Floating point loads and stores. These return whether the address may be put in rA. */

static bool load_double(interpreter_t *interpreter, u32 fd, u32 address)
{
   ppc_state_t *state = interpreter->ppc_state;
   u64 value;
   if (!is_aligned(state, address))
      return false;
   value = mmu_read_u64(interpreter->mmu, address);
   if (state->Exceptions & EXCEPTION_DSI)
      return false;
   state->ps[fd].ps0 = value;
   return true;
}

static bool load_single(interpreter_t *interpreter, u32 fd, u32 address)
{
   ppc_state_t *state = interpreter->ppc_state;
   u64 value;
   if (!is_aligned(state, address))
      return false;
   value = convert_to_double(mmu_read_u32(interpreter->mmu, address));
   if (state->Exceptions & EXCEPTION_DSI)
      return false;
   ppc_set_ps_bits(&state->ps[fd], value, value);
   return true;
}

static bool store_double(interpreter_t *interpreter, u32 fs, u32 address)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (!is_aligned(state, address))
      return false;
   mmu_write_u64(interpreter->mmu, state->ps[fs].ps0, address);
   return !(state->Exceptions & EXCEPTION_DSI);
}

static bool store_word(interpreter_t *interpreter, u32 value, u32 address)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (!is_aligned(state, address))
      return false;
   mmu_write_u32(interpreter->mmu, value, address);
   return !(state->Exceptions & EXCEPTION_DSI);
}

void interp_lfd(interpreter_t *interpreter, UGeckoInstruction inst)
{
   load_double(interpreter, inst.FD, get_ea(interpreter->ppc_state, inst));
}

void interp_lfdx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   load_double(interpreter, inst.FD, get_ea_x(interpreter->ppc_state, inst));
}

void interp_lfdu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_u(interpreter->ppc_state, inst);
   if (load_double(interpreter, inst.FD, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_lfdux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_ux(interpreter->ppc_state, inst);
   if (load_double(interpreter, inst.FD, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_lfs(interpreter_t *interpreter, UGeckoInstruction inst)
{
   load_single(interpreter, inst.FD, get_ea(interpreter->ppc_state, inst));
}

void interp_lfsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   load_single(interpreter, inst.FD, get_ea_x(interpreter->ppc_state, inst));
}

void interp_lfsu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_u(interpreter->ppc_state, inst);
   if (load_single(interpreter, inst.FD, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_lfsux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_ux(interpreter->ppc_state, inst);
   if (load_single(interpreter, inst.FD, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_stfd(interpreter_t *interpreter, UGeckoInstruction inst)
{
   store_double(interpreter, inst.FS, get_ea(interpreter->ppc_state, inst));
}

void interp_stfdx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   store_double(interpreter, inst.FS, get_ea_x(interpreter->ppc_state, inst));
}

void interp_stfdu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_u(interpreter->ppc_state, inst);
   if (store_double(interpreter, inst.FS, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_stfdux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_ux(interpreter->ppc_state, inst);
   if (store_double(interpreter, inst.FS, address))
      interpreter->ppc_state->gpr[inst.RA] = address;
}

void interp_stfs(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   store_word(interpreter, convert_to_single(state->ps[inst.FS].ps0), get_ea(state, inst));
}

void interp_stfsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   store_word(interpreter, convert_to_single(state->ps[inst.FS].ps0), get_ea_x(state, inst));
}

void interp_stfsu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_u(state, inst);
   if (store_word(interpreter, convert_to_single(state->ps[inst.FS].ps0), address))
      state->gpr[inst.RA] = address;
}

void interp_stfsux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_ux(state, inst);
   if (store_word(interpreter, convert_to_single(state->ps[inst.FS].ps0), address))
      state->gpr[inst.RA] = address;
}

/* Stores Floating points into Integers indeXed */
void interp_stfiwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   store_word(interpreter, (u32)state->ps[inst.FS].ps0, get_ea_x(state, inst));
}

/* ---- Several registers */

/* FIXME: lmw should do a total rollback if a DSI occurs */
void interp_lmw(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   u32 address        = get_ea(state, inst);
   u32 i;

   if ((address & 3) != 0 || state->msr.LE)
   {
      raise_alignment(state, address);
      return;
   }

   for (i = inst.RD; i <= 31; i++, address += 4)
   {
      const u32 value = mmu_read_u32(interpreter->mmu, address);
      if (state->Exceptions & EXCEPTION_DSI)
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "DSI exception in lmw");
         return;
      }
      state->gpr[i] = value;
   }
}

/* FIXME: stmw should do a total rollback if a DSI occurs */
void interp_stmw(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   u32 address        = get_ea(state, inst);
   u32 i;

   if ((address & 3) != 0 || state->msr.LE)
   {
      raise_alignment(state, address);
      return;
   }

   for (i = inst.RS; i <= 31; i++, address += 4)
   {
      mmu_write_u32(interpreter->mmu, state->gpr[i], address);
      if (state->Exceptions & EXCEPTION_DSI)
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "DSI exception in stmw");
         return;
      }
   }
}

/* The bytes from address into the registers from reg on, which wrap around; false at a DSI.
 * FIXME: Should rollback if a DSI occurs */
static bool load_string(interpreter_t *interpreter, u32 address, u32 size, u32 reg)
{
   ppc_state_t *state = interpreter->ppc_state;
   u32 n;

   for (n = 0; n < size; n++)
   {
      const u32 r = (reg + (n >> 2)) & 0x1f;
      u32 value;

      if ((n & 3) == 0)
         state->gpr[r] = 0;

      value = mmu_read_u8(interpreter->mmu, address + n) << (24 - ((n & 3) << 3));
      if (state->Exceptions & EXCEPTION_DSI)
         return false;
      state->gpr[r] |= value;
   }
   return true;
}

/* lswi - bizarro string instruction */
void interp_lswi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = inst.RA ? state->gpr[inst.RA] : 0;

   if (state->msr.LE)
      raise_alignment(state, ea);
   else if (!load_string(interpreter, ea, inst.NB ? inst.NB : 32, inst.RD))
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "DSI exception in lsw.");
}

void interp_lswx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = get_ea_x(state, inst);

   /* Confirmed by hardware test that the zero case doesn't zero gpr[r]
    * Not64 (Homebrew N64 Emulator for Wii) triggers the DSI. */
   if (state->msr.LE)
      raise_alignment(state, ea);
   else if (!load_string(interpreter, ea, state->xer_stringctrl & 0xff, inst.RD))
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "DSI exception in lswx");
}

void interp_stswi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = inst.RA ? state->gpr[inst.RA] : 0;

   if (state->msr.LE)
      raise_alignment(state, ea);
   else
      interp_helper_store_string(interpreter, ea, inst.NB ? inst.NB : 32, inst.RS);
}

void interp_stswx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 ea       = get_ea_x(state, inst);

   if (state->msr.LE)
      raise_alignment(state, ea);
   else
      interp_helper_store_string(interpreter, ea, state->xer_stringctrl & 0xff, inst.RS);
}

/* Helper for stswi/stswx, the oddball store string instructions.
 *
 * If we ask the MMU code to write to uncached memory and the start or end address isn't divisible
 * by 4, it results in surrounding bytes getting overwritten. stswi/stswx should never trigger
 * this behavior, so we need to be careful to only use 32-bit writes with proper alignment here.
 *
 * TODO: How should DSI exceptions in the middle of the instruction be handled? */
void interp_helper_store_string(interpreter_t *interpreter, u32 ea, u32 n, u32 r)
{
   ppc_state_t *state           = interpreter->ppc_state;
   const u32 misalignment_bytes = ea & 3;
   const u32 misalignment_bits  = misalignment_bytes * 8;
   const u64 high_mask          = UINT64_C(0xffffffff00000000);
   u32 current_address          = ea & ~3u;
   u64 current_value            = 0;

   if (misalignment_bytes != 0)
   {
      /* Handle misalignment at start */
      current_value = mmu_read_u32(interpreter->mmu, current_address);
      if (state->Exceptions & EXCEPTION_DSI)
         return;
      current_value  = (current_value << misalignment_bits) & high_mask;
      n             += misalignment_bytes;
   }

   while (n >= 4)
   {
      current_value |= state->gpr[r];
      mmu_write_u32(interpreter->mmu, (u32)(current_value >> misalignment_bits), current_address);
      if (state->Exceptions & EXCEPTION_DSI)
         return;

      current_value  <<= 32;
      current_address += 4;
      n               -= 4;
      r                = (r + 1) & 0x1f; /* wrap */
   }

   if (n != 0)
   {
      u32 kept;

      /* Handle misalignment at end */
      if (n > misalignment_bytes)
      {
         current_value  |= state->gpr[r];
         current_value <<= (n - misalignment_bytes) * 8;
      }
      else
         current_value >>= (misalignment_bytes - n) * 8;

      kept = mmu_read_u32(interpreter->mmu, current_address) << (n * 8);
      if (state->Exceptions & EXCEPTION_DSI)
         return;
      current_value = (current_value & high_mask) | kept;
      mmu_write_u32(interpreter->mmu, (u32)(current_value >> (n * 8)), current_address);
   }
}

/* ---- The following two instructions are for SMP communications. On a single
 * CPU, they cannot fail unless an interrupt happens in between. */

void interp_lwarx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);
   u32 value;

   if (!is_aligned(state, address))
      return;

   value = mmu_read_u32(interpreter->mmu, address);
   if (!(state->Exceptions & EXCEPTION_DSI))
   {
      state->gpr[inst.RD]    = value;
      state->reserve         = true;
      state->reserve_address = address;
   }
}

/* Stores Word Conditional indeXed */
void interp_stwcxd(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);
   u32 stored         = 0;

   if (!is_aligned(state, address))
      return;

   if (state->reserve && address == state->reserve_address)
   {
      mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], address);
      if (!(state->Exceptions & EXCEPTION_DSI))
      {
         state->reserve = false;
         stored         = PPC_CR_EQ;
      }
   }

   ppc_set_cr_field(state, 0, stored | state->xer_so_ov >> 1);
}

/* ---- The caches */

void interp_dcba(interpreter_t *interpreter, UGeckoInstruction inst)
{
   (void)interpreter;
   (void)inst;
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
         "dcba - Not implemented - not a Gekko instruction\n\nIgnore and continue?"))
      Crash();
}

/* Without the data cache emulated, its instructions have the JIT's code invalidated as a heuristic
 * to compensate for the lack of precise L1 icache emulation in the JIT. (Portable software should
 * use icbi consistently, but games aren't portable.) */
static INLINE bool is_dcache_emulated(interpreter_t *interpreter, u32 address)
{
   if (interpreter->ppc_state->m_enable_dcache)
      return true;
   jiti_invalidate_icache_line(core_system_jit_interface(interpreter->system), address);
   return false;
}

void interp_dcbf(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_x(interpreter->ppc_state, inst);
   if (is_dcache_emulated(interpreter, address))
      mmu_flush_dcache_line(interpreter->mmu, address);
}

void interp_dcbi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_x(interpreter->ppc_state, inst);
   if (is_privileged(interpreter->ppc_state) && is_dcache_emulated(interpreter, address))
      mmu_invalidate_dcache_line(interpreter->mmu, address);
}

void interp_dcbst(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const u32 address = get_ea_x(interpreter->ppc_state, inst);
   if (is_dcache_emulated(interpreter, address))
      mmu_store_dcache_line(interpreter->mmu, address);
}

/* These instructions hint that it might be optimal to prefetch the specified cache line into the
 * data cache. But the CPU is never guaranteed to do this fetch, and in practice it's not more
 * performant to emulate it. */

void interp_dcbt(interpreter_t *interpreter, UGeckoInstruction inst)
{
   (void)interpreter;
   (void)inst;
}

void interp_dcbtst(interpreter_t *interpreter, UGeckoInstruction inst)
{
   (void)interpreter;
   (void)inst;
}

void interp_dcbz(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);

   if (!HID0(*state).DCE)
   {
      raise_alignment(state, address);
      return;
   }

   /* Hack to stop dcbz/dcbi over low MEM1 trashing memory. This is not needed if data cache
    * emulation is enabled. */
   if (!state->m_enable_dcache && address >= 0x80000000 && address < 0x80008000
         && config_get_bool(&MAIN_LOW_DCBZ_HACK))
      return;

   mmu_clear_dcache_line(interpreter->mmu, address & ~31u);
}

void interp_dcbz_l(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);

   if (!HID2(*state).LCE)
      raise_program(state, PROGRAM_EXCEPTION_ILLEGAL);
   else if (!HID0(*state).DCE)
      raise_alignment(state, address);
   else
      mmu_clear_dcache_line(interpreter->mmu, address & ~31u);
}

void interp_icbi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* TODO: Raise DSI if translation fails (except for direct-store segments). */
   ppc_invalidate_instruction(core_system_ppc(interpreter->system),
         get_ea_x(interpreter->ppc_state, inst));
}

/* ---- eciwx/ecowx technically should access the specified device
 * We just do it instantly from ppc...and hey, it works! :D */

static bool is_external_access(ppc_state_t *state, u32 address)
{
   if (state->spr[SPR_EAR] & 0x80000000)
      return is_aligned(state, address);
   raise_dsi(state, address);
   return false;
}

void interp_eciwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);
   if (is_external_access(state, address))
      end_load(state, inst, mmu_read_u32(interpreter->mmu, address));
}

void interp_ecowx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 address  = get_ea_x(state, inst);
   if (is_external_access(state, address))
      mmu_write_u32(interpreter->mmu, state->gpr[inst.RS], address);
}

/* ---- Order and translation */

void interp_eieio(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* Basically ensures that loads/stores before this instruction
    * have completed (in order) before executing the next op.
    * Prevents real ppc from "smartly" reordering loads/stores
    * But (at least in interpreter) we do everything realtime anyways. */
   (void)interpreter;
   (void)inst;
}

void interp_sync(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* ignored */
   (void)interpreter;
   (void)inst;
}

void interp_tlbie(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (is_privileged(state))
      mmu_invalidate_tlb_entry(interpreter->mmu, state->gpr[inst.RB]);
}

void interp_tlbsync(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* Ignored, but for the exception */
   (void)inst;
   (void)is_privileged(interpreter->ppc_state);
}
