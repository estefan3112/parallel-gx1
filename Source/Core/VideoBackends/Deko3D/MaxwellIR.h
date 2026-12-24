/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the two halves of the Maxwell compiler share: the front turns SPIR-V
 * into scalar SSA (MaxwellFront.c), the back into registers and code
 * (MaxwellBack.c). Everything is in one work block, by index. */

#ifndef VIDEOBACKENDS_DEKO3D_MAXWELLIR_H
#define VIDEOBACKENDS_DEKO3D_MAXWELLIR_H

#include <setjmp.h>

#include "VideoBackends/Deko3D/MaxwellCompiler.h"
#include "VideoBackends/Deko3D/MaxwellEncode.h"

RETRO_BEGIN_DECLS

/* An operand: a value, or what needs no instruction to have */
enum mxw_ref_kind
{
   MXW_REF_NONE = 0,
   MXW_REF_VAL,   /* v: a value */
   MXW_REF_IMM,   /* v: 32 bits */
   MXW_REF_CB,    /* c[cb][v] */
   MXW_REF_BOOL   /* v: 0 or 1 */
};

/* mod: on a float operand, or MXW_MOD_NOT on a predicate */
#define MXW_MOD_NEG 1u
#define MXW_MOD_ABS 2u
#define MXW_MOD_NOT 4u

struct mxw_ref
{
   uint32_t v;
   uint16_t cb;
   uint8_t  kind;
   uint8_t  mod;
};

/* Beyond enum mxw_op */
enum mxw_ir_op
{
   MXW_IR_PHI = MXW_OP_COUNT, /* d = args[imm + the predecessor's number] */
   MXW_IR_GROUP,              /* d.. = s[0..3], in registers one after the other */
   MXW_IR_OUT,                /* register imm = s[0], as the program ends */
   MXW_IR_B2I,                /* d = s[0] ? -1 : 0 */
   MXW_IR_I2B,                /* predicate d = s[0] != 0 */
   MXW_IR_ADDR,               /* d, d + 1 = storage buffer imm's address + s[0] */
   MXW_IR_DEAD
};

struct mxw_irins
{
   struct mxw_ref s[4];
   uint32_t imm;
   uint32_t aux;
   uint32_t d;        /* the first value written, 0 for none */
   uint32_t block;
   int32_t  prev;     /* in its block */
   int32_t  next;
   uint32_t pos;      /* its place in the program's order, for liveness */
   uint16_t handle;
   uint8_t  op;
   uint8_t  nd;
   uint8_t  mask;     /* textures: which of d.. are written */
   uint8_t  ns;
   uint8_t  na;       /* registers from s[0] and s[1] on */
   uint8_t  nb;
};

struct mxw_val
{
   int32_t  lo;       /* its range as a signed integer */
   int32_t  hi;
   uint32_t ins;      /* what writes it */
   uint32_t uses;
   int32_t  last;     /* the position of its last use in the block at hand */
   int32_t  cross;    /* its number among the values live between blocks, -1 */
   int16_t  reg;
   int16_t  hint;     /* a register it would like, -1 */
   uint32_t group;    /* the group it goes into, with its place in it */
   uint8_t  group_pos;
   bool     pred;
};

/* How a block ends */
enum mxw_term
{
   MXW_TERM_NONE = 0,
   MXW_TERM_JUMP,     /* succ[0] */
   MXW_TERM_COND,     /* cond ? succ[0] : succ[1] */
   MXW_TERM_SWITCH,   /* cond's value among the cases; succ[0] the default */
   MXW_TERM_KILL,
   MXW_TERM_END       /* the program's end */
};

/* What a branch to a block means: the constructs of structured control flow */
enum mxw_region_kind
{
   MXW_REGION_TOP = 0,
   MXW_REGION_SELECT,  /* SSY, left by SYNC */
   MXW_REGION_BREAK,   /* PBK, left by BRK: a switch */
   MXW_REGION_RETURN,  /* PRET, left by RET: a function with more than one way out */
   MXW_REGION_LOOP     /* PBK, and PCNT where it is continued from more than one place */
};

