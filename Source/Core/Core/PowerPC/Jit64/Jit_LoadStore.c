/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/CPUDetect.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Jit64/JitAsm.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"

void jit64_lxxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;
   /* Determine memory access size and sign extend */
   int accessSize = 0;
   bool signExtend = false;
   bool byte_reversed = false;
   /* Determine whether this instruction updates inst.RA */
   bool update;
   /* Determine whether this instruction indexes with inst.RB */
   const bool indexed = inst.OPCD == 31;
   bool storeAddress = false;
   s32 loadOffset = 0;
   rc_reg_t Rd, opAddress, Ra_update;
   u32 registersInUse;

   JIT64_DISABLE(bJITLoadStoreOff);

   /* Skip disabled JIT instructions */
   JIT64_FALLBACK_IF(jit->base.bJITLoadStorelbzxOff && (inst.OPCD == 31) && (inst.SUBOP10 == 87));
   JIT64_FALLBACK_IF(jit->base.bJITLoadStorelXzOff
                     && ((inst.OPCD == 34) || (inst.OPCD == 40) || (inst.OPCD == 32)));
   JIT64_FALLBACK_IF(jit->base.bJITLoadStorelwzOff && (inst.OPCD == 32));

   switch (inst.OPCD)
   {
      case 32:
      /* lwz */
      case 33:
         /* lwzu */
         accessSize = 32;
         signExtend = false;
         break;

      case 34:
      /* lbz */
      case 35:
         /* lbzu */
         accessSize = 8;
         signExtend = false;
         break;

      case 40:
      /* lhz */
      case 41:
         /* lhzu */
         accessSize = 16;
         signExtend = false;
         break;

      case 42:
      /* lha */
      case 43:
         /* lhau */
         accessSize = 16;
         signExtend = true;
         break;

      case 31:
         switch (inst.SUBOP10)
         {
            case 534:
               /* lwbrx */
               byte_reversed = true;
            /* fall through */
            case 23:
            /* lwzx */
            case 55:
               /* lwzux */
               accessSize = 32;
               signExtend = false;
               break;

            case 87:
            /* lbzx */
            case 119:
               /* lbzux */
               accessSize = 8;
               signExtend = false;
               break;
            case 790:
               /* lhbrx */
               byte_reversed = true;
            /* fall through */
            case 279:
            /* lhzx */
            case 311:
               /* lhzux */
               accessSize = 16;
               signExtend = false;
               break;

            case 343:
            /* lhax */
            case 375:
               /* lhaux */
               accessSize = 16;
               signExtend = true;
               break;

            default:
               JIT64_REPORT("Invalid instruction", inst.hex);
         }
         break;

      default:
         JIT64_REPORT("Invalid instruction", inst.hex);
   }

   /* PowerPC has no 8-bit sign extended load, but x86 does, so merge extsb with the load if we find
    * it. */
   if (jit_base_can_merge_next_instructions(&jit->base, 1) && accessSize == 8
         && js->op[1].inst.OPCD == 31 && js->op[1].inst.SUBOP10 == 954
         && js->op[1].inst.RS == inst.RD && js->op[1].inst.RA == inst.RD && !js->op[1].inst.Rc)
   {
      js->downcountAmount++;
      js->skipInstructions = 1;
      signExtend = true;
   }

   if (inst.OPCD == 31)
      update =
            ((inst.SUBOP10 & 0x20) != 0) && (!rc_preg_is_imm(gpr, b) || rc_preg_imm32(gpr, b) != 0);
   else
      update = ((inst.OPCD & 1) != 0) && inst.SIMM_16 != 0;

   /* An update of no register, or of the one loaded, is no valid form: the interpreter does with
    * it what it does */
   JIT64_FALLBACK_IF(update && (!a || d == a));

   /* Prepare result */
   Rd = jit->base.jo.memcheck ? rc_revertable_bind(gpr, d, RC_WRITE) : rc_bind(gpr, d, RC_WRITE);

   /* Prepare address operand */
   opAddress = rc_none();
   if (!update && !a)
   {
      if (indexed)
      {
         opAddress = rc_bind_or_imm(gpr, b, RC_READ);
      }
      else
      {
         opAddress = rc_imm((u32)(s32)inst.SIMM_16);
      }
   }
   else
   {
      if (!indexed && rc_preg_is_imm(gpr, a) && !jit->base.jo.memcheck)
      {
         u32 val = rc_preg_imm32(gpr, a) + inst.SIMM_16;

         opAddress = rc_imm(val);
         if (update)
            rc_set_imm32(gpr, a, val, true);
      }
      else if (indexed && rc_preg_is_imm(gpr, a) && rc_preg_is_imm(gpr, b)
               && !jit->base.jo.memcheck)
      {
         u32 val = rc_preg_imm32(gpr, a) + rc_preg_imm32(gpr, b);

         opAddress = rc_imm(val);
         if (update)
            rc_set_imm32(gpr, a, val, true);
      }
      else
      {
         /* If we're using reg+reg mode and b is an immediate, pretend we're using constant
          * offset mode */
         const bool use_constant_offset = !indexed || rc_preg_is_imm(gpr, b);

         s32 offset = 0;
         rc_reg_t Rb;

         if (use_constant_offset)
            offset = indexed ? (s32)rc_preg_imm32(gpr, b) : (s32)inst.SIMM_16;

         Rb = use_constant_offset ? rc_none() : rc_use(gpr, b, RC_READ);

         /* Depending on whether we have an immediate and/or update, find the optimum way to
          * calculate
          * the load address. */
         if ((update || use_constant_offset) && !jit->base.jo.memcheck)
         {
            opAddress = rc_bind(gpr, a, update ? RC_READWRITE : RC_READ);
            rc_realize2(&opAddress, &Rb);

            if (!use_constant_offset)
               common_x64_add(emit, 32, rc_arg(&opAddress), rc_arg(&Rb));
            else if (update)
               common_x64_add(emit, 32, rc_arg(&opAddress), common_x64_imm32((u32)offset));
            else
               loadOffset = offset;
         }
         else
         {
            rc_reg_t Ra;

            storeAddress = true;
            /* In this case we need an extra temporary register. */
            opAddress = rc_xreg(RSCRATCH2);
            Ra = rc_use(gpr, a, RC_READ);
            rc_realize3(&opAddress, &Ra, &Rb);

            if (use_constant_offset)
               common_x64_mov_sum(emit, 32, RSCRATCH2, rc_arg(&Ra), common_x64_imm32((u32)offset));
            else
               common_x64_mov_sum(emit, 32, RSCRATCH2, rc_arg(&Ra), rc_arg(&Rb));
            rc_unlock(&Ra);
         }
         rc_unlock(&Rb);
      }
   }

   Ra_update = (update && storeAddress) ? rc_bind(gpr, a, RC_READWRITE) : rc_none();
   rc_realize3(&opAddress, &Ra_update, &Rd);

   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   /* We need to save the (usually scratch) address register for the update. */
   if (update && storeAddress)
      registersInUse |= COMMON_BIT(RSCRATCH2);

   jit64_safe_load_to_reg(
         e, rc_reg(&Rd), rc_arg(&opAddress), accessSize, loadOffset, registersInUse, signExtend, 0);

   if (update && storeAddress)
      common_x64_mov(emit, 32, rc_arg(&Ra_update), rc_arg(&opAddress));

   /* TODO: support no-swap in SafeLoadToReg instead */
   if (byte_reversed)
      common_x64_bswap(emit, accessSize, rc_reg(&Rd));
   rc_unlock3(&Rd, &opAddress, &Ra_update);
}

