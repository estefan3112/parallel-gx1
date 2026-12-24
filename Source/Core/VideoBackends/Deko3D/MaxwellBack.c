/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Scalar SSA to Maxwell code: small branches made choices, operands brought
 * to what each operation takes, predicates and registers given out, control
 * flow written with the GPU's own stack of pushes, and the module around it. */

#include "VideoBackends/Deko3D/MaxwellIR.h"

#include <string.h>

/* A side of a branch up to this many instructions runs whether taken or not */
#define FLATTEN_MAX 14u
/* nested pushes past which the stack is given memory to go on in */
#define STACK_ON_CHIP 8u
#define STACK_MEMORY  0x800u

#define END_POS 0x7FFFFFFF

struct back
{
   struct mxw_ctx *c;
   struct mxw_ins *out;
   uint32_t nout, cap_out;
   uint32_t *bits_in;     /* the values live into and out of each block */
   uint32_t *bits_out;
   uint32_t *cross;       /* a value by its number among those live between blocks */
   uint32_t ncross;
   uint32_t words;        /* of a block's bits */
   uint32_t max_reg;      /* registers used */
   uint32_t held[256];    /* the value in a register, as they are given out */
   uint32_t max_depth;    /* of pushes */
};

/* ---- the context ---- */

void mxw_fail(struct mxw_ctx *c, const char *msg, uint32_t what)
{
   if (c->err && c->err_cap)
   {
      char num[12];
      size_t len = strlen(msg);
      size_t n   = 0;
      do
      {
         num[n++] = (char)('0' + what % 10);
         what    /= 10;
      } while (what);
      if (len + n + 4 > c->err_cap)
         len = c->err_cap > n + 4 ? c->err_cap - n - 4 : 0;
      memcpy(c->err, msg, len);
      if (n + 4 <= c->err_cap)
      {
         c->err[len++] = ' ';
         c->err[len++] = '(';
         while (n)
            c->err[len++] = num[--n];
         c->err[len++] = ')';
      }
      c->err[len] = '\0';
   }
   if (c->status == MXW_OK)
      c->status = MXW_REFUSED;
   longjmp(c->fail, 1);
}

void *mxw_alloc(struct mxw_ctx *c, size_t size)
{
   void *p;
   size = (size + 15) & ~(size_t)15;
   if (size > c->mem_len - c->mem_used)
   {
      c->status = MXW_NO_ROOM;
      mxw_fail(c, "the work block is full", (uint32_t)(c->mem_len >> 10));
   }
   p            = c->mem + c->mem_used;
   c->mem_used += size;
   memset(p, 0, size);
   return p;
}

void *mxw_grow(struct mxw_ctx *c, void *table, uint32_t n, uint32_t *cap, size_t size)
{
   const uint32_t want = *cap ? *cap * 2 : 64;
   void *p             = mxw_alloc(c, want * size);
   if (n)
      memcpy(p, table, n * size);
   *cap = want;
   return p;
}

uint32_t mxw_new_block(struct mxw_ctx *c)
{
   struct mxw_block *b;
   if (c->nblocks >= c->cap_blocks)
      c->blocks = (struct mxw_block*)mxw_grow(c, c->blocks, c->nblocks, &c->cap_blocks,
            sizeof(*c->blocks));
   b = &c->blocks[c->nblocks];
   memset(b, 0, sizeof(*b));
   b->first  = -1;
   b->last   = -1;
   b->region = 0xFFFFFFFFu;
   return c->nblocks++;
}

uint32_t mxw_new_ins(struct mxw_ctx *c, unsigned op)
{
   struct mxw_irins *i;
   if (c->nins >= c->cap_ins)
      c->ins = (struct mxw_irins*)mxw_grow(c, c->ins, c->nins, &c->cap_ins, sizeof(*c->ins));
   i = &c->ins[c->nins];
   memset(i, 0, sizeof(*i));
   i->op   = (uint8_t)op;
   i->prev = -1;
   i->next = -1;
   i->na   = 1;
   i->nb   = 1;
   return c->nins++;
}

uint32_t mxw_new_vals(struct mxw_ctx *c, unsigned n, bool pred, uint32_t ins)
{
   const uint32_t first = c->nvals;
   while (c->nvals + n > c->cap_vals)
      c->vals = (struct mxw_val*)mxw_grow(c, c->vals, c->nvals, &c->cap_vals, sizeof(*c->vals));
   for (; n; n--)
   {
      struct mxw_val *v = &c->vals[c->nvals++];
      memset(v, 0, sizeof(*v));
      v->lo    = -0x7FFFFFFF - 1;
      v->hi    = 0x7FFFFFFF;
      v->ins   = ins;
      v->pred  = pred;
      v->reg   = -1;
      v->hint  = -1;
      v->cross = -1;
   }
   return first;
}

void mxw_link_last(struct mxw_ctx *c, uint32_t block, uint32_t ins)
{
   struct mxw_block *b = &c->blocks[block];
   c->ins[ins].block   = block;
   c->ins[ins].prev    = b->last;
   c->ins[ins].next    = -1;
   if (b->last >= 0)
      c->ins[b->last].next = (int32_t)ins;
   else
      b->first = (int32_t)ins;
   b->last = (int32_t)ins;
}

void mxw_link_after(struct mxw_ctx *c, uint32_t at, uint32_t ins)
{
   struct mxw_irins *a = &c->ins[at];
   struct mxw_irins *i = &c->ins[ins];
   i->block = a->block;
   i->prev  = (int32_t)at;
   i->next  = a->next;
   if (a->next >= 0)
      c->ins[a->next].prev = (int32_t)ins;
   else
      c->blocks[a->block].last = (int32_t)ins;
   a->next = (int32_t)ins;
}

void mxw_link_before(struct mxw_ctx *c, uint32_t at, uint32_t ins)
{
   struct mxw_irins *a = &c->ins[at];
   struct mxw_irins *i = &c->ins[ins];
   i->block = a->block;
   i->next  = (int32_t)at;
   i->prev  = a->prev;
   if (a->prev >= 0)
      c->ins[a->prev].next = (int32_t)ins;
   else
      c->blocks[a->block].first = (int32_t)ins;
   a->prev = (int32_t)ins;
}

void mxw_link_first(struct mxw_ctx *c, uint32_t block, uint32_t ins)
{
   if (c->blocks[block].first < 0)
      mxw_link_last(c, block, ins);
   else
      mxw_link_before(c, (uint32_t)c->blocks[block].first, ins);
}

void mxw_unlink(struct mxw_ctx *c, uint32_t ins)
{
   struct mxw_irins *i = &c->ins[ins];
   struct mxw_block *b = &c->blocks[i->block];
   if (i->prev >= 0)
      c->ins[i->prev].next = i->next;
   else
      b->first = i->next;
   if (i->next >= 0)
      c->ins[i->next].prev = i->prev;
   else
      b->last = i->prev;
   i->op   = MXW_IR_DEAD;
   i->prev = -1;
   i->next = -1;
}

void mxw_add_edge(struct mxw_ctx *c, uint32_t from, uint32_t to)
{
   struct mxw_block *b;
   if (c->nedges >= c->cap_edges)
      c->edges = (struct mxw_edge*)mxw_grow(c, c->edges, c->nedges, &c->cap_edges,
            sizeof(*c->edges));
   b = &c->blocks[to];
   c->edges[c->nedges].block = from;
   c->edges[c->nedges].next  = 0;
   if (b->preds)
      c->edges[b->preds_last].next = c->nedges;
   else
      b->preds = c->nedges;
   b->preds_last = c->nedges++;
   b->npreds++;
}

static struct mxw_ref none(void)
{
   struct mxw_ref r;
   memset(&r, 0, sizeof(r));
   return r;
}

static struct mxw_ref val(uint32_t v)
{
   struct mxw_ref r = none();
   r.kind = MXW_REF_VAL;
   r.v    = v;
   return r;
}

static bool is_val(struct mxw_ref r)
{
   return r.kind == MXW_REF_VAL;
}

static bool is_zero(struct mxw_ref r)
{
   return r.kind == MXW_REF_IMM && r.v == 0;
}

/* ---- what is never used ---- */

static bool has_effect(const struct mxw_irins *i)
{
   return i->op == MXW_AST || i->op == MXW_IR_OUT || i->op == MXW_ATOM;
}

static void use(struct mxw_ctx *c, struct mxw_ref r, unsigned n, uint32_t *stack, uint32_t *depth)
{
   unsigned k;
   if (!is_val(r))
      return;
   for (k = 0; k < n; k++)
   {
      struct mxw_val *v = &c->vals[r.v + k];
      if (v->uses++ == 0 && !c->ins[v->ins].pos)
      {
         c->ins[v->ins].pos = 1;
         stack[(*depth)++]  = v->ins;
      }
   }
}

