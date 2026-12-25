/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPJitRegCache.h"

#include <stddef.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#include "Core/DSP/DSPCore.h"

#define DSPRC_CHECK(condition, text, value) \
   do \
   { \
      if (!(condition)) \
         dsprc_report(text, value); \
   } while (0)

static void dsprc_report(const char *text, int value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
         "DSP register cache: %s (%d)", text, value);
}

/* Ordered in order of preferred use.
 * Not all of these are actually available */
static const u8 s_allocation_order[15] = {
      R8, R9, R10, R11, R12, R13, R14, R15, RSI, RDI, RBX, RCX, RDX, RAX, RBP};

/* A register: where in the state it is, its size, the composite register it is a part of and how
 * far up, and the host register it always is in */
typedef struct dsprc_info
{
   u8 offset;
   u8 size;
   u8 parent;
   u8 shift;
   u8 fixed;
} dsprc_info_t;

#define NO_PARENT DSP_REG_NONE
#define NOT_FIXED DSPRC_IN_MEMORY
#define WORD(field) {offsetof(sdsp_t, r.field), 2, NO_PARENT, 0, NOT_FIXED}
#define PART(field, parent, shift) {offsetof(sdsp_t, r.field), 2, parent, shift, NOT_FIXED}

static const dsprc_info_t s_info[DSPRC_REG_COUNT] = {
      WORD(ar[0]), WORD(ar[1]), WORD(ar[2]), WORD(ar[3]), WORD(ix[0]), WORD(ix[1]), WORD(ix[2]),
      WORD(ix[3]), WORD(wr[0]), WORD(wr[1]), WORD(wr[2]), WORD(wr[3]), WORD(st[0]), WORD(st[1]),
      WORD(st[2]), WORD(st[3]),
      PART(ac[0].part.h, DSP_REG_ACC0_64, 32), /* ACH0 */
      PART(ac[1].part.h, DSP_REG_ACC1_64, 32),
      WORD(cr), WORD(sr),
      PART(prod.part.l, DSP_REG_PROD_64, 0), /* PRODL */
      PART(prod.part.m, DSP_REG_PROD_64, 16),
      PART(prod.part.h, DSP_REG_PROD_64, 32),
      PART(prod.part.m2, DSP_REG_PROD_64, 48),
      PART(ax[0].part.l, DSP_REG_AX0_32, 0), /* AXL0 */
      PART(ax[1].part.l, DSP_REG_AX1_32, 0),
      PART(ax[0].part.h, DSP_REG_AX0_32, 16), /* AXH0 */
      PART(ax[1].part.h, DSP_REG_AX1_32, 16),
      PART(ac[0].part.l, DSP_REG_ACC0_64, 0), /* ACL0 */
      PART(ac[1].part.l, DSP_REG_ACC1_64, 0),
      PART(ac[0].part.m, DSP_REG_ACC0_64, 16), /* ACM0 */
      PART(ac[1].part.m, DSP_REG_ACC1_64, 16),
      {offsetof(sdsp_t, r.ax[0].val), 4, NO_PARENT, 0, NOT_FIXED},
      {offsetof(sdsp_t, r.ax[1].val), 4, NO_PARENT, 0, NOT_FIXED},
      {offsetof(sdsp_t, r.ac[0].val), 8, NO_PARENT, 0, R8},
      {offsetof(sdsp_t, r.ac[1].val), 8, NO_PARENT, 0, R9},
      {offsetof(sdsp_t, r.prod.val), 8, NO_PARENT, 0, NOT_FIXED}};

/* What the host registers hold at the start and end of a block */
static const u8 s_guest[DSPRC_XREG_COUNT] = {
      DSP_REG_STATIC, /* RAX: reserved for MUL/DIV */
      DSP_REG_STATIC, /* RCX: reserved for shifts */
      DSP_REG_STATIC, /* RDX: reserved for MUL/DIV */
      DSP_REG_STATIC, /* RBX: extended op backing store */
      DSP_REG_STATIC, /* RSP: stack pointer */
      DSP_REG_NONE,   /* RBP: usable, as all external calls are protected */
      DSP_REG_NONE,   /* RSI */
      DSP_REG_NONE,   /* RDI */
      DSP_REG_STATIC, /* R8: acc0 */
      DSP_REG_STATIC, /* R9: acc1 */
      DSP_REG_NONE, DSP_REG_NONE, DSP_REG_NONE, DSP_REG_NONE, DSP_REG_NONE,
      DSP_REG_STATIC /* R15: reserved for the sdsp_t pointer */
};