void jit64_dcbx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   bool make_loop;
   rc_reg_t Ra, Rb, loop_counter;
   X64Reg effective_address, tmp;
   rc_reg_t addr;
   x64_fixup_branch_t bat_lookup_failed;
   const u8 *loop_start;
   x64_fixup_branch_t invalidate_needed;
   u32 registersInUse;
   x64_fixup_branch_t done;

   JIT64_DISABLE(bJITLoadStoreOff);
   JIT64_FALLBACK_IF(jit->base.m_accurate_cpu_cache_enabled);

   /* Check if the next instructions match a known looping pattern:
    * - dcbx rX
    * - addi rX,rX,32
    * - bdnz+ -8 */
   make_loop = inst.RA == 0 && inst.RB != 0 && jit_base_can_merge_next_instructions(&jit->base, 2)
               && (js->op[1].inst.hex & 0xfc00ffff) == 0x38000020 && js->op[1].inst.RA_6 == inst.RB
               && js->op[1].inst.RD_2 == inst.RB && js->op[2].inst.hex == 0x4200fff8;

   Ra = inst.RA ? rc_use(gpr, inst.RA, RC_READ) : rc_imm(0);
   Rb = rc_bind(gpr, inst.RB, make_loop ? RC_READWRITE : RC_READ);
   rc_realize2(&Ra, &Rb);

   loop_counter = rc_none();
   if (make_loop)
   {
      /* We'll execute somewhere between one single cacheline invalidation and however many are
       * needed
       * to reduce the downcount to zero, never exceeding the amount requested by the game.
       * To stay consistent with the rest of the code we adjust the involved registers (CTR and Rb)
       * by the amount of cache lines we invalidate minus one -- since we'll run the regular addi
       * and
       * bdnz afterwards! So if we invalidate a single cache line, we don't adjust the registers at
       * all, if we invalidate 2 cachelines we adjust the registers by one step, and so on. */

      rc_reg_t reg_cycle_count = rc_scratch(gpr);
      rc_reg_t reg_downcount = rc_scratch(gpr);
      u8 cycle_count_per_loop;
      x64_fixup_branch_t downcount_is_zero_or_negative;

      loop_counter = rc_scratch(gpr);
      rc_realize3(&reg_cycle_count, &reg_downcount, &loop_counter);

      /* This must be true in order for us to pick up the DIV results and not trash any data. */

      /* Alright, now figure out how many loops we want to do. */
      cycle_count_per_loop = js->op[0].opinfo->num_cycles + js->op[1].opinfo->num_cycles
                             + js->op[2].opinfo->num_cycles;

      /* This is both setting the adjusted loop count to 0 for the downcount <= 0 case and clearing
       * the upper bits for the DIV instruction in the downcount > 0 case. */
      common_x64_xor(emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH2));

      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(downcount));
      common_x64_test(
            emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH)); /* if (downcount <= 0) */
      downcount_is_zero_or_negative =
            common_x64_j_cc(emit, CC_LE, X64_JUMP_SHORT); /* only do 1 invalidation; else: */
      common_x64_mov(emit, 32, common_x64_r(rc_reg(&loop_counter)), PPCSTATE_CTR);
      common_x64_mov(emit, 32, common_x64_r(rc_reg(&reg_downcount)), common_x64_r(RSCRATCH));
      common_x64_mov(emit, 32, common_x64_r(rc_reg(&reg_cycle_count)),
            common_x64_imm32(cycle_count_per_loop));
      common_x64_div(emit, 32,
            common_x64_r(rc_reg(&reg_cycle_count))); /* RSCRATCH = downcount / cycle_count */
      common_x64_lea(emit, 32, RSCRATCH2,
            common_x64_mdisp(rc_reg(&loop_counter), -1)); /* RSCRATCH2 = CTR - 1 */
      /* ^ Note that this CTR-1 implicitly handles the CTR == 0 case correctly. */
      common_x64_cmp(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
      common_x64_cmovcc(emit, 32, RSCRATCH2, common_x64_r(RSCRATCH),
            CC_B); /* RSCRATCH2 = min(RSCRATCH, RSCRATCH2) */

      /* RSCRATCH2 now holds the amount of loops to execute minus 1, which is the amount we need to
       * adjust downcount, CTR, and Rb by to exit the loop construct with the right values in those
       * registers. */
      common_x64_sub(emit, 32, common_x64_r(rc_reg(&loop_counter)), common_x64_r(RSCRATCH2));
      common_x64_mov(
            emit, 32, PPCSTATE_CTR, common_x64_r(rc_reg(&loop_counter))); /* CTR -= RSCRATCH2 */
      common_x64_imul_r(emit, 32, rc_reg(&reg_cycle_count), common_x64_r(RSCRATCH2));
      /* ^ Note that this cannot overflow because it's limited by (downcount/cycle_count). */
      common_x64_sub(
            emit, 32, common_x64_r(rc_reg(&reg_downcount)), common_x64_r(rc_reg(&reg_cycle_count)));
      common_x64_mov(emit, 32, PPCSTATE(downcount),
            common_x64_r(rc_reg(&reg_downcount))); /* downcount -= (RSCRATCH2 * reg_cycle_count) */

      common_x64_set_jump_target(emit, downcount_is_zero_or_negative);

      /* Load the loop_counter register with the amount of invalidations to execute. */
      common_x64_lea(emit, 32, rc_reg(&loop_counter), common_x64_mdisp(RSCRATCH2, 1));
      rc_unlock2(&reg_cycle_count, &reg_downcount);
   }

   effective_address = RSCRATCH;
   common_x64_mov_sum(emit, 32, effective_address, rc_arg(&Ra), rc_arg(&Rb));

   if (make_loop)
   {
      /* This is the best place to adjust Rb to what it should be since RSCRATCH2 still has the
       * adjusted loop count and we're done reading from Rb. */
      common_x64_shl(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
      common_x64_add(emit, 32, common_x64_r(rc_reg(&Rb)),
            common_x64_r(RSCRATCH2)); /* Rb += (RSCRATCH2 * 32) */
   }

   tmp = RSCRATCH2;
   addr = rc_scratch(gpr);
   rc_realize(&addr);

   loop_start = common_x64_get_code_ptr(emit);
   common_x64_mov(emit, 32, common_x64_r(rc_reg(&addr)), common_x64_r(effective_address));
   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
   {
      /* Translate effective address to physical address. */
      bat_lookup_failed =
            jit64_bat_address_lookup(e, rc_reg(&addr), tmp, jit->base.m_mmu->ibat_table);
      common_x64_mov(emit, 32, common_x64_r(tmp), common_x64_r(effective_address));
      common_x64_and(emit, 32, common_x64_r(tmp), common_x64_imm32(PPC_BAT_PAGE_SIZE - 1));
      common_x64_and(
            emit, 32, common_x64_r(rc_reg(&addr)), common_x64_imm32(~(PPC_BAT_PAGE_SIZE - 1)));
      common_x64_or(emit, 32, common_x64_r(rc_reg(&addr)), common_x64_r(tmp));
   }

   /* Check whether a JIT cache line needs to be invalidated. */
   common_x64_shr(emit, 32, common_x64_r(rc_reg(&addr)),
         common_x64_imm8(5 + 5)); /* >> 5 for cache line size, >> 5 for width of bitset */
   common_x64_mov(
         emit, 64, common_x64_r(tmp), common_x64_imm_ptr(jit->base.blocks.valid_lines.words));
   common_x64_mov(emit, 32, common_x64_r(rc_reg(&addr)),
         common_x64_mcomplex(tmp, rc_reg(&addr), SCALE_4, 0));
   common_x64_mov(emit, 32, common_x64_r(tmp), common_x64_r(effective_address));
   common_x64_shr(emit, 32, common_x64_r(tmp), common_x64_imm8(5));
   common_x64_bt(emit, 32, common_x64_r(rc_reg(&addr)), common_x64_r(tmp));
   invalidate_needed = common_x64_j_cc(emit, CC_C, X64_JUMP_NEAR);

   if (make_loop)
   {
      common_x64_add(emit, 32, common_x64_r(effective_address), common_x64_imm8(32));
      common_x64_sub(emit, 32, common_x64_r(rc_reg(&loop_counter)), common_x64_imm8(1));
      common_x64_j_cc_to(emit, CC_NZ, loop_start);
   }

   jit64_switch_to_far_code(e);
   common_x64_set_jump_target(emit, invalidate_needed);
   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
      common_x64_set_jump_target(emit, bat_lookup_failed);

   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   registersInUse &= ~COMMON_BIT((X64Reg)(tmp));
   registersInUse &= ~COMMON_BIT((X64Reg)(effective_address));
   registersInUse &= ~COMMON_BIT(rc_reg(&addr));
   if (make_loop)
      registersInUse &= ~COMMON_BIT(rc_reg(&loop_counter));
   common_x64_abi_push_registers_and_adjust_stack(emit, registersInUse, 0, 0);
   if (make_loop)
   {
      common_x64_abi_call_function_prr(emit, (const void *)jiti_invalidate_icache_lines,
            core_system_jit_interface(jit->base.m_system), effective_address,
            rc_reg(&loop_counter));
   }
   else
   {
      common_x64_abi_call_function_pr(emit, (const void *)jiti_invalidate_icache_line,
            core_system_jit_interface(jit->base.m_system), effective_address);
   }
   common_x64_abi_pop_registers_and_adjust_stack(emit, registersInUse, 0, 0);
   jit64_reset_stack(emit);

   done = common_x64_j(emit, X64_JUMP_NEAR);
   jit64_switch_to_near_code(e);
   common_x64_set_jump_target(emit, done);
   rc_unlock4(&Ra, &Rb, &loop_counter, &addr);
}