static unsigned regs_from(const struct mxw_irins *i, unsigned s)
{
   return s == 0 ? i->na : s == 1 ? i->nb : 1;
}

/* Counts every value's uses, and takes out what has none */
static void dead_code(struct mxw_ctx *c)
{
   uint32_t *stack = (uint32_t*)mxw_alloc(c, c->nins * sizeof(*stack));
   uint32_t depth  = 0;
   uint32_t n, k;
   int32_t i, next;

   for (n = 0; n < c->nvals; n++)
      c->vals[n].uses = 0;
   for (n = 0; n < c->nins; n++)
      c->ins[n].pos = 0;
   for (n = 0; n < c->norder; n++)
   {
      const struct mxw_block *b = &c->blocks[c->order[n]];
      use(c, b->cond, 1, stack, &depth);
      for (i = b->first; i >= 0; i = c->ins[i].next)
         if (has_effect(&c->ins[i]) && !c->ins[i].pos)
         {
            c->ins[i].pos  = 1;
            stack[depth++] = (uint32_t)i;
         }
      while (depth)
      {
         const struct mxw_irins *ins = &c->ins[stack[--depth]];
         if (ins->op == MXW_IR_PHI)
            for (k = 0; k < ins->aux; k++)
               use(c, c->args[ins->imm + k], 1, stack, &depth);
         else
            for (k = 0; k < ins->ns; k++)
               use(c, ins->s[k], regs_from(ins, k), stack, &depth);
      }
   }
   for (n = 0; n < c->norder; n++)
      for (i = c->blocks[c->order[n]].first; i >= 0; i = next)
      {
         struct mxw_irins *ins = &c->ins[i];
         next = ins->next;
         if (!ins->pos)
            mxw_unlink(c, (uint32_t)i);
         else if (ins->mask)
         {
            /* a texture writes the components that are read */
            for (k = 0; k < 4; k++)
               if (!c->vals[ins->d + k].uses)
                  ins->mask = (uint8_t)(ins->mask & ~(1u << k));
         }
         else if (ins->op == MXW_ATOM && ins->nd && !c->vals[ins->d].uses)
            ins->nd = 0;
      }
}

/* ---- control flow made straight ---- */

static bool region_flat(const struct mxw_ctx *c, uint32_t region)
{
   const struct mxw_region *r = &c->regions[region];
   const struct mxw_block *m  = &c->blocks[r->merge];
   const struct mxw_block *p;
   if (m->npreds == 0)
      return true;
   if (r->kind == MXW_REGION_LOOP || m->npreds > 1)
      return false;
   p = &c->blocks[c->edges[m->preds].block];
   return p->region == region || p->opens == region;
}

static void drop_from_order(struct mxw_ctx *c, uint32_t at)
{
   memmove(&c->order[at], &c->order[at + 1], (c->norder - at - 1) * sizeof(*c->order));
   c->norder--;
}

/* The places blocks are laid out in; one that only kills is written where it
 * is gone to, and has none */
static void order_blocks(struct mxw_ctx *c)
{
   uint32_t n = 0;
   while (n < c->norder)
   {
      const struct mxw_block *b = &c->blocks[c->order[n]];
      if (b->term == MXW_TERM_KILL && b->first < 0 && b->npreds)
         drop_from_order(c, n);
      else
         n++;
   }
   for (n = 0; n < c->norder; n++)
      c->blocks[c->order[n]].order = n;
}

static void replace_pred(struct mxw_ctx *c, uint32_t block, uint32_t from, uint32_t to)
{
   uint32_t e;
   for (e = c->blocks[block].preds; e; e = c->edges[e].next)
      if (c->edges[e].block == from)
         c->edges[e].block = to;
}

static void append(struct mxw_ctx *c, uint32_t to, uint32_t from)
{
   int32_t i, next;
   for (i = c->blocks[from].first; i >= 0; i = next)
   {
      next = c->ins[i].next;
      mxw_link_last(c, to, (uint32_t)i);
   }
   c->blocks[from].first = -1;
   c->blocks[from].last  = -1;
}

/* a goes on into b alone, and b comes from a alone: one block */
static bool merge_next(struct mxw_ctx *c, uint32_t a)
{
   struct mxw_block *x = &c->blocks[a];
   const uint32_t b    = x->succ[0];
   struct mxw_block *y;
   uint32_t k;
   if (x->term != MXW_TERM_JUMP)
      return false;
   y = &c->blocks[b];
   if (y->npreds != 1 || y->loop || b == a || (x->opens && !region_flat(c, x->opens)))
      return false;
   if (y->first >= 0 && c->ins[y->first].op == MXW_IR_PHI)
      return false;
   append(c, a, b);
   x->opens   = y->opens;
   x->term    = y->term;
   x->cond    = y->cond;
   x->succ[0] = y->succ[0];
   x->succ[1] = y->succ[1];
   x->cases   = y->cases;
   x->ncases  = y->ncases;
   if (x->term == MXW_TERM_JUMP || x->term == MXW_TERM_COND || x->term == MXW_TERM_SWITCH)
   {
      replace_pred(c, x->succ[0], b, a);
      if (x->term == MXW_TERM_COND)
         replace_pred(c, x->succ[1], b, a);
      for (k = 0; k < x->ncases; k++)
         replace_pred(c, c->cases[x->cases + k].block, b, a);
   }
   for (k = 0; k < c->norder; k++)
      if (c->order[k] == b)
      {
         drop_from_order(c, k);
         break;
      }
   y->npreds = 0;
   return true;
}

static bool small_side(const struct mxw_ctx *c, uint32_t side, uint32_t merge)
{
   const struct mxw_block *b = &c->blocks[side];
   uint32_t n = 0;
   int32_t i;
   if (b->npreds != 1 || b->loop || b->term != MXW_TERM_JUMP || b->succ[0] != merge)
      return false;
   for (i = b->first; i >= 0; i = c->ins[i].next)
   {
      switch (c->ins[i].op)
      {
         case MXW_AST:
         case MXW_IR_OUT:
         case MXW_ATOM:
         case MXW_LDG:
         case MXW_TEX:
         case MXW_TLD:
         case MXW_IR_PHI:
            return false;
         default:
            break;
      }
      if (++n > FLATTEN_MAX)
         return false;
   }
   return true;
}

/* A branch around little: both sides run, and its phis choose */
static bool flatten(struct mxw_ctx *c, uint32_t head)
{
   struct mxw_block *h = &c->blocks[head];
   uint32_t yes, no, merge, e, n, k;
   uint32_t from[2];
   int32_t i, next;
   if (h->term != MXW_TERM_COND || !h->opens ||
         c->regions[h->opens].kind != MXW_REGION_SELECT)
      return false;
   merge = c->regions[h->opens].merge;
   yes   = h->succ[0];
   no    = h->succ[1];
   if (c->blocks[merge].npreds != 2 || c->blocks[merge].loop ||
         (yes != merge && !small_side(c, yes, merge)) || (no != merge && !small_side(c, no, merge)))
      return false;
   from[0] = yes == merge ? head : yes;
   from[1] = no == merge ? head : no;
   if (yes != merge)
      append(c, head, yes);
   if (no != merge)
      append(c, head, no);
   for (i = c->blocks[merge].first; i >= 0 && c->ins[i].op == MXW_IR_PHI; i = next)
   {
      struct mxw_irins *phi = &c->ins[i];
      struct mxw_ref a      = none();
      struct mxw_ref b      = none();
      next = phi->next;
      for (e = c->blocks[merge].preds, n = 0; e; e = c->edges[e].next, n++)
      {
         if (c->edges[e].block == from[0])
            a = c->args[phi->imm + n];
         else if (c->edges[e].block == from[1])
            b = c->args[phi->imm + n];
      }
      c->blocks[merge].first = next;
      if (next >= 0)
         c->ins[next].prev = -1;
      else
         c->blocks[merge].last = -1;
      phi->op   = MXW_SEL;
      phi->s[0] = a;
      phi->s[1] = b;
      phi->s[2] = h->cond;
      phi->ns   = 3;
      phi->imm  = 0;
      phi->aux  = 0;
      mxw_link_last(c, head, (uint32_t)i);
   }
   for (k = 0; k < c->norder;)
   {
      if ((c->order[k] == yes && yes != merge) || (c->order[k] == no && no != merge))
         drop_from_order(c, k);
      else
         k++;
   }
   h->term    = MXW_TERM_JUMP;
   h->succ[0] = merge;
   h->cond    = none();
   h->opens   = 0;
   c->blocks[merge].npreds = 0;
   c->blocks[merge].preds  = 0;
   mxw_add_edge(c, head, merge);
   return true;
}