/* Whether a host register holds a guest register that may be moved out of it */
#define IS_GUEST_REG(guest) ((guest) < DSPRC_REG_COUNT)

/* Where reg is now */
static x64_oparg_t dsprc_location(const dsp_reg_cache_t *rc, int reg)
{
   const u8 xreg = rc->regs[reg].xreg;
   if (xreg != DSPRC_IN_MEMORY)
      return common_x64_r((X64Reg)xreg);
   return common_x64_mdisp(R15, s_info[reg].offset);
}

void dsprc_init(dsp_reg_cache_t *rc, x64_emitter_t *emit)
{
   int i;

   rc->emit    = emit;
   rc->use_ctr = 0;
   rc->pushed  = 0;
   for (i = 0; i < DSPRC_XREG_COUNT; i++)
      rc->guest[i] = s_guest[i];
   for (i = 0; i < DSPRC_REG_COUNT; i++)
   {
      dsprc_reg_t *r  = &rc->regs[i];
      r->xreg         = DSPRC_IN_MEMORY;
      r->dirty        = 0;
      r->used         = false;
      r->shift        = 0;
      r->last_use_ctr = -1;
   }
}

static void dsprc_rotate(dsp_reg_cache_t *rc, int reg, int shift, bool emit)
{
   dsprc_reg_t *r = &rc->regs[reg];

   DSPRC_CHECK(r->xreg != DSPRC_IN_MEMORY, "rotating a register that is in memory", reg);
   DSPRC_CHECK(!r->used, "rotating a register in use", reg);

   if (emit && shift > r->shift)
      common_x64_ror(rc->emit, s_info[reg].size * 8, common_x64_r((X64Reg)r->xreg),
            common_x64_imm8((u8)(shift - r->shift)));
   else if (emit && shift < r->shift)
      common_x64_rol(rc->emit, s_info[reg].size * 8, common_x64_r((X64Reg)r->xreg),
            common_x64_imm8((u8)(r->shift - shift)));
   r->shift = (u8)shift;
}

/* Sign extends an accumulator from its 40 bits: need to do this because interpreter only does 48
 * bits */
static void dsprc_extend_acc(dsp_reg_cache_t *rc, int reg)
{
   const x64_oparg_t oparg = dsprc_location(rc, reg);
   common_x64_shl(rc->emit, 64, oparg, common_x64_imm8(64 - 40));
   common_x64_sar(rc->emit, 64, oparg, common_x64_imm8(64 - 40));
   rc->regs[reg].dirty &= ~DSPRC_UNEXTENDED;
}

static void dsprc_to_memory(dsp_reg_cache_t *rc, int reg)
{
   dsprc_reg_t *r = &rc->regs[reg];

   DSPRC_CHECK(!r->used, "moving a register in use to memory", reg);
   if (r->used)
      common_x64_int3(rc->emit);

   if (r->xreg == DSPRC_IN_MEMORY)
      return;

   /* but first, check for any needed rotations */
   dsprc_rotate(rc, reg, 0, true);

   if (r->dirty & DSPRC_UNEXTENDED)
      dsprc_extend_acc(rc, reg);
   if (r->dirty)
   {
      common_x64_mov(rc->emit, s_info[reg].size * 8, common_x64_mdisp(R15, s_info[reg].offset),
            common_x64_r((X64Reg)r->xreg));
      r->dirty = 0;
   }

   if (rc->guest[r->xreg] != DSP_REG_STATIC)
      rc->guest[r->xreg] = DSP_REG_NONE;

   r->last_use_ctr = -1;
   r->xreg         = DSPRC_IN_MEMORY;
}