void jit64_dcbt(jit64_t *jit, UGeckoInstruction inst)
{
   jit_state_t *js = &jit->base.js;
   JIT64_DISABLE(bJITLoadStoreOff);

   /* Prefetch. Since we don't emulate the data cache, we don't need to do anything. */

   /* If a dcbst follows a dcbt, it probably isn't a case of dynamic code
    * modification, so don't bother invalidating the jit block cache.
    * This is important because invalidating the block cache when we don't
    * need to is terrible for performance.
    * (Invalidating the jit block cache on dcbst is a heuristic.) */
   if (jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].inst.OPCD == 31
         && js->op[1].inst.SUBOP10 == 54 && js->op[1].inst.RA == inst.RA
         && js->op[1].inst.RB == inst.RB)
   {
      js->skipInstructions = 1;
   }
}

/* Zero cache line. */
void jit64_dcbz(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   x64_fixup_branch_t end_dcbz_hack;
   bool emit_fast_path;
   u32 registersInUse;

   JIT64_DISABLE(bJITLoadStoreOff);

   {
      rc_reg_t Ra = a ? rc_use(gpr, a, RC_READ) : rc_imm(0);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);

      rc_realize2(&Ra, &Rb);

      common_x64_mov_sum(emit, 32, RSCRATCH, rc_arg(&Ra), rc_arg(&Rb));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(~31));
      rc_unlock2(&Ra, &Rb);
   }

   if (jit->base.m_low_dcbz_hack)
   {
      /* HACK: Don't clear any memory in the [0x8000'0000, 0x8000'8000) region. */
      common_x64_cmp(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x80008000));
      end_dcbz_hack = common_x64_j_cc(emit, CC_L, X64_JUMP_SHORT);
   }

   emit_fast_path = (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR)
                    && jit->base.jo.fastmem_arena && !jit->base.m_accurate_cpu_cache_enabled;

   if (emit_fast_path)
   {
      x64_fixup_branch_t slow;

      /* Perform lookup to see if we can use fast path. */
      common_x64_mov(
            emit, 64, common_x64_r(RSCRATCH2), common_x64_imm_ptr(jit->base.m_mmu->dbat_table));
      common_x64_push_r(emit, RSCRATCH);
      common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_BAT_INDEX_SHIFT));
      common_x64_test(emit, 32, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_4, 0),
            common_x64_imm32(PPC_BAT_PHYSICAL_BIT));
      common_x64_pop_r(emit, RSCRATCH);
      slow = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

      /* Fast path: compute full address, then zero out 32 bytes of memory. */
      if (cpu_info.bAVX)
      {
         common_x64_vxorps(emit, XMM0, XMM0, common_x64_r(XMM0));
         common_x64_vmovaps(emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 0), YMM0);
         common_x64_vzeroupper(emit);
      }
      else
      {
         common_x64_xorps(emit, XMM0, common_x64_r(XMM0));
         common_x64_movaps_mr(emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 0), XMM0);
         common_x64_movaps_mr(emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 16), XMM0);
      }

      /* Slow path: call the general-case code. */
      jit64_switch_to_far_code(e);
      common_x64_set_jump_target(emit, slow);
   }
   jit64_flush_pc(e);
   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   common_x64_abi_push_registers_and_adjust_stack(emit, registersInUse, 0, 0);
   common_x64_abi_call_function_pr(
         emit, (const void *)mmu_clear_dcache_line, jit->base.m_mmu, RSCRATCH);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registersInUse, 0, 0);

   if (emit_fast_path)
   {
      x64_fixup_branch_t end_far_code = common_x64_j(emit, X64_JUMP_NEAR);

      jit64_switch_to_near_code(e);
      common_x64_set_jump_target(emit, end_far_code);
   }

   if (jit->base.m_low_dcbz_hack)
      common_x64_set_jump_target(emit, end_dcbz_hack);
}