static void straighten(struct mxw_ctx *c)
{
   uint32_t n = c->norder;
   while (n--)
   {
      const uint32_t b = c->order[n];
      while (merge_next(c, b) || flatten(c, b)) {}
      if (n > c->norder)
         n = c->norder;
   }
}

/* ---- operands ---- */

struct mov_cache
{
   struct mxw_ref from[16];
   uint32_t       val[16];
   unsigned       n;
};

/* r as a register: zero is one, a value is in one, anything else is moved */
static struct mxw_ref to_reg(struct mxw_ctx *c, uint32_t at, struct mxw_ref r,
      struct mov_cache *cache)
{
   const uint8_t mod = r.mod;
   uint32_t i, v;
   unsigned k;
   if (is_val(r) || is_zero(r) || r.kind == MXW_REF_NONE)
      return r;
   r.mod = 0;
   for (k = 0; k < 16 && k < cache->n; k++)
      if (cache->from[k].v == r.v && cache->from[k].kind == r.kind && cache->from[k].cb == r.cb)
      {
         r     = val(cache->val[k]);
         r.mod = mod;
         return r;
      }
   i = mxw_new_ins(c, MXW_MOV);
   v = mxw_new_vals(c, 1, false, i);
   c->ins[i].s[0] = r;
   c->ins[i].ns   = 1;
   c->ins[i].nd   = 1;
   c->ins[i].d    = v;
   mxw_link_before(c, at, i);
   cache->from[cache->n % 16] = r;
   cache->val[cache->n % 16]  = v;
   cache->n++;
   r     = val(v);
   r.mod = mod;
   return r;
}

static struct mxw_ref fold_mod(struct mxw_ref r)
{
   if (r.kind == MXW_REF_IMM && r.mod)
   {
      if (r.mod & MXW_MOD_ABS)
         r.v &= 0x7FFFFFFFu;
      if (r.mod & MXW_MOD_NEG)
         r.v ^= 0x80000000u;
      r.mod = 0;
   }
   return r;
}

static void legal_ins(struct mxw_ctx *c, uint32_t n, struct mov_cache *cache)
{
   struct mxw_ref a  = fold_mod(c->ins[n].s[0]);
   struct mxw_ref b  = fold_mod(c->ins[n].s[1]);
   struct mxw_ref d  = c->ins[n].s[2];
   uint32_t aux      = c->ins[n].aux;
   uint32_t sub      = MXW_SUB_OF(aux);
   const unsigned op = c->ins[n].op;
   bool is_float     = false;
   bool long_ok      = false;

   switch (op)
   {
      case MXW_FADD:
      case MXW_FMUL:
      case MXW_FMNMX:
      case MXW_FSETP:
         is_float = true;
         /* fall through */
      case MXW_IADD:
      case MXW_IMNMX:
      case MXW_LOP:
      case MXW_ISETP:
         long_ok = op == MXW_FADD || op == MXW_FMUL || op == MXW_IADD || op == MXW_LOP;
         if (!is_val(a) && !is_zero(a) && (is_val(b) || is_zero(b)))
         {
            const struct mxw_ref t = a;
            a = b;
            b = t;
            if (op == MXW_IADD && (aux & (MXW_NEG_A | MXW_NEG_B)))
               aux ^= MXW_NEG_A | MXW_NEG_B;
            if (op == MXW_FSETP || op == MXW_ISETP)
               aux = (aux & ~MXW_SUB(5)) | MXW_SUB(((sub & 1) << 2) | ((sub & 4) >> 2));
            /* a long immediate is added as it is */
            if (op == MXW_IADD && b.kind == MXW_REF_IMM && (aux & MXW_NEG_B))
            {
               b.v  = 0u - b.v;
               aux &= ~MXW_NEG_B;
            }
         }
         a = to_reg(c, n, a, cache);
         if (b.kind == MXW_REF_IMM && !long_ok && !mxw_imm_is_short(b.v, is_float))
            b = to_reg(c, n, b, cache);
         break;
      case MXW_SHL:
      case MXW_SHR:
      case MXW_BFE:
      case MXW_SEL:
         a = to_reg(c, n, a, cache);
         if (b.kind == MXW_REF_IMM && !mxw_imm_is_short(b.v, false))
            b = to_reg(c, n, b, cache);
         break;
      case MXW_XMAD:
         a = to_reg(c, n, a, cache);
         d = to_reg(c, n, d, cache);
         if (b.kind == MXW_REF_IMM)
         {
            if (sub & (MXW_XMAD_MRG | MXW_XMAD_CBCC))
               b = to_reg(c, n, b, cache);
            else if (sub & MXW_XMAD_HB)
            {
               b.v >>= 16;
               aux  &= ~MXW_SUB(MXW_XMAD_HB);
            }
            else
               b.v &= 0xFFFF;
         }
         else if (b.kind == MXW_REF_CB && (sub & MXW_XMAD_CBCC))
            b = to_reg(c, n, b, cache);
         break;
      case MXW_RRO:
      case MXW_F2F:
      case MXW_F2I:
         if (a.kind == MXW_REF_IMM && !mxw_imm_is_short(a.v, true))
            a = to_reg(c, n, a, cache);
         break;
      case MXW_I2F:
         if (a.kind == MXW_REF_IMM && !mxw_imm_is_short(a.v, false))
            a = to_reg(c, n, a, cache);
         break;
      case MXW_MOV:
      case MXW_PSETP:
      case MXW_IR_PHI:
      case MXW_IR_GROUP:
      case MXW_IR_OUT:
      case MXW_IR_B2I:
         break;
      default:
         a = to_reg(c, n, a, cache);
         b = to_reg(c, n, b, cache);
         break;
   }
   c->ins[n].s[0] = a;
   c->ins[n].s[1] = b;
   c->ins[n].s[2] = d;
   c->ins[n].aux  = aux;
}

static void legalize(struct mxw_ctx *c)
{
   uint32_t n;
   int32_t i;
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b = c->order[n];
      struct mov_cache cache;
      cache.n = 0;
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
         legal_ins(c, (uint32_t)i, &cache);
      if (c->blocks[b].term == MXW_TERM_SWITCH && !is_val(c->blocks[b].cond))
      {
         /* what a switch looks at is in a register */
         const uint32_t mov = mxw_new_ins(c, MXW_MOV);
         const uint32_t v   = mxw_new_vals(c, 1, false, mov);
         c->ins[mov].s[0] = c->blocks[b].cond;
         c->ins[mov].ns   = 1;
         c->ins[mov].nd   = 1;
         c->ins[mov].d    = v;
         mxw_link_last(c, b, mov);
         c->blocks[b].cond = val(v);
      }
   }
}

/* ---- predicates: seven, and none lives past its block ---- */

struct pred_state
{
   uint32_t *kept;    /* a predicate's copy in a register, by value */
   uint32_t *again;   /* the value it was last made into again */
   uint32_t *where;   /* and the block that was in, + 1 */
   uint32_t  n;       /* values these cover */
};

/* v's copy in a register, made where v is */
static uint32_t pred_keep(struct mxw_ctx *c, struct pred_state *st, uint32_t v)
{
   uint32_t i, d;
   const uint32_t def = c->vals[v].ins;
   if (st->kept[v])
      return st->kept[v];
   if (c->ins[def].op == MXW_IR_I2B && !c->ins[def].s[0].mod)
      return st->kept[v] = c->ins[def].s[0].v;
   i = mxw_new_ins(c, MXW_IR_B2I);
   d = mxw_new_vals(c, 1, false, i);
   c->ins[i].s[0] = val(v);
   c->ins[i].ns   = 1;
   c->ins[i].nd   = 1;
   c->ins[i].d    = d;
   mxw_link_after(c, def, i);
   return st->kept[v] = d;
}

/* A new instruction that makes a predicate of a register again */
static uint32_t pred_back(struct mxw_ctx *c, uint32_t reg_val, uint32_t *made)
{
   const uint32_t i = mxw_new_ins(c, MXW_IR_I2B);
   const uint32_t d = mxw_new_vals(c, 1, true, i);
   c->ins[i].s[0] = val(reg_val);
   c->ins[i].ns   = 1;
   c->ins[i].nd   = 1;
   c->ins[i].d    = d;
   *made          = d;
   return i;
}

static bool is_pred(const struct mxw_ctx *c, struct mxw_ref r)
{
   return is_val(r) && c->vals[r.v].pred;
}

static void pred_local(struct mxw_ctx *c, struct pred_state *st, uint32_t block, int32_t at,
      struct mxw_ref *r)
{
   uint32_t made, ins;
   const uint32_t v = r->v;
   if (c->ins[c->vals[v].ins].block == block)
      return;
   if (v < st->n && st->where[v] == block + 1)
   {
      r->v = st->again[v];
      return;
   }
   ins = pred_back(c, pred_keep(c, st, v), &made);
   if (at >= 0)
      mxw_link_before(c, (uint32_t)at, ins);
   else
      mxw_link_last(c, block, ins);
   st->where[v] = block + 1;
   st->again[v] = made;
   r->v = made;
}

