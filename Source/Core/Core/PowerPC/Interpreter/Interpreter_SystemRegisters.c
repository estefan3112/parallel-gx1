/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* The mask of the 4-bit fields whose bits are set in fields */
static INLINE u32 get_field_mask(u32 fields)
{
   u32 mask = 0;
   u32 i;
   for (i = 0; i < 8; i++)
   {
      if (fields & (1u << i))
         mask |= 0xfu << (i * 4);
   }
   return mask;
}

/* ---- The FPSCR */

static void update_fpscr(ppc_state_t *state)
{
   fp_update_summary(state);
   ppc_rounding_mode_updated(state);
}

/* After a write of the FPSCR */
static INLINE void end_fpscr_write(ppc_state_t *state, UGeckoInstruction inst)
{
   update_fpscr(state);
   if (inst.Rc)
      ppc_update_cr1(state);
}

void interp_mtfsb0x(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   state->fpscr.Hex  &= ~(0x80000000u >> inst.CRBD);
   end_fpscr_write(state, inst);
}

/* This instruction can affect FX */
void interp_mtfsb1x(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 bit      = 0x80000000u >> inst.CRBD;

   if (bit & FPSCR_ANY_X)
      fp_set_exception(state, bit);
   else
      state->fpscr.Hex |= bit & FPSCR_WRITE_MASK;
   end_fpscr_write(state, inst);
}

void interp_mtfsfix(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 shift    = 4 * inst.CRFD;
   const u32 mask     = 0xf0000000u >> shift;
   const u32 imm      = (inst.hex << 16 & 0xf0000000u) >> shift;

   state->fpscr.Hex = ((state->fpscr.Hex & ~mask) | imm) & FPSCR_WRITE_MASK;
   end_fpscr_write(state, inst);
}

void interp_mtfsfx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 mask     = get_field_mask(inst.FM);
   const u32 value    = (u32)state->ps[inst.FB].ps0;

   state->fpscr.Hex = ((state->fpscr.Hex & ~mask) | (value & mask)) & FPSCR_WRITE_MASK;
   end_fpscr_write(state, inst);
}

void interp_mcrfs(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 shift    = 4 * (7 - inst.CRFS);
   const u32 flags    = state->fpscr.Hex >> shift & 0xf;

   /* If any exception bits were read, clear them */
   state->fpscr.Hex &= ~((0xfu << shift) & (FPSCR_FX | FPSCR_ANY_X));
   update_fpscr(state);

   ppc_set_cr_field(state, inst.CRFD, flags);
}

void interp_mffsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = UINT64_C(0xfff8000000000000) | state->fpscr.Hex;
   if (inst.Rc)
      ppc_update_cr1(state);
}

/* ---- The CR */

void interp_mcrxr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   ppc_set_cr_field(state, inst.CRFD, ppc_xer(state) >> 28);
   state->xer_ca    = 0;
   state->xer_so_ov = 0;
}

void interp_mfcr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   interpreter->ppc_state->gpr[inst.RD] = ppc_cr(interpreter->ppc_state);
}

void interp_mtcrf(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 value    = state->gpr[inst.RS];
   if (inst.CRM == 0xff)
      ppc_set_cr(state, value);
   else
   {
      const u32 mask = get_field_mask(inst.CRM);
      ppc_set_cr(state, (ppc_cr(state) & ~mask) | (value & mask));
   }
}

void interp_mcrf(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   ppc_set_cr_field(state, inst.CRFD, ppc_cr_field(state, inst.CRFS));
}

void interp_crand(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, a & b);
}

void interp_crandc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, a & (1 ^ b));
}

void interp_creqv(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, 1 ^ (a ^ b));
}

void interp_crnand(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, 1 ^ (a & b));
}

void interp_crnor(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, 1 ^ (a | b));
}

void interp_cror(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, a | b);
}

void interp_crorc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, a | (1 ^ b));
}

void interp_crxor(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ppc_cr_bit(state, inst.CRBA);
   const u32 b        = ppc_cr_bit(state, inst.CRBB);
   ppc_set_cr_bit(state, inst.CRBD, a ^ b);
}

/* ---- The MSR and the segment registers */

void interp_mfmsr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (is_privileged(state))
      state->gpr[inst.RD] = state->msr.Hex;
}

void interp_mtmsr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (!is_privileged(state))
      return;

   state->msr.Hex = state->gpr[inst.RS];
   ppc_msr_updated(core_system_ppc(interpreter->system));

   /* FE0/FE1 may have been set */
   fp_check_exceptions(state);
   interp_check_exceptions(interpreter);
}

void interp_mfsr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (is_privileged(state))
      state->gpr[inst.RD] = state->sr[inst.SR];
}

void interp_mfsrin(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (is_privileged(state))
      state->gpr[inst.RD] = state->sr[state->gpr[inst.RB] >> 28];
}