void jit64_stx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int s = inst.RS;
   int a = inst.RA;
   s32 offset = (s32)(s16)inst.SIMM_16;
   bool update = (inst.OPCD & 1) && offset;
   int accessSize;

   JIT64_DISABLE(bJITLoadStoreOff);

   /* no valid form: the interpreter does with it what it does */
   JIT64_FALLBACK_IF(!a && update);

   switch (inst.OPCD & ~1)
   {
      case 36:
         /* stw */
         accessSize = 32;
         break;
      case 44:
         /* sth */
         accessSize = 16;
         break;
      case 38:
         /* stb */
         accessSize = 8;
         break;
      default:
         JIT64_REPORT("stX: Invalid access size.", inst.hex);
         return;
   }

   /* If we already know the address of the write */
   if (!a || rc_preg_is_imm(gpr, a))
   {
      const u32 addr = (a ? rc_preg_imm32(gpr, a) : 0) + offset;
      bool exception;

      {
         rc_reg_t Rs = rc_use(gpr, s, RC_READ);

         rc_realize(&Rs);
         exception = jit64_write_to_const_address(e, accessSize, rc_arg(&Rs), addr,
               jit64_caller_saved_registers_in_use(jit, 0), update);
         rc_unlock(&Rs);
      }
      if (update)
      {
         if (!jit->base.jo.memcheck || !exception)
         {
            rc_set_imm32(gpr, a, addr, true);
         }
         else
         {
            rc_reg_t Ra = rc_revertable_bind(gpr, a, RC_WRITE);

            rc_realize(&Ra);
            jit64_memory_exception_check(e);
            common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(addr));
            rc_unlock(&Ra);
         }
      }
   }
   else
   {
      rc_reg_t Ra = rc_bind(gpr, a, update ? RC_READWRITE : RC_READ);
      rc_reg_t reg_value;

      reg_value = rc_none();
      if (jit64_write_clobbers_reg_value(accessSize, /* swap */ true))
      {
         if (rc_preg_is_imm(gpr, s))
         {
            reg_value = rc_imm(rc_preg_imm32(gpr, s));
         }
         else
         {
            rc_reg_t Rs = rc_use(gpr, s, RC_READ);

            rc_realize(&Rs);
            reg_value = rc_xreg(RSCRATCH2);
            common_x64_mov(emit, 32, rc_arg(&reg_value), rc_arg(&Rs));
            rc_unlock(&Rs);
         }
      }
      else
      {
         reg_value = rc_bind_or_imm(gpr, s, RC_READ);
      }
      rc_realize2(&Ra, &reg_value);
      jit64_safe_write_reg_to_reg(e, rc_arg(&reg_value), rc_reg(&Ra), accessSize, offset,
            jit64_caller_saved_registers_in_use(jit, 0),
            SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR);

      if (update)
         common_x64_add(emit, 32, rc_arg(&Ra), common_x64_imm32((u32)offset));
      rc_unlock2(&Ra, &reg_value);
   }
}