/* How far on a predicate is used next, from after i on: END_POS for never,
 * one less for the block's end */
static uint32_t next_use(const struct mxw_ctx *c, uint32_t block, int32_t i, uint32_t v,
      int32_t *who)
{
   uint32_t n = 1;
   unsigned k;
   for (; i >= 0; i = c->ins[i].next, n++)
      for (k = 0; k < c->ins[i].ns; k++)
         if (is_val(c->ins[i].s[k]) && c->ins[i].s[k].v == v)
         {
            *who = i;
            return n;
         }
   *who = -1;
   return is_val(c->blocks[block].cond) && c->blocks[block].cond.v == v ? END_POS - 1 : END_POS;
}

static void predicates(struct mxw_ctx *c)
{
   struct pred_state st;
   uint32_t n;
   int32_t i;
   unsigned k;

   st.n     = c->nvals;
   st.kept  = (uint32_t*)mxw_alloc(c, st.n * sizeof(uint32_t));
   st.again = (uint32_t*)mxw_alloc(c, st.n * sizeof(uint32_t));
   st.where = (uint32_t*)mxw_alloc(c, st.n * sizeof(uint32_t));
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b = c->order[n];
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
         for (k = 0; k < c->ins[i].ns; k++)
            if (is_pred(c, c->ins[i].s[k]) && c->ins[i].s[k].v < st.n)
            {
               struct mxw_ref r = c->ins[i].s[k];
               pred_local(c, &st, b, i, &r);
               c->ins[i].s[k] = r;
            }
      if (is_pred(c, c->blocks[b].cond))
      {
         struct mxw_ref r = c->blocks[b].cond;
         pred_local(c, &st, b, -1, &r);
         c->blocks[b].cond = r;
      }
   }
   /* each block's, given out in order; the one needed last goes to a
    * register when there are too many */
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b = c->order[n];
      uint32_t held[7];
      int32_t who;
      memset(held, 0, sizeof(held));
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
      {
         uint32_t v = c->ins[i].d;
         int free_p = -1;
         for (k = 0; k < 7; k++)
            if (held[k] && next_use(c, b, c->ins[i].next, held[k], &who) == END_POS)
               held[k] = 0;
         if (!c->ins[i].nd || !c->vals[v].pred)
            continue;
         for (k = 0; k < 7; k++)
            if (!held[k])
            {
               free_p = (int)k;
               break;
            }
         if (free_p < 0)
         {
            uint32_t far_off = 0;
            uint32_t old, made, back;
            for (k = 0; k < 7; k++)
            {
               const uint32_t d = next_use(c, b, c->ins[i].next, held[k], &who);
               if (d > far_off)
               {
                  far_off = d;
                  free_p  = (int)k;
               }
            }
            old = held[free_p];
            next_use(c, b, c->ins[i].next, old, &who);
            if (old < st.n)
               back = pred_keep(c, &st, old);
            else
               back = c->ins[c->vals[old].ins].s[0].v;  /* one made from a register */
            back = pred_back(c, back, &made);
            if (who >= 0)
               mxw_link_before(c, (uint32_t)who, back);
            else
               mxw_link_last(c, b, back);
            for (who = c->ins[back].next; who >= 0; who = c->ins[who].next)
               for (k = 0; k < c->ins[who].ns; k++)
                  if (is_val(c->ins[who].s[k]) && c->ins[who].s[k].v == old)
                     c->ins[who].s[k].v = made;
            if (is_val(c->blocks[b].cond) && c->blocks[b].cond.v == old)
               c->blocks[b].cond.v = made;
         }
         held[free_p]   = v;
         c->vals[v].reg = (int16_t)free_p;
      }
   }
}

/* ---- where a branch meets phis: a block of the way's own ---- */

static void split_edges(struct mxw_ctx *c)
{
   uint32_t n;
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t m = c->order[n];
      uint32_t e;
      if (c->blocks[m].first < 0 || c->ins[c->blocks[m].first].op != MXW_IR_PHI)
         continue;
      for (e = c->blocks[m].preds; e; e = c->edges[e].next)
      {
         const uint32_t p = c->edges[e].block;
         uint32_t s, k, at;
         if (c->blocks[p].term == MXW_TERM_JUMP)
            continue;
         s = mxw_new_block(c);
         c->blocks[s].term    = MXW_TERM_JUMP;
         c->blocks[s].succ[0] = m;
         c->blocks[s].region  = c->blocks[p].opens ? c->blocks[p].opens : c->blocks[p].region;
         if (c->blocks[p].succ[0] == m)
            c->blocks[p].succ[0] = s;
         if (c->blocks[p].term == MXW_TERM_COND && c->blocks[p].succ[1] == m)
            c->blocks[p].succ[1] = s;
         for (k = 0; k < c->blocks[p].ncases; k++)
            if (c->cases[c->blocks[p].cases + k].block == m)
               c->cases[c->blocks[p].cases + k].block = s;
         c->edges[e].block = s;
         mxw_add_edge(c, p, s);
         if (c->norder >= c->cap_order)
            c->order = (uint32_t*)mxw_grow(c, c->order, c->norder, &c->cap_order,
                  sizeof(*c->order));
         /* just before what it goes to; after what it comes from, going back */
         at = n;
         if (c->blocks[m].loop)
            for (k = n; k < c->norder; k++)
               if (c->order[k] == p)
                  at = k + 1;
         memmove(&c->order[at + 1], &c->order[at], (c->norder - at) * sizeof(*c->order));
         c->order[at] = s;
         c->norder++;
         if (at <= n)
            n++;
      }
   }
}

/* ---- registers ---- */

static void set_bit(uint32_t *bits, uint32_t n)
{
   bits[n >> 5] |= 1u << (n & 31);
}

static bool get_bit(const uint32_t *bits, uint32_t n)
{
   return ((bits[n >> 5] >> (n & 31)) & 1) != 0;
}

static uint32_t phi_number(const struct mxw_ctx *c, uint32_t block, uint32_t pred)
{
   uint32_t e = c->blocks[block].preds;
   uint32_t n;
   for (n = 0; e; e = c->edges[e].next, n++)
      if (c->edges[e].block == pred)
         return n;
   return 0xFFFFFFFFu;
}

static bool is_gpr(const struct mxw_ctx *c, struct mxw_ref r)
{
   return is_val(r) && !c->vals[r.v].pred;
}

static uint32_t succ_count(const struct mxw_block *b)
{
   switch (b->term)
   {
      case MXW_TERM_JUMP:   return 1;
      case MXW_TERM_COND:   return 2;
      case MXW_TERM_SWITCH: return 1 + b->ncases;
      default:              break;
   }
   return 0;
}

static uint32_t succ_of(const struct mxw_ctx *c, const struct mxw_block *b, uint32_t k)
{
   if (b->term == MXW_TERM_SWITCH && k)
      return c->cases[b->cases + k - 1].block;
   return b->succ[k];
}

static void note_cross(struct back *k, uint32_t v)
{
   struct mxw_val *x = &k->c->vals[v];
   if (x->cross < 0)
   {
      x->cross = (int32_t)k->ncross;
      k->cross[k->ncross++] = v;
   }
}

/* The phis' operands as block ends going to its one successor */
static uint32_t phi_args(const struct mxw_ctx *c, uint32_t block, uint32_t *number)
{
   const struct mxw_block *b = &c->blocks[block];
   if (b->term != MXW_TERM_JUMP || c->blocks[b->succ[0]].first < 0 ||
         c->ins[c->blocks[b->succ[0]].first].op != MXW_IR_PHI)
      return 0;
   *number = phi_number(c, b->succ[0], block);
   return b->succ[0];
}

