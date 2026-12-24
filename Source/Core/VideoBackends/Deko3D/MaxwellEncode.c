/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Deko3D/MaxwellEncode.h"

#include <string.h>

/* a stall of 6 for the result of an operation of fixed latency, 13 for a
 * predicate and around control flow, 2 before a barrier just set is waited
 * for */
#define LATENCY_ALU  6
#define LATENCY_PRED 13
#define LATENCY_FLOW 13
#define LATENCY_EXIT 15
#define LATENCY_BARRIER 2
#define NUM_BARRIERS 6
#define NO_BARRIER   7u

/* What the scheduler knows as it walks the instructions in order */
struct sched_state
{
   uint32_t ready[256];     /* the cycle a register can be read from */
   uint32_t ready_p[8];
   uint32_t ready_cc;
   uint32_t cycle;
   uint32_t set_at[NUM_BARRIERS];   /* the cycle the barrier was set, for its age */
   uint8_t  wr[256];        /* the barrier a register's write is behind, or NO_BARRIER */
   uint8_t  rd[256];        /* the barriers its reads are behind, as bits */
   uint8_t  busy;           /* barriers set and not waited for */
};

void mxw_ins_init(struct mxw_ins *ins, unsigned op)
{
   memset(ins, 0, sizeof(*ins));
   ins->op    = (uint8_t)op;
   ins->d     = MXW_RZ;
   ins->a     = MXW_RZ;
   ins->b     = MXW_RZ;
   ins->c     = MXW_RZ;
   ins->guard = MXW_PT;
   ins->p     = MXW_PT;
   ins->p2    = MXW_PT;
   ins->pd    = MXW_PT;
}

bool mxw_imm_is_short(uint32_t imm, bool is_float)
{
   if (is_float)
      return (imm & 0xFFFu) == 0;
   return imm < 0x80000u || imm >= 0xFFF80000u;
}

uint32_t mxw_code_size(uint32_t n)
{
   /* room for the branch to itself, which ends at the next 64 bytes */
   const uint32_t words = (n / 3) * 4 + (n % 3 ? n % 3 + 1 : 0);
   return ((words + 8) & ~7u) * 8;
}

static bool is_flow(unsigned op)
{
   return op == MXW_KIL || op == MXW_EXIT || op == MXW_BRA || op == MXW_SYNC || op == MXW_BRK ||
         op == MXW_CONT || op == MXW_RET;
}

/* Not at a fixed latency: its result is waited for by a barrier */
static bool is_variable(unsigned op)
{
   switch (op)
   {
      case MXW_F2F:
      case MXW_F2I:
      case MXW_I2F:
      case MXW_MUFU:
      case MXW_LDC:
      case MXW_ALD:
      case MXW_AST:
      case MXW_IPA:
      case MXW_TEX:
      case MXW_TLD:
      case MXW_TXQ:
      case MXW_SHFL:
      case MXW_LDG:
      case MXW_ATOM:
         return true;
      default:
         break;
   }
   return false;
}

static unsigned regs_read(const struct mxw_ins *ins, uint8_t *regs)
{
   unsigned n = 0;
   unsigned i;
   if (ins->a != MXW_RZ)
      for (i = 0; i < ins->na; i++)
         regs[n++] = (uint8_t)(ins->a + i);
   if (ins->b_kind == MXW_B_REG && ins->b != MXW_RZ)
      for (i = 0; i < ins->nb; i++)
         regs[n++] = (uint8_t)(ins->b + i);
   if (ins->c != MXW_RZ)
      regs[n++] = ins->c;
   return n;
}

static bool writes_one_of(const struct mxw_ins *ins, const uint8_t *regs, unsigned n)
{
   unsigned i;
   if (ins->d == MXW_RZ)
      return false;
   for (i = 0; i < n; i++)
      if (regs[i] >= ins->d && regs[i] < ins->d + ins->nd)
         return true;
   return false;
}