void jit64_stxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;
   bool update = !!(inst.SUBOP10 & 32);
   bool byte_reverse = !!(inst.SUBOP10 & 512);
   int accessSize;
   bool does_clobber;
   rc_reg_t Ra, Rb, Rs;
   u32 registersInUse;

   JIT64_DISABLE(bJITLoadStoreOff);

   JIT64_FALLBACK_IF(!a || (update && a == s) || (update && jit->base.jo.memcheck && a == b));

   switch (inst.SUBOP10 & ~32)
   {
      case 151:
      case 662:
         accessSize = 32;
         break;
      case 407:
      case 918:
         accessSize = 16;
         break;
      case 215:
         accessSize = 8;
         break;
      default:
         JIT64_REPORT("stXx: invalid access size", inst.hex);
         accessSize = 0;
         break;
   }

   does_clobber = jit64_write_clobbers_reg_value(accessSize, /* swap */ !byte_reverse);

   Ra = update ? rc_bind(gpr, a, RC_READWRITE) : rc_use(gpr, a, RC_READ);
   Rb = rc_use(gpr, b, RC_READ);
   Rs = does_clobber
              ? (rc_preg_is_imm(gpr, s) ? rc_imm(rc_preg_imm32(gpr, s)) : rc_use(gpr, s, RC_READ))
              : rc_bind_or_imm(gpr, s, RC_READ);
   rc_realize3(&Ra, &Rb, &Rs);

   common_x64_mov_sum(emit, 32, RSCRATCH2, rc_arg(&Ra), rc_arg(&Rb));

   if (!rc_is_imm(&Rs) && does_clobber)
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
      rc_unlock(&Rs);
      Rs = rc_xreg(RSCRATCH);
   }
   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   if (update)
      registersInUse |= COMMON_BIT(RSCRATCH2);
   jit64_safe_write_reg_to_reg(e, rc_arg(&Rs), RSCRATCH2, accessSize, 0, registersInUse,
         byte_reverse ? SAFE_LOADSTORE_NO_SWAP : 0);

   if (update)
      common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH2));
   rc_unlock3(&Ra, &Rb, &Rs);
}