static void dsprc_to_xreg(dsp_reg_cache_t *rc, int reg, int xreg, bool load)
{
   dsprc_reg_t *r = &rc->regs[reg];

   DSPRC_CHECK(s_info[reg].parent == NO_PARENT, "moving a part of a register", reg);
   DSPRC_CHECK(!r->used, "moving a register in use to a host register", reg);
   if (r->xreg == xreg)
      return;

   if (rc->guest[xreg] != DSP_REG_STATIC)
      rc->guest[xreg] = (u8)reg;

   if (load)
      common_x64_mov(rc->emit, s_info[reg].size * 8, common_x64_r((X64Reg)xreg),
            dsprc_location(rc, reg));

   if (r->xreg != DSPRC_IN_MEMORY && rc->guest[r->xreg] != DSP_REG_STATIC)
      rc->guest[r->xreg] = DSP_REG_NONE;
   r->xreg = (u8)xreg;
}

void dsprc_merge(dsp_reg_cache_t *rc, const dsp_reg_cache_t *cache, bool emit)
{
   bool moved;
   int i;

   /* drop all guest register not used by cache */
   for (i = 0; i < DSPRC_REG_COUNT; i++)
   {
      rc->regs[i].used = false; /* used is restored later */
      if (cache->regs[i].xreg == DSPRC_IN_MEMORY)
         dsprc_to_memory(rc, i);
   }

   /* try to move guest regs in the wrong host reg to the correct one */
   do
   {
      moved = false;
      for (i = 0; i < DSPRC_REG_COUNT; i++)
      {
         const u8 xreg = cache->regs[i].xreg;
         if (xreg != rc->regs[i].xreg && rc->guest[xreg] == DSP_REG_NONE)
         {
            dsprc_to_xreg(rc, i, xreg, true);
            moved = true;
         }
      }
   } while (moved);

   /* free all host regs that are not used for the same guest reg */
   for (i = 0; i < DSPRC_REG_COUNT; i++)
   {
      if (cache->regs[i].xreg != rc->regs[i].xreg)
         dsprc_to_memory(rc, i);
   }

   /* load all guest regs that are in memory and should be in host reg */
   for (i = 0; i < DSPRC_REG_COUNT; i++)
   {
      const dsprc_reg_t *from = &cache->regs[i];
      dsprc_reg_t *to         = &rc->regs[i];
      if (from->xreg != DSPRC_IN_MEMORY)
      {
         dsprc_to_xreg(rc, i, from->xreg, true);
         dsprc_rotate(rc, i, from->shift, true);
      }
      to->used = from->used;
      to->dirty |= from->dirty;
      to->last_use_ctr = from->last_use_ctr;
   }

   for (i = 0; i < DSPRC_XREG_COUNT; i++)
   {
      /* sync the freely used xregs */
      if (!emit && cache->guest[i] == DSP_REG_USED && rc->guest[i] == DSP_REG_NONE)
         rc->guest[i] = DSP_REG_USED;
      else if (!emit && cache->guest[i] == DSP_REG_NONE && rc->guest[i] == DSP_REG_USED)
         rc->guest[i] = DSP_REG_NONE;
      DSPRC_CHECK(rc->guest[i] == cache->guest[i], "a host register differs after a branch", i);
   }

   rc->use_ctr = cache->use_ctr;
}

/* also needs to undo any dynamic changes to static allocated regs */
static void dsprc_flush_all(dsp_reg_cache_t *rc)
{
   int i;

   for (i = 0; i < DSPRC_REG_COUNT; i++)
   {
      DSPRC_CHECK(!rc->regs[i].used, "flushing a register in use", i);
      if (rc->regs[i].used)
         common_x64_int3(rc->emit);

      if (s_info[i].fixed != NOT_FIXED)
      {
         dsprc_to_xreg(rc, i, s_info[i].fixed, true);
         dsprc_rotate(rc, i, 0, true);
      }
      else
         dsprc_to_memory(rc, i);
   }
   for (i = 0; i < DSPRC_REG_COUNT; i++)
      dsprc_to_memory(rc, i);
}

void dsprc_flush(dsp_reg_cache_t *rc)
{
   int i;

   dsprc_flush_all(rc);
   for (i = 0; i < DSPRC_XREG_COUNT; i++)
      DSPRC_CHECK(rc->guest[i] == s_guest[i], "a host register is still in use", i);
   rc->use_ctr = 0;
}