static void liveness(struct back *k)
{
   struct mxw_ctx *c = k->c;
   uint32_t *gen;
   uint32_t *def;
   uint32_t n, w, s, num;
   int32_t i;
   unsigned j, r;
   bool again = true;

   k->cross = (uint32_t*)mxw_alloc(c, c->nvals * sizeof(uint32_t));
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b = c->order[n];
      const uint32_t m = phi_args(c, b, &num);
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
      {
         const struct mxw_irins *ins = &c->ins[i];
         if (ins->op == MXW_IR_PHI)
         {
            note_cross(k, ins->d);
            continue;
         }
         for (j = 0; j < ins->ns; j++)
            if (is_gpr(c, ins->s[j]))
               for (r = 0; r < regs_from(ins, j); r++)
                  if (c->ins[c->vals[ins->s[j].v + r].ins].block != b)
                     note_cross(k, ins->s[j].v + r);
      }
      if (is_gpr(c, c->blocks[b].cond) &&
            c->ins[c->vals[c->blocks[b].cond.v].ins].block != b)
         note_cross(k, c->blocks[b].cond.v);
      if (m)
         for (i = c->blocks[m].first; i >= 0 && c->ins[i].op == MXW_IR_PHI; i = c->ins[i].next)
         {
            const struct mxw_ref a = c->args[c->ins[i].imm + num];
            if (is_gpr(c, a))
               note_cross(k, a.v);
         }
   }
   k->words    = (k->ncross + 31) / 32 + 1;
   k->bits_in  = (uint32_t*)mxw_alloc(c, (size_t)c->nblocks * k->words * 4);
   k->bits_out = (uint32_t*)mxw_alloc(c, (size_t)c->nblocks * k->words * 4);
   gen         = (uint32_t*)mxw_alloc(c, (size_t)c->nblocks * k->words * 4);
   def         = (uint32_t*)mxw_alloc(c, (size_t)c->nblocks * k->words * 4);
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b = c->order[n];
      const uint32_t m = phi_args(c, b, &num);
      uint32_t *g      = gen + (size_t)b * k->words;
      uint32_t *d      = def + (size_t)b * k->words;
      uint32_t *o      = k->bits_out + (size_t)b * k->words;
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
      {
         const struct mxw_irins *ins = &c->ins[i];
         if (ins->op != MXW_IR_PHI)
            for (j = 0; j < ins->ns; j++)
               if (is_gpr(c, ins->s[j]))
                  for (r = 0; r < regs_from(ins, j); r++)
                  {
                     const int32_t x = c->vals[ins->s[j].v + r].cross;
                     if (x >= 0 && !get_bit(d, (uint32_t)x))
                        set_bit(g, (uint32_t)x);
                  }
         for (j = 0; j < ins->nd; j++)
            if (c->vals[ins->d + j].cross >= 0)
               set_bit(d, (uint32_t)c->vals[ins->d + j].cross);
      }
      if (is_gpr(c, c->blocks[b].cond))
      {
         const int32_t x = c->vals[c->blocks[b].cond.v].cross;
         if (x >= 0 && !get_bit(d, (uint32_t)x))
            set_bit(g, (uint32_t)x);
      }
      if (m)
         for (i = c->blocks[m].first; i >= 0 && c->ins[i].op == MXW_IR_PHI; i = c->ins[i].next)
         {
            const struct mxw_ref a = c->args[c->ins[i].imm + num];
            if (is_gpr(c, a))
               set_bit(o, (uint32_t)c->vals[a.v].cross);
         }
   }
   while (again)
   {
      again = false;
      n = c->norder;
      while (n--)
      {
         const uint32_t b = c->order[n];
         uint32_t *in     = k->bits_in + (size_t)b * k->words;
         uint32_t *o      = k->bits_out + (size_t)b * k->words;
         for (s = 0; s < succ_count(&c->blocks[b]); s++)
         {
            const uint32_t *si = k->bits_in + (size_t)succ_of(c, &c->blocks[b], s) * k->words;
            for (w = 0; w < k->words; w++)
               o[w] |= si[w];
         }
         for (w = 0; w < k->words; w++)
         {
            const uint32_t v = (gen + (size_t)b * k->words)[w] |
                  (o[w] & ~(def + (size_t)b * k->words)[w]);
            if (v != in[w])
            {
               in[w] = v;
               again = true;
            }
         }
      }
   }
}

static bool run_free(const struct back *k, uint32_t base, unsigned n)
{
   unsigned i;
   if (base + n > MXW_RZ)
      return false;
   for (i = 0; i < n; i++)
      if (k->held[base + i])
         return false;
   return true;
}

/* n registers one after the other, the first at a multiple of what n needs */
static uint32_t find_run(struct back *k, unsigned n, int32_t hint)
{
   const unsigned align = n > 2 ? 4 : n;
   uint32_t base;
   if (hint >= 0 && (uint32_t)hint % align == 0 && run_free(k, (uint32_t)hint, n))
      return (uint32_t)hint;
   for (base = 0; base + n <= MXW_RZ; base += align)
      if (run_free(k, base, n))
         return base;
   mxw_fail(k->c, "out of registers", k->max_reg);
   return 0;
}

static void hold(struct back *k, uint32_t v, uint32_t reg)
{
   k->c->vals[v].reg = (int16_t)reg;
   k->held[reg]      = v;
   if (reg + 1 > k->max_reg)
      k->max_reg = reg + 1;
}

/* Where a value would best be: in the place of the group, phi or output it
 * goes into */
static int32_t wish(struct back *k, uint32_t v)
{
   struct mxw_ctx *c   = k->c;
   struct mxw_val *x   = &c->vals[v];
   struct mxw_irins *g = &c->ins[x->group];
   if (!x->group || g->op == MXW_IR_DEAD)
      return -1;
   if (g->op == MXW_IR_OUT)
      return (int32_t)g->imm;
   if (g->op == MXW_IR_PHI)
   {
      /* the phi's place, or where it would go itself */
      if (c->vals[g->d].reg < 0 && c->vals[g->d].hint < 0 && c->vals[g->d].group &&
            c->ins[c->vals[g->d].group].op == MXW_IR_OUT)
         return (int32_t)c->ins[c->vals[g->d].group].imm;
      return c->vals[g->d].reg >= 0 ? c->vals[g->d].reg : c->vals[g->d].hint;
   }
   if (c->vals[g->d].hint < 0)
   {
      const unsigned align = g->nd > 2 ? 4 : g->nd;
      uint32_t base;
      for (base = 0; base + g->nd < 64; base += align)
         if (run_free(k, base, g->nd))
         {
            c->vals[g->d].hint = (int16_t)base;
            break;
         }
   }
   return c->vals[g->d].hint < 0 ? -1 : c->vals[g->d].hint + x->group_pos;
}

static void want(struct mxw_ctx *c, struct mxw_ref r, uint32_t ins, unsigned pos)
{
   if (is_gpr(c, r) && !c->vals[r.v].group)
   {
      c->vals[r.v].group     = ins;
      c->vals[r.v].group_pos = (uint8_t)pos;
   }
}

static void wishes(struct mxw_ctx *c)
{
   uint32_t n;
   int32_t i;
   unsigned k;
   for (n = 0; n < c->norder; n++)
      for (i = c->blocks[c->order[n]].first; i >= 0; i = c->ins[i].next)
      {
         const struct mxw_irins *ins = &c->ins[i];
         if (ins->op == MXW_IR_GROUP || ins->op == MXW_IR_OUT)
            for (k = 0; k < ins->ns; k++)
               want(c, ins->s[k], (uint32_t)i, k);
         else if (ins->op == MXW_IR_PHI)
            for (k = 0; k < ins->aux; k++)
               want(c, c->args[ins->imm + k], (uint32_t)i, 0);
      }
}

static void release(struct back *k, struct mxw_ref r, unsigned n, int32_t pos,
      const uint32_t *live_out)
{
   struct mxw_ctx *c = k->c;
   unsigned j;
   if (!is_gpr(c, r))
      return;
   for (j = 0; j < n; j++)
   {
      const struct mxw_val *v = &c->vals[r.v + j];
      if (v->last <= pos && (v->cross < 0 || !get_bit(live_out, (uint32_t)v->cross)) &&
            v->reg >= 0 && k->held[v->reg] == r.v + j)
         k->held[v->reg] = 0;
   }
}

static void note_last(struct mxw_ctx *c, struct mxw_ref r, unsigned n, int32_t pos)
{
   unsigned j;
   if (is_gpr(c, r))
      for (j = 0; j < n; j++)
         c->vals[r.v + j].last = pos;
}