/* A few games use these heavily in video codecs. */
void jit64_lmw(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;
   int i;

   JIT64_DISABLE(bJITLoadStoreOff);

   /* TODO: This doesn't handle rollback on DSI correctly */
   {
      rc_reg_t Ra = a ? rc_use(gpr, a, RC_READ) : rc_imm(0);

      rc_realize(&Ra);
      common_x64_mov_sum(
            emit, 32, RSCRATCH2, rc_arg(&Ra), common_x64_imm32((u32)(s32)inst.SIMM_16));
      rc_unlock(&Ra);
   }
   for (i = d; i < 32; i++)
   {
      rc_reg_t Ri;

      jit64_safe_load_to_reg(e, RSCRATCH, common_x64_r(RSCRATCH2), 32, (i - d) * 4,
            jit64_caller_saved_registers_in_use(jit, 0) | COMMON_BIT(RSCRATCH2), false, 0);
      Ri = rc_bind(gpr, i, RC_WRITE);
      rc_realize(&Ri);
      common_x64_mov(emit, 32, rc_arg(&Ri), common_x64_r(RSCRATCH));
      rc_unlock(&Ri);
   }
}

void jit64_stmw(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;
   int i;

   JIT64_DISABLE(bJITLoadStoreOff);

   /* TODO: This doesn't handle rollback on DSI correctly */
   for (i = d; i < 32; i++)
   {
      rc_reg_t Ra = a ? rc_use(gpr, a, RC_READ) : rc_imm(0);
      rc_reg_t Ri = rc_use(gpr, i, RC_READ);

      rc_realize2(&Ra, &Ri);

      if (rc_is_zero(&Ra))
         common_x64_xor(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
      else
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
      if (!rc_is_imm(&Ri))
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), rc_arg(&Ri));
         rc_unlock(&Ri);
         Ri = rc_xreg(RSCRATCH2);
      }
      jit64_safe_write_reg_to_reg(e, rc_arg(&Ri), RSCRATCH, 32,
            (i - d) * 4 + (u32)(s32)inst.SIMM_16, jit64_caller_saved_registers_in_use(jit, 0), 0);
      rc_unlock2(&Ra, &Ri);
   }
}

void jit64_eieio(jit64_t *jit, UGeckoInstruction inst)
{
   jit_state_t *js = &jit->base.js;
   JIT64_DISABLE(bJITLoadStoreOff);

   /* optimizeGatherPipe generally postpones FIFO checks to the end of the JIT block,
    * which is generally safe. However postponing FIFO writes across eieio instructions
    * is incorrect (would crash NBA2K11 strap screen if we improve our FIFO detection). */
   if (jit->base.jo.optimizeGatherPipe && js->fifoBytesSinceCheck > 0)
      js->mustCheckFifo = true;
}