struct mxw_region
{
   uint32_t parent;
   uint32_t merge;     /* the block it is left to */
   uint32_t cont;      /* a loop's continue target */
   uint32_t head;
   uint8_t  kind;
   bool     flat;      /* nothing is pushed for it */
};

struct mxw_edge
{
   uint32_t block;
   uint32_t next;
};

struct mxw_case
{
   uint32_t value;
   uint32_t block;
};

struct mxw_block
{
   struct mxw_ref cond;
   int32_t  first;
   int32_t  last;
   uint32_t preds;      /* edges, in the order they were made */
   uint32_t preds_last;
   uint32_t npreds;
   uint32_t succ[2];
   uint32_t cases;      /* a switch's */
   uint32_t ncases;
   uint32_t region;     /* the one it is in, 0 the program */
   uint32_t opens;      /* a region its end opens, or whose loop it heads: 0 for none */
   uint32_t idom;
   uint32_t depth;      /* in the dominator tree */
   uint32_t order;
   uint32_t loop;       /* as a header: the loop's region */
   uint32_t label;      /* the instruction it starts at */
   uint32_t loop_label; /* a loop header's, past what is pushed once */
   uint32_t from;       /* for a block made on an edge: 1 */
   uint8_t  term;
   bool     visited;
   bool     sealed;
};

/* A program being compiled */
struct mxw_ctx
{
   jmp_buf   fail;
   enum mxw_status status;
   char     *err;
   size_t    err_cap;

   uint8_t  *mem;
   size_t    mem_used;
   size_t    mem_len;

   const uint32_t *words;
   uint32_t  nwords;

   struct mxw_irins *ins;
   uint32_t  nins, cap_ins;
   struct mxw_val *vals;
   uint32_t  nvals, cap_vals;
   struct mxw_block *blocks;
   uint32_t  nblocks, cap_blocks;
   struct mxw_region *regions;
   uint32_t  nregions, cap_regions;
   struct mxw_edge *edges;
   uint32_t  nedges, cap_edges;
   struct mxw_case *cases;
   uint32_t  ncases, cap_cases;
   struct mxw_ref *args;      /* the phis' */
   uint32_t  nargs, cap_args;
   uint32_t *order;           /* the blocks as they are laid out */
   uint32_t  norder, cap_order;

   /* the program's facts, for its header */
   uint32_t  imap_ab;         /* system values read and written */
   uint32_t  imap_c;
   uint32_t  omap_ab;
   uint32_t  omap_c;
   uint8_t   imap[32];        /* varyings: 2 bits a component in a fragment stage, else 1 */
   uint8_t   omap[16];
   uint32_t  colors;          /* colour outputs written */
   bool      fragment;
   bool      depth_out;
   bool      early_z;
   bool      kills;
   bool      stores;
   bool      loads;
};

void  mxw_fail(struct mxw_ctx *c, const char *msg, uint32_t what);
/* zeroed */
void *mxw_alloc(struct mxw_ctx *c, size_t size);
/* a table made room for one more in: copied to twice the size where it is full */
void *mxw_grow(struct mxw_ctx *c, void *table, uint32_t n, uint32_t *cap, size_t size);

uint32_t mxw_new_block(struct mxw_ctx *c);
uint32_t mxw_new_ins(struct mxw_ctx *c, unsigned op);
uint32_t mxw_new_vals(struct mxw_ctx *c, unsigned n, bool pred, uint32_t ins);
void mxw_link_last(struct mxw_ctx *c, uint32_t block, uint32_t ins);
void mxw_link_before(struct mxw_ctx *c, uint32_t at, uint32_t ins);
void mxw_link_after(struct mxw_ctx *c, uint32_t at, uint32_t ins);
void mxw_link_first(struct mxw_ctx *c, uint32_t block, uint32_t ins);
void mxw_unlink(struct mxw_ctx *c, uint32_t ins);
void mxw_add_edge(struct mxw_ctx *c, uint32_t from, uint32_t to);

/* SPIR-V to c's blocks */
void mxw_front(struct mxw_ctx *c);
/* c's blocks to a module at out (room bytes) */
void mxw_back(struct mxw_ctx *c, struct mxw_module *out);

RETRO_END_DECLS

#endif