static void registers(struct back *k)
{
   struct mxw_ctx *c = k->c;
   uint32_t n, x;
   int32_t i;
   unsigned j;

   wishes(c);
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b    = c->order[n];
      const uint32_t *in  = k->bits_in + (size_t)b * k->words;
      const uint32_t *out = k->bits_out + (size_t)b * k->words;
      int32_t pos         = 0;
      memset(k->held, 0, sizeof(k->held));
      for (x = 0; x < k->ncross; x++)
         if (get_bit(in, x))
         {
            const uint32_t v = k->cross[x];
            if (c->vals[v].reg < 0)
               mxw_fail(c, "a value read before it is written", v);
            k->held[c->vals[v].reg] = v;
            c->vals[v].last = 0;
         }
      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
      {
         struct mxw_irins *ins = &c->ins[i];
         ins->pos = (uint32_t)++pos;
         for (j = 0; j < ins->nd; j++)
            c->vals[ins->d + j].last = 0;
         if (ins->op != MXW_IR_PHI)
            for (j = 0; j < ins->ns; j++)
               /* what the program leaves is moved all at once */
               note_last(c, ins->s[j], regs_from(ins, j), ins->op == MXW_IR_OUT ? END_POS : pos);
      }
      note_last(c, c->blocks[b].cond, 1, END_POS);

      for (i = c->blocks[b].first; i >= 0; i = c->ins[i].next)
      {
         struct mxw_irins *ins = &c->ins[i];
         uint32_t base;
         unsigned count = 0;
         if (ins->op != MXW_IR_PHI)
            for (j = 0; j < ins->ns; j++)
               release(k, ins->s[j], regs_from(ins, j), (int32_t)ins->pos, out);
         if (!ins->nd || c->vals[ins->d].pred)
            continue;
         if (ins->mask)
         {
            for (j = 0; j < 4; j++)
               count += (ins->mask >> j) & 1;
            base = find_run(k, count, -1);
            for (j = 0, count = 0; j < 4; j++)
               if ((ins->mask >> j) & 1)
                  hold(k, ins->d + j, base + count++);
         }
         else
         {
            int32_t hint = ins->nd == 1 ? wish(k, ins->d) : -1;
            if (hint < 0)
               hint = c->vals[ins->d].hint;
            base = find_run(k, ins->nd, hint);
            for (j = 0; j < ins->nd; j++)
               hold(k, ins->d + j, base + j);
            if (c->vals[ins->d].group)
            {
               /* the first of a phi's to be placed is where the others go */
               const struct mxw_irins *g = &c->ins[c->vals[ins->d].group];
               if (g->op == MXW_IR_PHI && c->vals[g->d].hint < 0)
                  c->vals[g->d].hint = (int16_t)base;
            }
         }
         if (ins->op == MXW_IR_GROUP)
         {
            /* a register free as its operands are moved around */
            uint32_t s;
            for (s = 0; s < MXW_RZ; s++)
            {
               bool taken = k->held[s] != 0;
               for (j = 0; j < ins->ns; j++)
                  taken = taken || (is_val(ins->s[j]) && c->vals[ins->s[j].v].reg == (int16_t)s);
               if (!taken)
                  break;
            }
            ins->handle = (uint16_t)s;
         }
         for (j = 0; j < ins->nd; j++)
         {
            const struct mxw_val *v = &c->vals[ins->d + j];
            if (v->reg >= 0 && !v->last &&
                  (v->cross < 0 || !get_bit(out, (uint32_t)v->cross)))
               k->held[v->reg] = 0;
         }
      }
   }
}

/* ---- code ---- */

static struct mxw_ins *add(struct back *k, unsigned op)
{
   if (k->nout >= k->cap_out)
      k->out = (struct mxw_ins*)mxw_grow(k->c, k->out, k->nout, &k->cap_out, sizeof(*k->out));
   mxw_ins_init(&k->out[k->nout], op);
   return &k->out[k->nout++];
}

static uint8_t reg_of(const struct back *k, struct mxw_ref r)
{
   if (!is_val(r))
   {
      if (r.kind != MXW_REF_NONE && !is_zero(r))
         mxw_fail(k->c, "an operand that is in no register", r.kind);
      return MXW_RZ;
   }
   return (uint8_t)k->c->vals[r.v].reg;
}

static uint8_t pred_of(const struct back *k, struct mxw_ref r)
{
   if (r.kind == MXW_REF_BOOL)
      return (uint8_t)(MXW_PT | (r.v ? 0 : 8));
   return (uint8_t)(k->c->vals[r.v].reg | ((r.mod & MXW_MOD_NOT) ? 8 : 0));
}

static void set_b(const struct back *k, struct mxw_ins *o, struct mxw_ref r)
{
   if (r.kind == MXW_REF_CB)
   {
      o->b_kind = MXW_B_CB;
      o->cb     = (uint8_t)r.cb;
      o->imm    = r.v;
   }
   else if (r.kind == MXW_REF_IMM && r.v)
   {
      o->b_kind = MXW_B_IMM;
      o->imm    = r.v;
   }
   else
   {
      o->b  = reg_of(k, r);
      o->nb = 1;
   }
   if (r.mod & MXW_MOD_NEG)
      o->aux |= MXW_NEG_B;
   if (r.mod & MXW_MOD_ABS)
      o->aux |= MXW_ABS_B;
}

static void set_a(const struct back *k, struct mxw_ins *o, struct mxw_ref r, unsigned n)
{
   o->a  = reg_of(k, r);
   o->na = (uint8_t)n;
   if (r.mod & MXW_MOD_NEG)
      o->aux |= MXW_NEG_A;
   if (r.mod & MXW_MOD_ABS)
      o->aux |= MXW_ABS_A;
}

struct copy
{
   struct mxw_ref from;
   uint8_t to;
   bool    done;
};


/* n copies that all read before any writes, scratch a register none has */
static void moves(struct back *k, struct copy *m, unsigned n, uint32_t scratch)
{
   uint8_t src[64];
   unsigned i, j, left;
   if (n > 64)
      mxw_fail(k->c, "too many values at once", n);
   for (i = 0; i < n; i++)
   {
      src[i]    = is_val(m[i].from) ? (uint8_t)k->c->vals[m[i].from.v].reg : MXW_RZ;
      m[i].done = src[i] == m[i].to;
   }
   for (;;)
   {
      bool moved = false;
      left = 0;
      for (i = 0; i < n; i++)
      {
         bool blocked = false;
         if (m[i].done)
            continue;
         for (j = 0; j < n; j++)
            if (j != i && !m[j].done && src[j] == m[i].to)
               blocked = true;
         if (blocked)
         {
            left++;
            continue;
         }
         if (src[i] != MXW_RZ)
         {
            struct mxw_ins *o = add(k, MXW_MOV);
            o->b  = src[i];
            o->nb = 1;
            o->d  = m[i].to;
            o->nd = 1;
         }
         else
         {
            struct mxw_ins *o = add(k, MXW_MOV);
            set_b(k, o, m[i].from);
            o->d  = m[i].to;
            o->nd = 1;
         }
         m[i].done = true;
         moved     = true;
      }
      if (!left)
         break;
      if (!moved)
      {
         /* a circle: one of it is read from the scratch register */
         for (i = 0; m[i].done; i++) {}
         {
            struct mxw_ins *o = add(k, MXW_MOV);
            if (scratch >= MXW_RZ)
               mxw_fail(k->c, "out of registers", scratch);
            o->b  = m[i].to;
            o->nb = 1;
            o->d  = (uint8_t)scratch;
            o->nd = 1;
            if (scratch + 1 > k->max_reg)
               k->max_reg = scratch + 1;
         }
         for (j = 0; j < n; j++)
            if (!m[j].done && src[j] == m[i].to)
               src[j] = (uint8_t)scratch;
      }
   }
}

static void group_copies(struct back *k, const struct mxw_irins *ins)
{
   struct copy m[4];
   unsigned i;
   for (i = 0; i < ins->ns; i++)
   {
      m[i].from = ins->s[i];
      m[i].to   = (uint8_t)k->c->vals[ins->d + i].reg;
   }
   moves(k, m, ins->ns, ins->handle);
}

/* What a program leaves, from instruction i on; returns the last of them */
static int32_t out_copies(struct back *k, int32_t i)
{
   struct mxw_ctx *c = k->c;
   struct copy m[16];
   uint32_t scratch = 0;
   unsigned n       = 0;
   unsigned j;
   int32_t last     = i;
   for (; i >= 0 && c->ins[i].op == MXW_IR_OUT && n < 16; i = c->ins[i].next)
   {
      m[n].from = c->ins[i].s[0];
      m[n].to   = (uint8_t)c->ins[i].imm;
      if (m[n].to + 1u > k->max_reg)
         k->max_reg = m[n].to + 1u;
      n++;
      last = i;
   }
   for (j = 0; j < n; j++)
   {
      if (m[j].to >= scratch)
         scratch = m[j].to + 1u;
      if (is_val(m[j].from) && (uint32_t)c->vals[m[j].from.v].reg >= scratch)
         scratch = (uint32_t)c->vals[m[j].from.v].reg + 1;
   }
   moves(k, m, n, scratch);
   return last;
}

static void phi_copies(struct back *k, uint32_t block)
{
   struct mxw_ctx *c   = k->c;
   const uint32_t *out = k->bits_out + (size_t)block * k->words;
   struct copy m[64];
   bool taken[256];
   unsigned n = 0;
   uint32_t num, x;
   uint32_t to = phi_args(c, block, &num);
   int32_t i;
   if (!to)
      return;
   memset(taken, 0, sizeof(taken));
   for (x = 0; x < k->ncross; x++)
      if (get_bit(out, x))
         taken[c->vals[k->cross[x]].reg] = true;
   for (i = c->blocks[to].first; i >= 0 && c->ins[i].op == MXW_IR_PHI; i = c->ins[i].next)
   {
      if (n >= 64)
         mxw_fail(c, "too many values at once", n);
      m[n].from = c->args[c->ins[i].imm + num];
      m[n].to   = (uint8_t)c->vals[c->ins[i].d].reg;
      taken[m[n].to] = true;
      n++;
   }
   for (x = 0; x < MXW_RZ && taken[x]; x++) {}
   moves(k, m, n, x);
}