void dsprc_load(dsp_reg_cache_t *rc, bool emit)
{
   dsprc_to_xreg(rc, DSP_REG_ACC0_64, s_info[DSP_REG_ACC0_64].fixed, emit);
   dsprc_to_xreg(rc, DSP_REG_ACC1_64, s_info[DSP_REG_ACC1_64].fixed, emit);
}

void dsprc_save(dsp_reg_cache_t *rc)
{
   dsprc_flush(rc);
}

void dsprc_push(dsp_reg_cache_t *rc)
{
   int push_count = 0;
   int i;

   dsprc_flush_all(rc);

   for (i = 0; i < DSPRC_XREG_COUNT; i++)
   {
      if (rc->guest[i] == DSP_REG_USED)
         push_count++;
   }

   /* hardcoding alignment to 16 bytes */
   if (push_count & 1)
      common_x64_sub(rc->emit, 64, common_x64_r(RSP), common_x64_imm32(8));

   for (i = 0; i < DSPRC_XREG_COUNT; i++)
   {
      if (rc->guest[i] == DSP_REG_USED)
      {
         common_x64_push_r(rc->emit, (X64Reg)i);
         rc->pushed |= 1u << i;
         rc->guest[i] = DSP_REG_NONE;
      }
   }
}

void dsprc_pop(dsp_reg_cache_t *rc)
{
   int push_count = 0;
   int i;

   for (i = DSPRC_XREG_COUNT - 1; i >= 0; i--)
   {
      if (rc->pushed & (1u << i))
      {
         push_count++;
         common_x64_pop_r(rc->emit, (X64Reg)i);
         rc->guest[i] = DSP_REG_USED;
      }
   }
   rc->pushed = 0;

   /* hardcoding alignment to 16 bytes */
   if (push_count & 1)
      common_x64_add(rc->emit, 64, common_x64_r(RSP), common_x64_imm32(8));

   dsprc_load(rc, true);
}

/* The host register to be had, with what was in it moved to memory: a free one, else the one
 * used longest ago; INVALID_REG when all are in use */
static X64Reg dsprc_find_xreg(dsp_reg_cache_t *rc)
{
   int max_use_ctr_diff = 0;
   X64Reg least_recent  = INVALID_REG;
   X64Reg any           = INVALID_REG;
   unsigned i;

   for (i = 0; i < sizeof(s_allocation_order); i++)
   {
      if (rc->guest[s_allocation_order[i]] == DSP_REG_NONE)
         return (X64Reg)s_allocation_order[i];
   }

   for (i = 0; i < sizeof(s_allocation_order); i++)
   {
      const X64Reg xreg = (X64Reg)s_allocation_order[i];
      const u8 guest    = rc->guest[xreg];
      if (IS_GUEST_REG(guest) && !rc->regs[guest].used)
      {
         const int use_ctr_diff = rc->use_ctr - rc->regs[guest].last_use_ctr;
         if (use_ctr_diff >= max_use_ctr_diff)
         {
            max_use_ctr_diff = use_ctr_diff;
            least_recent     = xreg;
         }
         if (any == INVALID_REG)
            any = xreg;
      }
   }

   /* just choose one. */
   if (least_recent == INVALID_REG)
      least_recent = any;
   if (least_recent != INVALID_REG)
      dsprc_to_memory(rc, rc->guest[least_recent]);
   return least_recent;
}

x64_oparg_t dsprc_get(dsp_reg_cache_t *rc, int reg, bool load)
{
   int real_reg = reg;
   int shift    = 0;
   dsprc_reg_t *r;
   x64_oparg_t oparg;

   if (s_info[reg].parent != NO_PARENT)
   {
      real_reg = s_info[reg].parent;

      /* always load and rotate since we need the other
       * parts of the register */
      load = true;

      shift = s_info[reg].shift;
   }
   r = &rc->regs[real_reg];

   DSPRC_CHECK(!r->used, "a register is already in use", real_reg);
   if (r->used)
      common_x64_int3(rc->emit);

   /* no need to actually emit code for load or rotate if caller doesn't
    * use the contents, but see above for a reason to force the load */
   if (r->xreg == DSPRC_IN_MEMORY)
   {
      X64Reg xreg = (X64Reg)s_info[real_reg].fixed;
      if (s_info[real_reg].fixed == NOT_FIXED)
         xreg = dsprc_find_xreg(rc);
      if (xreg != INVALID_REG)
         dsprc_to_xreg(rc, real_reg, xreg, load);
   }

   /* TODO: actually handle INVALID_REG */
   dsprc_rotate(rc, real_reg, shift, load);
   oparg   = dsprc_location(rc, real_reg);
   r->used = true;

   /* do some register specific fixup */
   if (load && (reg == DSP_REG_ACC0_64 || reg == DSP_REG_ACC1_64))
      dsprc_extend_acc(rc, reg);

   return oparg;
}