static void sched_wait(struct sched_state *st, struct mxw_ins *ins, unsigned bars)
{
   unsigned i;
   if (!bars)
      return;
   ins->sched |= (uint32_t)bars << 11;
   for (i = 0; i < 256; i++)
   {
      if (st->wr[i] != NO_BARRIER && ((bars >> st->wr[i]) & 1))
         st->wr[i] = NO_BARRIER;
      st->rd[i] = (uint8_t)(st->rd[i] & ~bars);
   }
   st->busy = (uint8_t)(st->busy & ~bars);
}

/* A barrier for ins to set: a free one, or the oldest, waited for first */
static unsigned sched_barrier(struct sched_state *st, struct mxw_ins *ins, unsigned avoid)
{
   unsigned best = 0;
   unsigned i;
   for (i = 0; i < NUM_BARRIERS; i++)
      if (!((st->busy >> i) & 1) && i != avoid)
         return i;
   for (i = 0; i < NUM_BARRIERS; i++)
      if (i != avoid && (best == avoid || st->set_at[i] < st->set_at[best]))
         best = i;
   sched_wait(st, ins, 1u << best);
   return best;
}

/* Whether a register ins reads is written before control flow, which waits
 * for ins itself */
static bool overwritten_later(const struct mxw_ins *ins, uint32_t left, const uint8_t *regs,
      unsigned n)
{
   uint32_t i;
   for (i = 1; i < left; i++)
   {
      if (writes_one_of(&ins[i], regs, n))
         return true;
      if (is_flow(ins[i].op))
         return false;
   }
   return false;
}

void mxw_schedule(struct mxw_ins *list, uint32_t n)
{
   struct sched_state st;
   uint32_t i;

   memset(&st, 0, sizeof(st));
   memset(st.wr, NO_BARRIER, sizeof(st.wr));
   for (i = 0; i < n; i++)
   {
      struct mxw_ins *ins = &list[i];
      uint8_t regs[12];
      const unsigned nregs = regs_read(ins, regs);
      uint32_t at          = st.cycle;
      uint32_t stall       = 1;
      unsigned bars        = 0;
      unsigned wr          = NO_BARRIER;
      unsigned rd          = NO_BARRIER;
      unsigned j;

      ins->sched = 0;
      for (j = 0; j < nregs; j++)
      {
         if (st.ready[regs[j]] > at)
            at = st.ready[regs[j]];
         if (st.wr[regs[j]] != NO_BARRIER)
            bars |= 1u << st.wr[regs[j]];
      }
      if (ins->d != MXW_RZ)
         for (j = 0; j < ins->nd; j++)
         {
            /* written in order, after what still reads it */
            const unsigned r = ins->d + j;
            if (is_variable(ins->op) && st.ready[r] > at)
               at = st.ready[r];
            if (st.wr[r] != NO_BARRIER)
               bars |= 1u << st.wr[r];
            bars |= st.rd[r];
         }
      if (st.ready_p[ins->guard & 7] > at)
         at = st.ready_p[ins->guard & 7];
      if (st.ready_p[ins->p & 7] > at)
         at = st.ready_p[ins->p & 7];
      if (st.ready_p[ins->p2 & 7] > at)
         at = st.ready_p[ins->p2 & 7];
      if ((ins->aux & MXW_X) && ins->op == MXW_IADD && st.ready_cc > at)
         at = st.ready_cc;
      if (is_flow(ins->op))
         bars |= st.busy;
      for (j = 0; j < NUM_BARRIERS; j++)
         if (((bars >> j) & 1) && st.set_at[j] + LATENCY_BARRIER > at)
            at = st.set_at[j] + LATENCY_BARRIER;

      /* the instruction before waits until this one can go */
      if (i && at > st.cycle)
      {
         struct mxw_ins *prev = &list[i - 1];
         uint32_t have = prev->sched & 0xF;
         uint32_t want = have + (at - st.cycle);
         prev->sched   = (prev->sched & ~0xFu) | (want > 15 ? 15 : want);
         st.cycle      = at;
      }
      sched_wait(&st, ins, bars);

      if (is_variable(ins->op))
      {
         const bool has_result = ins->d != MXW_RZ && ins->nd;
         if (has_result)
         {
            wr = sched_barrier(&st, ins, NO_BARRIER);
            st.busy = (uint8_t)(st.busy | (1u << wr));
            st.set_at[wr] = st.cycle;
         }
         if (nregs && (!has_result || overwritten_later(ins, n - i, regs, nregs)))
         {
            rd = sched_barrier(&st, ins, wr);
            st.busy = (uint8_t)(st.busy | (1u << rd));
            st.set_at[rd] = st.cycle;
            for (j = 0; j < nregs; j++)
               st.rd[regs[j]] = (uint8_t)(st.rd[regs[j]] | (1u << rd));
         }
         if (has_result)
            for (j = 0; j < ins->nd; j++)
            {
               st.wr[ins->d + j]    = (uint8_t)wr;
               st.ready[ins->d + j] = 0;
            }
      }
      else if (ins->d != MXW_RZ)
         for (j = 0; j < ins->nd; j++)
            st.ready[ins->d + j] = st.cycle + LATENCY_ALU;
      if (ins->pd != MXW_PT)
         st.ready_p[ins->pd & 7] = st.cycle + LATENCY_PRED;
      if ((ins->aux & MXW_CC) && ins->op == MXW_IADD)
         st.ready_cc = st.cycle + LATENCY_ALU;

      if (ins->op == MXW_EXIT)
         stall = LATENCY_EXIT;
      else if (is_flow(ins->op))
         stall = LATENCY_FLOW;
      ins->sched |= stall | (uint32_t)wr << 5 | (uint32_t)rd << 8;
      st.cycle   += stall;
   }
}