static void one(struct back *k, const struct mxw_irins *ins)
{
   const struct mxw_ctx *c = k->c;
   struct mxw_ins *o;
   uint8_t d = MXW_RZ;
   unsigned j;
   if (ins->nd && !c->vals[ins->d].pred)
      d = (uint8_t)c->vals[ins->d].reg;
   if (ins->op == MXW_IR_ADDR)
   {
      o         = add(k, MXW_IADD);
      set_a(k, o, ins->s[0], 1);
      o->b_kind = MXW_B_CB;
      o->imm    = ins->imm;
      o->aux    = MXW_CC;
      o->d      = d;
      o->nd     = 1;
      o         = add(k, MXW_IADD);
      o->b_kind = MXW_B_CB;
      o->imm    = ins->imm + 4;
      o->aux    = MXW_X;
      o->d      = (uint8_t)(d + 1);
      o->nd     = 1;
      return;
   }
   o      = add(k, ins->op);
   o->aux = ins->aux;
   o->d   = d;
   o->nd  = ins->nd;
   o->imm = ins->imm;
   switch (ins->op)
   {
      case MXW_MOV:
      case MXW_RRO:
      case MXW_F2F:
      case MXW_F2I:
      case MXW_I2F:
         set_b(k, o, ins->s[0]);
         break;
      case MXW_MUFU:
      case MXW_SHFL:
      case MXW_IPA:
         set_a(k, o, ins->s[0], 1);
         break;
      case MXW_ALD:
         break;
      case MXW_AST:
         set_b(k, o, ins->s[1]);
         o->imm = ins->imm;
         break;
      case MXW_LDC:
         set_a(k, o, ins->s[0], 1);
         o->cb = (uint8_t)ins->handle;
         break;
      case MXW_LDG:
         set_a(k, o, ins->s[0], 2);
         break;
      case MXW_ATOM:
         set_a(k, o, ins->s[0], 2);
         o->b  = reg_of(k, ins->s[1]);
         o->nb = 1;
         break;
      case MXW_TEX:
      case MXW_TLD:
      case MXW_TXQ:
         o->a      = reg_of(k, ins->s[0]);
         o->na     = ins->na;
         o->b      = reg_of(k, ins->s[1]);
         o->nb     = ins->nb;
         o->handle = ins->handle;
         o->mask   = ins->mask;
         o->nd     = 0;
         for (j = 0; j < 4; j++)
            if ((ins->mask >> j) & 1)
            {
               if (!o->nd)
                  o->d = (uint8_t)c->vals[ins->d + j].reg;
               o->nd++;
            }
         break;
      case MXW_FSETP:
      case MXW_ISETP:
         set_a(k, o, ins->s[0], 1);
         set_b(k, o, ins->s[1]);
         o->pd = (uint8_t)c->vals[ins->d].reg;
         o->nd = 0;
         break;
      case MXW_PSETP:
         o->p  = pred_of(k, ins->s[0]);
         o->p2 = pred_of(k, ins->s[1]);
         o->pd = (uint8_t)c->vals[ins->d].reg;
         o->nd = 0;
         break;
      case MXW_IR_I2B:
         o->op  = MXW_ISETP;
         o->aux = MXW_SUB(MXW_COND_NE);
         set_a(k, o, ins->s[0], 1);
         o->pd  = (uint8_t)c->vals[ins->d].reg;
         o->nd  = 0;
         break;
      case MXW_IR_B2I:
         o->op     = MXW_SEL;
         o->b_kind = MXW_B_IMM;
         o->imm    = 0xFFFFFFFFu;
         o->p      = (uint8_t)(pred_of(k, ins->s[0]) ^ 8);
         break;
      case MXW_SEL:
         set_a(k, o, ins->s[0], 1);
         set_b(k, o, ins->s[1]);
         o->p = pred_of(k, ins->s[2]);
         break;
      case MXW_XMAD:
         set_a(k, o, ins->s[0], 1);
         set_b(k, o, ins->s[1]);
         o->c = reg_of(k, ins->s[2]);
         break;
      default:
         set_a(k, o, ins->s[0], 1);
         set_b(k, o, ins->s[1]);
         break;
   }
}

/* A loop's continues come from more than its body's end: they are pushed for */
static bool loop_continues(const struct mxw_ctx *c, const struct mxw_region *r, uint32_t region)
{
   const struct mxw_block *t = &c->blocks[r->cont];
   if (!r->cont || r->cont == r->head || !t->npreds)
      return false;
   return t->npreds > 1 || c->blocks[c->edges[t->preds].block].region != region;
}

/* Goes from one block to another, under a predicate */
static void flow(struct back *k, uint32_t from, uint32_t to, uint8_t guard)
{
   struct mxw_ctx *c         = k->c;
   const struct mxw_block *f = &c->blocks[from];
   const struct mxw_block *t = &c->blocks[to];
   struct mxw_ins *o;
   uint32_t r = f->opens ? f->opens : f->region;

   if (t->term == MXW_TERM_KILL && t->first < 0)
   {
      add(k, MXW_KIL)->guard  = guard;
      add(k, MXW_EXIT)->guard = guard;
      return;
   }
   if (!t->loop || t->order > f->order)
      for (; r; r = c->regions[r].parent)
      {
         const struct mxw_region *g = &c->regions[r];
         if (g->merge == to && !region_flat(c, r))
         {
            add(k, g->kind == MXW_REGION_SELECT ? MXW_SYNC :
                  g->kind == MXW_REGION_RETURN ? MXW_RET : MXW_BRK)->guard = guard;
            return;
         }
         if (g->kind == MXW_REGION_LOOP && g->cont == to && loop_continues(c, g, r))
         {
            add(k, MXW_CONT)->guard = guard;
            return;
         }
      }
   if (guard == MXW_PT && t->order == f->order + 1 && !(t->loop && t->order <= f->order))
      return;
   o         = add(k, MXW_BRA);
   o->guard  = guard;
   /* until the blocks' places are known: the block, and whether past its pushes */
   o->target = (int32_t)to;
   o->imm    = t->loop && t->order <= f->order;
}

static void push(struct back *k, unsigned op, uint32_t to)
{
   add(k, op)->target = (int32_t)to;
}

static void switch_range(struct back *k, uint32_t b, const struct mxw_case *cases, uint32_t n)
{
   const uint8_t reg = (uint8_t)k->c->vals[k->c->blocks[b].cond.v].reg;
   struct mxw_ins *o;
   uint32_t at, half;
   if (n <= 4)
   {
      for (at = 0; at < n; at++)
      {
         o         = add(k, MXW_ISETP);
         o->aux    = MXW_SUB(MXW_COND_EQ);
         o->a      = reg;
         o->na     = 1;
         o->b_kind = cases[at].value ? MXW_B_IMM : MXW_B_REG;
         o->imm    = cases[at].value;
         o->pd     = 0;
         if (!mxw_imm_is_short(cases[at].value, false))
            mxw_fail(k->c, "a case out of range", cases[at].value);
         flow(k, b, cases[at].block, 0);
      }
      flow(k, b, k->c->blocks[b].succ[0], MXW_PT);
      /* the default goes on after the last comparison only by a branch: what
       * follows here is another part of the switch */
      if (k->out[k->nout - 1].guard != MXW_PT || k->out[k->nout - 1].op == MXW_ISETP)
      {
         o         = add(k, MXW_BRA);
         o->target = (int32_t)k->c->blocks[b].succ[0];
      }
      return;
   }
   half      = n / 2;
   o         = add(k, MXW_ISETP);
   o->aux    = MXW_SUB(MXW_COND_GE) | MXW_SIGNED;
   o->a      = reg;
   o->na     = 1;
   o->b_kind = MXW_B_IMM;
   o->imm    = cases[half].value;
   o->pd     = 0;
   o         = add(k, MXW_BRA);
   o->guard  = 0;
   o->imm    = 2;  /* an instruction, not a block */
   at        = k->nout - 1;
   switch_range(k, b, cases, half);
   k->out[at].target = (int32_t)k->nout;
   switch_range(k, b, cases + half, n - half);
}