void dsprc_put(dsp_reg_cache_t *rc, int reg, bool dirty)
{
   const int real_reg = s_info[reg].parent != NO_PARENT ? s_info[reg].parent : reg;
   dsprc_reg_t *r     = &rc->regs[real_reg];

   if (dirty)
   {
      const x64_oparg_t oparg = dsprc_location(rc, real_reg);

      /* the register is already shifted correctly (if at all) */
      switch (reg)
      {
         case DSP_REG_ACH0:
         case DSP_REG_ACH1:
            /* sign extend from the bottom 8 bits; to full 64bit when it is written to memory */
            common_x64_movsx(rc->emit, 16, 8, (X64Reg)r->xreg, oparg);
            r->dirty |= DSPRC_UNEXTENDED;
            break;
         case DSP_REG_ACC0_64:
         case DSP_REG_ACC1_64:
            dsprc_extend_acc(rc, reg);
            break;
         case DSP_REG_CR:
         case DSP_REG_PRODH:
            /* Zero extend from the bottom 8 bits. */
            common_x64_movzx(rc->emit, 16, 8, (X64Reg)r->xreg, oparg);
            break;
         case DSP_REG_SR:
            /* Clear SR_100, which always reads back as 0 */
            common_x64_and(rc->emit, 16, oparg, common_x64_imm16((u16)~SR_100));
            break;
         default:
            break;
      }
      r->dirty |= DSPRC_DIRTY;
   }

   r->used         = false;
   r->last_use_ctr = rc->use_ctr;
   rc->use_ctr++;
}

void dsprc_read(dsp_reg_cache_t *rc, int sreg, X64Reg host_dreg, int extend)
{
   const x64_oparg_t reg = dsprc_get(rc, sreg, true);
   const int bits        = s_info[sreg].size * 8;

   if (bits == 64 || extend == DSPRC_EXTEND_NONE)
      common_x64_mov(rc->emit, bits, common_x64_r(host_dreg), reg);
   else if (extend == DSPRC_EXTEND_SIGN)
      common_x64_movsx(rc->emit, 64, bits, host_dreg, reg);
   else
      common_x64_movzx(rc->emit, 64, bits, host_dreg, reg);
   dsprc_put(rc, sreg, false);
}

void dsprc_write(dsp_reg_cache_t *rc, int dreg, x64_oparg_t arg)
{
   const x64_oparg_t reg = dsprc_get(rc, dreg, false);
   const int bits        = s_info[dreg].size * 8;

   if (common_x64_oparg_is_imm(arg))
   {
      /* only ever of 16 bits */
      DSPRC_CHECK(bits == 16, "an immediate for a composite register", dreg);
      arg = common_x64_imm16(common_x64_oparg_imm16(arg));
   }
   common_x64_mov(rc->emit, bits, reg, arg);
   dsprc_put(rc, dreg, true);
}

X64Reg dsprc_get_xreg(dsp_reg_cache_t *rc)
{
   X64Reg reg = dsprc_find_xreg(rc);

   if (reg == INVALID_REG)
   {
      dsprc_report("could not find a host register", 0);
      common_x64_int3(rc->emit);
      return RBP;
   }

   rc->guest[reg] = DSP_REG_USED;
   return reg;
}

void dsprc_put_xreg(dsp_reg_cache_t *rc, X64Reg reg)
{
   DSPRC_CHECK(rc->guest[reg] == DSP_REG_USED, "a host register given back that was not taken",
         (int)reg);
   if (rc->guest[reg] == DSP_REG_USED)
      rc->guest[reg] = DSP_REG_NONE;
}