/* ---- the words ---- */

struct code
{
   uint64_t w;
   bool     ok;
};

static void put(struct code *c, unsigned pos, unsigned bits, uint32_t v)
{
   if (bits < 32 && (v >> bits))
      c->ok = false;
   c->w |= (uint64_t)v << pos;
}

static void put_signed(struct code *c, unsigned pos, unsigned bits, int32_t v)
{
   const int32_t lim = (int32_t)1 << (bits - 1);
   if (v < -lim || v >= lim)
      c->ok = false;
   c->w |= (uint64_t)((uint32_t)v & (((uint32_t)1 << bits) - 1)) << pos;
}

static void op_word(struct code *c, uint32_t hi)
{
   c->w |= (uint64_t)hi << 32;
}

/* An operation whose b is a register, a constant or a short immediate */
static void put_b(struct code *c, const struct mxw_ins *ins, uint32_t reg, uint32_t cb,
      uint32_t imm, bool is_float)
{
   switch (ins->b_kind)
   {
      case MXW_B_REG:
         op_word(c, reg);
         put(c, 20, 8, ins->b);
         break;
      case MXW_B_CB:
         op_word(c, cb);
         if (ins->imm & 3)
            c->ok = false;
         put(c, 20, 14, ins->imm >> 2);
         put(c, 34, 5, ins->cb);
         break;
      default:
      {
         const uint32_t v = is_float ? ins->imm >> 12 : ins->imm & 0xFFFFFu;
         op_word(c, imm);
         if (!mxw_imm_is_short(ins->imm, is_float))
            c->ok = false;
         put(c, 20, 19, v & 0x7FFFFu);
         put(c, 56, 1, v >> 19);
         break;
      }
   }
}

static bool long_imm(const struct mxw_ins *ins, bool is_float)
{
   return ins->b_kind == MXW_B_IMM && !mxw_imm_is_short(ins->imm, is_float);
}

static void put_flow(struct code *c, uint32_t hi, bool guarded)
{
   op_word(c, hi);
   if (guarded)
      put(c, 0, 5, 0xF);
}