void interp_mtsr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (!is_privileged(state))
      return;
   state->sr[inst.SR] = state->gpr[inst.RS];
   mmu_sr_updated(interpreter->mmu);
}

void interp_mtsrin(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (!is_privileged(state))
      return;
   state->sr[state->gpr[inst.RB] >> 28] = state->gpr[inst.RS];
   mmu_sr_updated(interpreter->mmu);
}

void interp_isync(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* shouldn't do anything */
   (void)interpreter;
   (void)inst;
}

/* ---- The special purpose registers */

void interp_mftb(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* TBR is where SPR is, and names SPR_TL or SPR_TU */
   interp_mfspr(interpreter, inst);
}

void interp_mfspr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 index    = inst.SPRU << 5 | inst.SPRL;
   u32 value;

   /* XER, LR, CTR, and timebase halves are the only ones available in user mode. */
   if (index != SPR_XER && index != SPR_LR && index != SPR_CTR && index != SPR_TL
         && index != SPR_TU && !is_privileged(state))
      return;

   switch (index)
   {
      case SPR_DEC:
         if (!(state->spr[index] & 0x80000000)) /* We are still decrementing */
            state->spr[index] = st_fake_decrementer(core_system_timers(interpreter->system));
         break;

      case SPR_TL:
      case SPR_TU:
         ppc_write_full_time_base_value(core_system_ppc(interpreter->system),
               st_fake_time_base(core_system_timers(interpreter->system)));
         break;

      case SPR_WPAR:
         /* The bottom, read-only bit checks if the buffer is not empty.
          * GXRedirectWriteGatherPipe and GXRestoreWriteGatherPipe (used for display lists) wait for
          * this bit to be cleared before writing to SPR_WPAR again (with a value of 0x0c00800 (aka
          * GATHER_PIPE_PHYSICAL_ADDRESS)).
          * Currently, we always treat the buffer as not empty, as the exact behavior is unclear
          * (and games that use display lists will hang if the bit doesn't eventually become
          * zero). */
         if (gp_fifo_is_bne(core_system_gp_fifo(interpreter->system)))
            state->spr[index] |= 1;
         else
            state->spr[index] &= ~1u;
         break;

      case SPR_XER:
         state->spr[index] = ppc_xer(state);
         break;

      case SPR_UPMC1:
         state->spr[index] = state->spr[SPR_PMC1];
         break;

      case SPR_UPMC2:
         state->spr[index] = state->spr[SPR_PMC2];
         break;

      case SPR_UPMC3:
         state->spr[index] = state->spr[SPR_PMC3];
         break;

      case SPR_UPMC4:
         state->spr[index] = state->spr[SPR_PMC4];
         break;
   }

   value = state->spr[index];
   /* A strange quirk: reading back this register on hardware will always have the TE (Translation
    * enabled) bit set to 0 (despite the bit appearing to function normally when set). This does
    * not apply to the DABR. */
   if (index == SPR_IABR)
      value &= ~1u;
   state->gpr[inst.RD] = value;
}

/* The comparison with a threshold that THRM1 or THRM2 holds, as THRM3 enables it.
 * TODO: Support thermal interrupts when enabled. */
static void update_thermal_reg(const ppc_state_t *state, UReg_THRM12 *reg)
{
   const u32 simulated_temp = 42; /* degrees Celsius */

   if (!THRM3(*state).E || !reg->V)
      reg->TIV = 0;
   else
   {
      reg->TIV = 1;
      if (reg->TID)
         reg->TIN = simulated_temp < reg->THRESHOLD;
      else
         reg->TIN = simulated_temp > reg->THRESHOLD;
   }
}

static void hid0_written(interpreter_t *interpreter, u32 old_value)
{
   ppc_state_t *state = interpreter->ppc_state;
   UReg_HID0 old;
   old.Hex = old_value;

   if (HID0(*state).ICE != old.ICE)
      common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Instruction Cache Enable (HID0.ICE) = %u", (unsigned)HID0(*state).ICE);
   if (HID0(*state).ILOCK != old.ILOCK)
      common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Instruction Cache Lock (HID0.ILOCK) = %u", (unsigned)HID0(*state).ILOCK);
   if (HID0(*state).ICFI)
   {
      HID0(*state).ICFI = 0;
      common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Flush Instruction Cache! ICE=%u", (unsigned)HID0(*state).ICE);
      /* this is rather slow
       * most games do it only once during initialization */
      ppc_invalidate_instructions(core_system_ppc(interpreter->system));
   }
}

/* Locked cache<->Memory DMA
 * Total fake, we ignore that DMAs take time. */
static void dmal_written(interpreter_t *interpreter)
{
   ppc_state_t *state = interpreter->ppc_state;
   if (DMAL(*state).DMA_T)
   {
      const u32 mem_address   = (u32)DMAU(*state).MEM_ADDR << 5;
      const u32 cache_address = (u32)DMAL(*state).LC_ADDR << 5;
      u32 length              = DMAU(*state).DMA_LEN_U << 2 | DMAL(*state).DMA_LEN_L;

      if (length == 0)
         length = 128;
      if (DMAL(*state).DMA_LD)
         mmu_dma_memory_to_lc(interpreter->mmu, cache_address, mem_address, length);
      else
         mmu_dma_lc_to_memory(interpreter->mmu, mem_address, cache_address, length);
   }
   DMAL(*state).DMA_T = 0;
}