static void block_end(struct back *k, uint32_t b)
{
   struct mxw_ctx *c   = k->c;
   struct mxw_block *x = &c->blocks[b];
   uint32_t n, j;
   if (x->opens && !region_flat(c, x->opens))
   {
      const struct mxw_region *r = &c->regions[x->opens];
      push(k, r->kind == MXW_REGION_SELECT ? MXW_SSY :
            r->kind == MXW_REGION_RETURN ? MXW_PRET : MXW_PBK, r->merge);
   }
   switch (x->term)
   {
      case MXW_TERM_JUMP:
         phi_copies(k, b);
         flow(k, b, x->succ[0], MXW_PT);
         break;
      case MXW_TERM_COND:
      {
         const uint8_t p = pred_of(k, x->cond);
         /* the side that follows needs no branch */
         if (c->blocks[x->succ[0]].order == x->order + 1)
         {
            flow(k, b, x->succ[1], (uint8_t)(p ^ 8));
            flow(k, b, x->succ[0], MXW_PT);
         }
         else
         {
            flow(k, b, x->succ[0], p);
            flow(k, b, x->succ[1], MXW_PT);
         }
         break;
      }
      case MXW_TERM_SWITCH:
      {
         struct mxw_case *s = &c->cases[x->cases];
         for (n = 1; n < x->ncases; n++)
            for (j = n; j && (int32_t)s[j].value < (int32_t)s[j - 1].value; j--)
            {
               const struct mxw_case t = s[j];
               s[j]     = s[j - 1];
               s[j - 1] = t;
            }
         switch_range(k, b, s, x->ncases);
         break;
      }
      case MXW_TERM_KILL:
         add(k, MXW_KIL);
         add(k, MXW_EXIT);
         break;
      default:
         add(k, MXW_EXIT);
         break;
   }
}

static uint32_t push_depth(const struct mxw_ctx *c, uint32_t region)
{
   uint32_t n = 0;
   for (; region; region = c->regions[region].parent)
      n += region_flat(c, region) ? 0 : c->regions[region].kind == MXW_REGION_BREAK ||
            c->regions[region].kind == MXW_REGION_RETURN ? 1 : 2;
   return n;
}

static void write_code(struct back *k)
{
   struct mxw_ctx *c = k->c;
   uint32_t n;
   int32_t i;
   for (n = 0; n < c->norder; n++)
   {
      const uint32_t b    = c->order[n];
      struct mxw_block *x = &c->blocks[b];
      const uint32_t deep = push_depth(c, x->opens ? x->opens : x->region);
      x->label = k->nout;
      if (deep > k->max_depth)
         k->max_depth = deep;
      if (x->loop)
      {
         const struct mxw_region *r = &c->regions[x->loop];
         if (!region_flat(c, x->loop))
            push(k, MXW_PBK, r->merge);
         c->blocks[b].loop_label = k->nout;
         if (loop_continues(c, r, x->loop))
            push(k, MXW_PCNT, r->cont);
      }
      for (i = x->first; i >= 0; i = c->ins[i].next)
      {
         const struct mxw_irins *ins = &c->ins[i];
         if (ins->op == MXW_IR_PHI)
            continue;
         if (ins->op == MXW_IR_GROUP)
            group_copies(k, ins);
         else if (ins->op == MXW_IR_OUT)
            i = out_copies(k, i);
         else
            one(k, ins);
      }
      block_end(k, b);
   }
   for (n = 0; n < k->nout; n++)
   {
      struct mxw_ins *o = &k->out[n];
      switch (o->op)
      {
         case MXW_BRA:
            if (o->imm != 2)
               o->target = (int32_t)(o->imm ? c->blocks[o->target].loop_label :
                     c->blocks[o->target].label);
            o->imm = 0;
            break;
         case MXW_SSY:
         case MXW_PBK:
         case MXW_PCNT:
         case MXW_PRET:
            o->target = (int32_t)c->blocks[o->target].label;
            break;
         default:
            break;
      }
   }
}

/* ---- the module ---- */

static void w32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

/* The shader program header: NVIDIA's open-gpu-doc, "Shader Program Header" */
static void program_header(const struct back *k, uint8_t *h, uint32_t stack)
{
   const struct mxw_ctx *c = k->c;
   uint32_t i;
   memset(h, 0, 80);
   w32(h, (c->fragment ? 2u : 1u) | 3u << 5 | (c->fragment ? 5u : 1u) << 10 |
         (c->fragment ? 1u << 14 : 0) | (c->kills ? 1u << 15 : 0) |
         (c->stores ? 1u << 16 : 0) | 3u << 17 | (c->loads || c->stores ? 1u << 26 : 0));
   w32(h + 12, stack);
   w32(h + 16, 0xFFu << 12);
   if (c->fragment)
   {
      /* the position's w is always there to divide by */
      w32(h + 20, c->imap_ab | 1u << 31);
      for (i = 0; i < 32; i++)
         h[24 + i] = c->imap[i];
      w32(h + 72, (c->colors & 1 ? 0xFu : 0) | (c->colors & 2 ? 0xF0u : 0));
      w32(h + 76, c->depth_out ? 2 : 0);
      return;
   }
   w32(h + 20, c->imap_ab);
   for (i = 0; i < 16; i++)
      h[24 + i] = c->imap[i];
   h[42] = (uint8_t)c->imap_c;
   h[43] = (uint8_t)(c->imap_c >> 8);
   w32(h + 50, c->omap_ab);
   for (i = 0; i < 16; i++)
      h[54 + i] = c->omap[i];
   h[72] = (uint8_t)c->omap_c;
   h[73] = (uint8_t)(c->omap_c >> 8);
}

/* deko3d's module: a control section, then the code with its header before
 * it, both to 256 bytes (deko3d's source/dksh.h) */
static void module(struct back *k, struct mxw_module *out)
{
   struct mxw_ctx *c    = k->c;
   const uint32_t code  = (0x80 + mxw_code_size(k->nout) + 0xFF) & ~0xFFu;
   const uint32_t gprs  = k->max_reg < 4 ? 4 : k->max_reg;
   const uint32_t stack = k->max_depth > STACK_ON_CHIP ? STACK_MEMORY : 0;
   uint8_t *p           = (uint8_t*)mxw_alloc(c, 0x100 + code);
   w32(p + 0, 0x48534B44u);
   w32(p + 4, 24);
   w32(p + 8, 0x100);
   w32(p + 12, code);
   w32(p + 16, 24);
   w32(p + 20, 1);
   /* the program */
   w32(p + 24, c->fragment ? 1 : 0);
   w32(p + 28, 0x30);
   w32(p + 32, gprs);
   w32(p + 44, stack);
   if (c->fragment)
   {
      p[49] = c->early_z;
      w32(p + 68, 0x087F6080u);
      w32(p + 72, c->depth_out ? 0x11 : 0);
   }
   program_header(k, p + 0x130, stack);
   mxw_schedule(k->out, k->nout);
   if (!mxw_encode(k->out, k->nout, p + 0x180))
      mxw_fail(c, "an instruction out of range", 0);
   out->data     = p;
   out->size     = 0x100 + code;
   out->num_ins  = k->nout;
   out->num_gprs = gprs;
}

void mxw_back(struct mxw_ctx *c, struct mxw_module *out)
{
   struct back *k = (struct back*)mxw_alloc(c, sizeof(*k));
   k->c = c;
   dead_code(c);
   straighten(c);
   legalize(c);
   predicates(c);
   dead_code(c);
   split_edges(c);
   order_blocks(c);
   liveness(k);
   registers(k);
   write_code(k);
   module(k, out);
}

enum mxw_status mxw_compile(const uint32_t *words, size_t n, void *work, size_t len,
      struct mxw_module *out, char *err, size_t err_cap)
{
   struct mxw_ctx *c = (struct mxw_ctx*)work;
   if (len < sizeof(*c) + 64)
      return MXW_NO_ROOM;
   memset(c, 0, sizeof(*c));
   c->mem      = (uint8_t*)work;
   c->mem_len  = len;
   c->mem_used = (sizeof(*c) + 15) & ~(size_t)15;
   c->words    = words;
   c->nwords   = (uint32_t)n;
   c->err      = err;
   c->err_cap  = err_cap;
   if (err_cap)
      err[0] = '\0';
   if (setjmp(c->fail))
      return c->status;
   /* number 0 of each is none */
   mxw_new_ins(c, MXW_IR_DEAD);
   mxw_new_vals(c, 1, false, 0);
   mxw_new_block(c);
   c->edges   = (struct mxw_edge*)mxw_grow(c, NULL, 0, &c->cap_edges, sizeof(*c->edges));
   c->nedges  = 1;
   c->regions = (struct mxw_region*)mxw_grow(c, NULL, 0, &c->cap_regions, sizeof(*c->regions));
   c->nregions = 1;
   mxw_front(c);
   mxw_back(c, out);
   return MXW_OK;
}