static uint64_t encode_one(const struct mxw_ins *ins, uint32_t index, bool *ok)
{
   const uint32_t aux = ins->aux;
   const uint32_t sub = MXW_SUB_OF(aux);
   const uint32_t na  = (aux & MXW_NEG_A) ? 1 : 0;
   const uint32_t aa  = (aux & MXW_ABS_A) ? 1 : 0;
   const uint32_t nb  = (aux & MXW_NEG_B) ? 1 : 0;
   const uint32_t ab  = (aux & MXW_ABS_B) ? 1 : 0;
   const uint32_t sat = (aux & MXW_SAT) ? 1 : 0;
   const uint32_t sgn = (aux & MXW_SIGNED) ? 1 : 0;
   bool guarded       = true;
   struct code c;

   c.w  = 0;
   c.ok = true;
   switch (ins->op)
   {
      case MXW_NOP:
         op_word(&c, 0x50B00000);
         put(&c, 8, 5, 0xF);
         break;
      case MXW_MOV:
         if (ins->b_kind == MXW_B_IMM)
         {
            op_word(&c, 0x01000000);
            put(&c, 20, 32, ins->imm);
            put(&c, 12, 4, 0xF);
         }
         else
         {
            put_b(&c, ins, 0x5C980000, 0x4C980000, 0, false);
            put(&c, 39, 4, 0xF);
         }
         put(&c, 0, 8, ins->d);
         break;
      case MXW_FADD:
         if (long_imm(ins, true))
         {
            op_word(&c, 0x08000000);
            put(&c, 20, 32, ins->imm);
            put(&c, 57, 1, ab);
            put(&c, 56, 1, na);
            put(&c, 54, 1, aa);
            put(&c, 53, 1, nb);
            if (sat)
               c.ok = false;
         }
         else
         {
            put_b(&c, ins, 0x5C580000, 0x4C580000, 0x38580000, true);
            put(&c, 50, 1, sat);
            put(&c, 49, 1, ab);
            put(&c, 48, 1, na);
            put(&c, 46, 1, aa);
            put(&c, 45, 1, nb);
         }
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_FMUL:
         if (aa || ab)
            c.ok = false;
         if (long_imm(ins, true))
         {
            op_word(&c, 0x1E000000);
            put(&c, 20, 32, ins->imm ^ ((na ^ nb) << 31));
            put(&c, 55, 1, sat);
            put(&c, 53, 2, (sub & MXW_FMUL_FMZ) ? 2 : 0);
         }
         else
         {
            put_b(&c, ins, 0x5C680000, 0x4C680000, 0x38680000, true);
            put(&c, 50, 1, sat);
            put(&c, 48, 1, na ^ nb);
            put(&c, 44, 2, (sub & MXW_FMUL_FMZ) ? 2 : 0);
         }
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_FMNMX:
         put_b(&c, ins, 0x5C600000, 0x4C600000, 0x38600000, true);
         put(&c, 49, 1, ab);
         put(&c, 48, 1, na);
         put(&c, 46, 1, aa);
         put(&c, 45, 1, nb);
         put(&c, 42, 1, sub);
         put(&c, 39, 3, MXW_PT);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_IADD:
         if (long_imm(ins, false))
         {
            op_word(&c, 0x1C000000);
            put(&c, 20, 32, ins->imm);
            put(&c, 56, 1, na);
            put(&c, 53, 1, (aux & MXW_X) ? 1 : 0);
            put(&c, 52, 1, (aux & MXW_CC) ? 1 : 0);
            if (nb)
               c.ok = false;
         }
         else
         {
            put_b(&c, ins, 0x5C100000, 0x4C100000, 0x38100000, false);
            put(&c, 49, 1, na);
            put(&c, 48, 1, nb);
            put(&c, 47, 1, (aux & MXW_CC) ? 1 : 0);
            put(&c, 43, 1, (aux & MXW_X) ? 1 : 0);
         }
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_IMNMX:
         put_b(&c, ins, 0x5C200000, 0x4C200000, 0x38200000, false);
         put(&c, 48, 1, sgn);
         put(&c, 42, 1, sub);
         put(&c, 39, 3, MXW_PT);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_SHL:
         put_b(&c, ins, 0x5C480000, 0x4C480000, 0x38480000, false);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_SHR:
         put_b(&c, ins, 0x5C280000, 0x4C280000, 0x38280000, false);
         put(&c, 48, 1, sgn);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_LOP:
         /* nb and na invert here */
         if (long_imm(ins, false))
         {
            op_word(&c, 0x04000000);
            put(&c, 20, 32, ins->imm);
            put(&c, 56, 1, nb);
            put(&c, 55, 1, na);
            put(&c, 53, 2, sub);
         }
         else
         {
            put_b(&c, ins, 0x5C400000, 0x4C400000, 0x38400000, false);
            put(&c, 48, 3, MXW_PT);
            put(&c, 41, 2, sub);
            put(&c, 40, 1, nb);
            put(&c, 39, 1, na);
         }
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_BFE:
         put_b(&c, ins, 0x5C000000, 0x4C000000, 0x38000000, false);
         put(&c, 48, 1, sgn);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_XMAD:
      {
         const uint32_t cmode = (sub & MXW_XMAD_CBCC) ? 4 : 0;
         const uint32_t psl   = sub & (MXW_XMAD_PSL | MXW_XMAD_MRG);
         switch (ins->b_kind)
         {
            case MXW_B_REG:
               op_word(&c, 0x5B000000);
               put(&c, 20, 8, ins->b);
               put(&c, 36, 2, psl);
               put(&c, 50, 3, cmode);
               put(&c, 35, 1, (sub & MXW_XMAD_HB) ? 1 : 0);
               break;
            case MXW_B_CB:
               /* two bits of mode: b goes with no shifted c here */
               op_word(&c, 0x4E000000);
               put(&c, 20, 14, ins->imm >> 2);
               put(&c, 34, 5, ins->cb);
               put(&c, 55, 2, psl);
               put(&c, 52, 1, (sub & MXW_XMAD_HB) ? 1 : 0);
               if (cmode || (ins->imm & 3))
                  c.ok = false;
               break;
            default:
               op_word(&c, 0x36000000);
               put(&c, 20, 16, ins->imm);
               put(&c, 36, 2, psl);
               put(&c, 50, 3, cmode);
               if (sub & MXW_XMAD_HB)
                  c.ok = false;
               break;
         }
         put(&c, 53, 1, (sub & MXW_XMAD_HA) ? 1 : 0);
         put(&c, 48, 1, (sub & MXW_XMAD_SA) ? 1 : 0);
         put(&c, 49, 1, (sub & MXW_XMAD_SB) ? 1 : 0);
         put(&c, 39, 8, ins->c);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      }
      case MXW_SEL:
         put_b(&c, ins, 0x5CA00000, 0x4CA00000, 0x38A00000, false);
         put(&c, 39, 4, ins->p);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_RRO:
         put_b(&c, ins, 0x5C900000, 0x4C900000, 0x38900000, true);
         put(&c, 49, 1, ab);
         put(&c, 45, 1, nb);
         put(&c, 39, 1, sub == MXW_MUFU_EX2);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_F2F:
         put_b(&c, ins, 0x5CA80000, 0x4CA80000, 0x38A80000, true);
         put(&c, 50, 1, sat);
         put(&c, 49, 1, ab);
         put(&c, 45, 1, nb);
         if (sub != MXW_RND_NONE)
         {
            put(&c, 42, 1, 1);
            put(&c, 39, 2, sub);
         }
         put(&c, 10, 2, 2);
         put(&c, 8, 2, 2);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_F2I:
         put_b(&c, ins, 0x5CB00000, 0x4CB00000, 0x38B00000, true);
         put(&c, 49, 1, ab);
         put(&c, 45, 1, nb);
         put(&c, 39, 2, sub & 3);
         put(&c, 12, 1, sgn);
         put(&c, 10, 2, 2);
         put(&c, 8, 2, (sub & MXW_F2I_16) ? 1 : 2);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_I2F:
         put_b(&c, ins, 0x5CB80000, 0x4CB80000, 0x38B80000, false);
         put(&c, 13, 1, sgn);
         put(&c, 10, 2, 2);
         put(&c, 8, 2, 2);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_MUFU:
         op_word(&c, 0x50800000);
         put(&c, 50, 1, sat);
         put(&c, 48, 1, na);
         put(&c, 46, 1, aa);
         put(&c, 20, 4, sub);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_FSETP:
         put_b(&c, ins, 0x5BB00000, 0x4BB00000, 0x36B00000, true);
         put(&c, 48, 4, sub);
         put(&c, 44, 1, ab);
         put(&c, 43, 1, na);
         put(&c, 39, 4, ins->p);
         put(&c, 8, 8, ins->a);
         put(&c, 7, 1, aa);
         put(&c, 6, 1, nb);
         put(&c, 3, 3, ins->pd);
         put(&c, 0, 3, MXW_PT);
         break;
      case MXW_ISETP:
         put_b(&c, ins, 0x5B600000, 0x4B600000, 0x36600000, false);
         put(&c, 49, 3, sub);
         put(&c, 48, 1, sgn);
         put(&c, 39, 4, ins->p);
         put(&c, 8, 8, ins->a);
         put(&c, 3, 3, ins->pd);
         put(&c, 0, 3, MXW_PT);
         break;
      case MXW_PSETP:
         op_word(&c, 0x50900000);
         put(&c, 39, 3, MXW_PT);
         put(&c, 29, 4, ins->p2);
         put(&c, 24, 2, sub);
         put(&c, 12, 4, ins->p);
         put(&c, 3, 3, ins->pd);
         put(&c, 0, 3, MXW_PT);
         break;
      case MXW_LDC:
         op_word(&c, 0xEF900000);
         put(&c, 48, 3, 4);
         put(&c, 36, 5, ins->cb);
         put(&c, 20, 16, ins->imm & 0xFFFFu);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_ALD:
         op_word(&c, 0xEFD80000);
         put(&c, 39, 8, MXW_RZ);
         put(&c, 20, 10, ins->imm);
         put(&c, 8, 8, MXW_RZ);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_AST:
         op_word(&c, 0xEFF00000);
         put(&c, 39, 8, MXW_RZ);
         put(&c, 20, 10, ins->imm);
         put(&c, 8, 8, MXW_RZ);
         put(&c, 0, 8, ins->b);
         break;
      case MXW_IPA:
         op_word(&c, 0xE0000000);
         put(&c, 54, 2, sub & 3);
         put(&c, 52, 2, (sub & MXW_IPA_CENTROID) ? 1 : 0);
         put(&c, 47, 3, MXW_PT);
         put(&c, 39, 8, MXW_RZ);
         put(&c, 28, 10, ins->imm);
         put(&c, 20, 8, ins->a);
         put(&c, 8, 8, MXW_RZ);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_TEX:
         if (sub & MXW_TEX_BINDLESS)
         {
            op_word(&c, 0xDEB80000);
            put(&c, 37, 2, sub & 3);
            put(&c, 36, 1, (sub & MXW_TEX_OFFSETS) ? 1 : 0);
         }
         else
         {
            op_word(&c, 0xC0380000);
            put(&c, 55, 2, sub & 3);
            put(&c, 54, 1, (sub & MXW_TEX_OFFSETS) ? 1 : 0);
            put(&c, 36, 13, ins->handle);
         }
         put(&c, 31, 4, ins->mask);
         put(&c, 29, 2, (sub & MXW_TEX_1D) ? 0 : 1);
         put(&c, 28, 1, (sub & MXW_TEX_ARRAY) ? 1 : 0);
         put(&c, 20, 8, ins->b);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_TLD:
         op_word(&c, (sub & MXW_TEX_BINDLESS) ? 0xDD380000 : 0xDC380000);
         put(&c, 55, 1, (sub & 3) == MXW_TEX_LOD_ZERO ? 0 : 1);
         if (!(sub & MXW_TEX_BINDLESS))
            put(&c, 36, 13, ins->handle);
         put(&c, 35, 1, (sub & MXW_TEX_OFFSETS) ? 1 : 0);
         put(&c, 31, 4, ins->mask);
         put(&c, 29, 2, (sub & MXW_TEX_1D) ? 0 : 1);
         put(&c, 28, 1, (sub & MXW_TEX_ARRAY) ? 1 : 0);
         put(&c, 20, 8, ins->b);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_TXQ:
         op_word(&c, 0xDF480000);
         put(&c, 36, 13, ins->handle);
         put(&c, 31, 4, ins->mask);
         put(&c, 22, 6, 1);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_SHFL:
         /* the pixel across (1) or down (2), by exchange within the quad */
         op_word(&c, 0xEF100000);
         put(&c, 48, 3, MXW_PT);
         put(&c, 34, 13, 0x1C03);
         put(&c, 30, 2, 3);
         put(&c, 28, 2, 3);
         put(&c, 20, 5, sub);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_FSWZADD:
         op_word(&c, 0x50F80000);
         put(&c, 28, 8, sub);
         put(&c, 20, 8, ins->b);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_LDG:
         op_word(&c, 0xEED00000);
         put(&c, 48, 3, 4);
         put(&c, 45, 1, 1);
         put_signed(&c, 20, 24, (int32_t)ins->imm);
         put(&c, 8, 8, ins->a);
         put(&c, 0, 8, ins->d);
         break;
      case MXW_ATOM:
         if (ins->d == MXW_RZ && sub < MXW_ATOM_XCHG)
         {
            op_word(&c, 0xEBF80000);
            put(&c, 23, 3, sub);
            put(&c, 20, 3, sgn);
            put(&c, 0, 8, ins->b);
         }
         else
         {
            op_word(&c, 0xED000000);
            put(&c, 52, 4, sub);
            put(&c, 49, 3, sgn);
            put(&c, 20, 8, ins->b);
            put(&c, 0, 8, ins->d);
         }
         put(&c, 48, 1, 1);
         put_signed(&c, 28, 20, (int32_t)ins->imm);
         put(&c, 8, 8, ins->a);
         break;
      case MXW_KIL:
         put_flow(&c, 0xE3300000, true);
         break;
      case MXW_EXIT:
         put_flow(&c, 0xE3000000, true);
         break;
      case MXW_SYNC:
         put_flow(&c, 0xF0F80000, true);
         break;
      case MXW_BRK:
         put_flow(&c, 0xE3400000, true);
         break;
      case MXW_CONT:
         put_flow(&c, 0xE3500000, true);
         break;
      case MXW_RET:
         put_flow(&c, 0xE3200000, true);
         break;
      case MXW_BRA:
      case MXW_SSY:
      case MXW_PBK:
      case MXW_PCNT:
      case MXW_PRET:
         guarded = ins->op == MXW_BRA;
         put_flow(&c, ins->op == MXW_BRA ? 0xE2400000 : ins->op == MXW_SSY ? 0xE2900000 :
               ins->op == MXW_PBK ? 0xE2A00000 : ins->op == MXW_PCNT ? 0xE2B00000 : 0xE2700000,
               guarded);
         put_signed(&c, 20, 24,
               (int32_t)mxw_offset(ins->target) - (int32_t)(mxw_offset(index) + 8));
         break;
      default:
         c.ok = false;
         break;
   }
   if (guarded)
      put(&c, 16, 4, ins->guard);
   if (!c.ok)
      *ok = false;
   return c.w;
}

static void store(uint8_t *out, uint64_t w)
{
   unsigned i;
   for (i = 0; i < 8; i++)
      out[i] = (uint8_t)(w >> (8 * i));
}

bool mxw_encode(const struct mxw_ins *list, uint32_t n, uint8_t *out)
{
   const uint32_t total = mxw_code_size(n) / 32 * 3;
   uint64_t sched       = 0;
   bool ok              = true;
   uint32_t i;

   for (i = 0; i < total; i++)
   {
      struct mxw_ins pad;
      const struct mxw_ins *ins = &list[i];
      uint32_t bits;
      if (i >= n)
      {
         mxw_ins_init(&pad, i == n ? MXW_BRA : MXW_NOP);
         pad.target = (int32_t)i;
         pad.sched  = i == n ? 0x7FF : 0x7E0;
         ins        = &pad;
      }
      if (i % 3 == 0)
         sched = 0;
      bits   = ins->sched;
      sched |= (uint64_t)bits << (21 * (i % 3));
      store(out + mxw_offset(i), encode_one(ins, i, &ok));
      if (i % 3 == 2)
         store(out + (i / 3) * 32, sched);
   }
   return ok;
}