void interp_mtspr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   const u32 index     = inst.SPRU << 5 | inst.SPRL;
   const u32 value     = state->gpr[inst.RD];
   const u32 old_value = state->spr[index];

   /* XER, LR, and CTR are the only ones available to be written to in user mode */
   if (index != SPR_XER && index != SPR_LR && index != SPR_CTR && !is_privileged(state))
      return;

   state->spr[index] = value;

   /* Our DMA emulation is highly inaccurate - instead of properly emulating the queue
    * and so on, we simply make all DMA:s complete instantaneously. */

   switch (index)
   {
      case SPR_TL:
      case SPR_TU:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Illegal Write to TL/TU");
         break;

      case SPR_TL_W:
         TL(*state) = value;
         st_time_base_set(core_system_timers(interpreter->system));
         break;

      case SPR_TU_W:
         TU(*state) = value;
         st_time_base_set(core_system_timers(interpreter->system));
         break;

      case SPR_PVR:
         /* PVR is a read-only register so maintain its value. */
         state->spr[index] = old_value;
         break;

      case SPR_HID0:
         hid0_written(interpreter, old_value);
         break;

      case SPR_HID1:
         /* Despite being documented as a read-only register, it actually isn't. Bits
          * 0-4 (27-31 from a little endian perspective) are modifiable. The rest are not
          * affected, as those bits are reserved and ignore writes to them. */
         state->spr[index] = value & 0xF8000000;
         break;

      case SPR_HID2:
         /* TODO: disable write gather pipe if WPE not set
          * TODO: emulate locked cache and DMA bits.
          * Only the lower half of the register (upper half from a little endian perspective)
          * is modifiable, except for the DMAQL field. */
         state->spr[index] = (value & 0xF0FF0000) | (old_value & 0x0F000000);
         break;

      case SPR_HID4:
         if (old_value != value)
         {
            common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
                  "HID4 updated %x %x", (unsigned)old_value, (unsigned)value);
            mmu_ibat_updated(interpreter->mmu, true);
            mmu_dbat_updated(interpreter->mmu, true);
         }
         break;

      case SPR_WPAR:
         if (value != GATHER_PIPE_PHYSICAL_ADDRESS && !common_msg_alert(true, COMMON_MSG_WARNING,
               COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "Gather pipe changed to unexpected address %08x @ PC %08x\n\nIgnore and continue?",
               (unsigned)value, (unsigned)state->pc))
            Crash();
         gp_fifo_reset_gather_pipe(core_system_gp_fifo(interpreter->system));
         break;

      case SPR_DMAL:
         dmal_written(interpreter);
         break;

      case SPR_DEC:
         /* Top bit from 0 to 1 */
         if (!(old_value >> 31) && (value >> 31))
         {
            common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
                  "Software triggered Decrementer exception");
            state->Exceptions |= EXCEPTION_DECREMENTER;
         }
         st_decrementer_set(core_system_timers(interpreter->system));
         break;

      /* Page table base etc */
      case SPR_SDR:
         mmu_sdr_updated(interpreter->mmu);
         break;

      case SPR_XER:
         ppc_set_xer(state, value);
         break;

      case SPR_MMCR0:
      case SPR_MMCR1:
         ppc_mmcr_updated(state);
         break;

      case SPR_THRM1:
      case SPR_THRM2:
      case SPR_THRM3:
         /* We update both THRM1 and THRM2 when either of the 3 thermal control
          * registers are updated. THRM1 and THRM2 are independent, but THRM3 has
          * settings that impact both. */
         update_thermal_reg(state, &THRM1(*state));
         update_thermal_reg(state, &THRM2(*state));
         break;

      default:
         if (old_value == value)
            break;
         if (     (index >= SPR_DBAT0U && index <= SPR_DBAT3L)
               || (index >= SPR_DBAT4U && index <= SPR_DBAT7L))
         {
            common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
                  "DBAT updated %u %x %x", (unsigned)index, (unsigned)old_value,
                  (unsigned)value);
            mmu_dbat_updated(interpreter->mmu, true);
         }
         else if (     (index >= SPR_IBAT0U && index <= SPR_IBAT3L)
                    || (index >= SPR_IBAT4U && index <= SPR_IBAT7L))
         {
            common_log(COMMON_LOG_LINFO, COMMON_LOG_POWERPC, __FILE__, __LINE__,
                  "IBAT updated %u %x %x", (unsigned)index, (unsigned)old_value,
                  (unsigned)value);
            mmu_ibat_updated(interpreter->mmu, true);
         }
         break;
   }
}
