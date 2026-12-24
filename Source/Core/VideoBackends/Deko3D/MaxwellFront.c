/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SPIR-V to scalar SSA. Functions are taken in where they are called,
 * variables become values as they are stored and read (a phi where paths
 * meet), uniforms are read where they are used, and what is constant is
 * worked out here. */

#include "VideoBackends/Deko3D/MaxwellIR.h"

#include <math.h>
#include <string.h>

/* SPIR-V, by the numbers of its specification */
enum
{
   OP_EXT_INST_IMPORT = 11, OP_EXT_INST = 12, OP_ENTRY_POINT = 15, OP_EXECUTION_MODE = 16,
   OP_TYPE_VOID = 19, OP_TYPE_BOOL, OP_TYPE_INT, OP_TYPE_FLOAT, OP_TYPE_VECTOR,
   OP_TYPE_MATRIX, OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE, OP_TYPE_ARRAY,
   OP_TYPE_RUNTIME_ARRAY, OP_TYPE_STRUCT, OP_TYPE_POINTER = 32, OP_TYPE_FUNCTION = 33,
   OP_CONSTANT_TRUE = 41, OP_CONSTANT_FALSE, OP_CONSTANT, OP_CONSTANT_COMPOSITE,
   OP_CONSTANT_NULL = 46, OP_UNDEF = 1, OP_FUNCTION = 54, OP_FUNCTION_PARAMETER,
   OP_FUNCTION_END, OP_FUNCTION_CALL, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62,
   OP_COPY_MEMORY = 63, OP_ACCESS_CHAIN = 65, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72,
   OP_VECTOR_EXTRACT_DYNAMIC = 77, OP_VECTOR_SHUFFLE = 79, OP_COMPOSITE_CONSTRUCT = 80,
   OP_COMPOSITE_EXTRACT = 81, OP_COMPOSITE_INSERT = 82, OP_COPY_OBJECT = 83, OP_TRANSPOSE = 84,
   OP_SAMPLE_IMPLICIT = 87, OP_SAMPLE_EXPLICIT = 88, OP_IMAGE_FETCH = 95, OP_IMAGE = 100,
   OP_QUERY_SIZE_LOD = 103, OP_QUERY_SIZE = 104, OP_QUERY_LEVELS = 106,
   OP_CONVERT_F_TO_U = 109, OP_CONVERT_F_TO_S, OP_CONVERT_S_TO_F, OP_CONVERT_U_TO_F,
   OP_BITCAST = 124, OP_S_NEGATE = 126, OP_F_NEGATE, OP_I_ADD, OP_F_ADD, OP_I_SUB, OP_F_SUB,
   OP_I_MUL, OP_F_MUL, OP_U_DIV, OP_S_DIV, OP_F_DIV, OP_U_MOD, OP_S_REM, OP_S_MOD, OP_F_REM,
   OP_F_MOD, OP_VECTOR_TIMES_SCALAR, OP_MATRIX_TIMES_SCALAR, OP_VECTOR_TIMES_MATRIX,
   OP_MATRIX_TIMES_VECTOR, OP_MATRIX_TIMES_MATRIX, OP_DOT = 148, OP_ANY = 154, OP_ALL = 155,
   OP_IS_NAN = 156, OP_LOGICAL_EQUAL = 164, OP_LOGICAL_NOT_EQUAL, OP_LOGICAL_OR,
   OP_LOGICAL_AND, OP_LOGICAL_NOT, OP_SELECT, OP_I_EQUAL, OP_I_NOT_EQUAL, OP_U_GREATER,
   OP_S_GREATER, OP_U_GREATER_EQUAL, OP_S_GREATER_EQUAL, OP_U_LESS, OP_S_LESS,
   OP_U_LESS_EQUAL, OP_S_LESS_EQUAL, OP_F_ORD_EQUAL, OP_F_UNORD_GREATER_EQUAL = 191,
   OP_SHIFT_RIGHT_LOGICAL = 194, OP_SHIFT_RIGHT_ARITHMETIC, OP_SHIFT_LEFT_LOGICAL,
   OP_BITWISE_OR, OP_BITWISE_XOR, OP_BITWISE_AND, OP_NOT, OP_BIT_FIELD_INSERT,
   OP_BIT_FIELD_S_EXTRACT, OP_BIT_FIELD_U_EXTRACT, OP_DPDX = 207, OP_DPDY = 208,
   OP_DPDX_FINE = 210, OP_DPDY_FINE = 211, OP_DPDX_COARSE = 213, OP_DPDY_COARSE = 214,
   OP_ATOMIC_EXCHANGE = 229, OP_ATOMIC_I_ADD = 234, OP_ATOMIC_S_MIN = 236, OP_ATOMIC_U_MIN,
   OP_ATOMIC_S_MAX, OP_ATOMIC_U_MAX, OP_ATOMIC_AND, OP_ATOMIC_OR, OP_ATOMIC_XOR, OP_PHI = 245,
   OP_LOOP_MERGE = 246, OP_SELECTION_MERGE = 247, OP_LABEL = 248, OP_BRANCH = 249,
   OP_BRANCH_CONDITIONAL = 250, OP_SWITCH = 251, OP_KILL = 252, OP_RETURN = 253,
   OP_RETURN_VALUE = 254, OP_UNREACHABLE = 255
};

/* GLSL.std.450 */
enum
{
   EXT_ROUND = 1, EXT_ROUND_EVEN, EXT_TRUNC, EXT_F_ABS, EXT_S_ABS, EXT_F_SIGN, EXT_S_SIGN,
   EXT_FLOOR, EXT_CEIL, EXT_FRACT, EXT_POW = 26, EXT_EXP = 27, EXT_LOG = 28, EXT_EXP2 = 29,
   EXT_LOG2 = 30, EXT_SQRT = 31, EXT_INVERSE_SQRT = 32, EXT_F_MIN = 37, EXT_U_MIN, EXT_S_MIN,
   EXT_F_MAX, EXT_U_MAX, EXT_S_MAX, EXT_F_CLAMP, EXT_U_CLAMP, EXT_S_CLAMP, EXT_F_MIX = 46,
   EXT_STEP = 48, EXT_SMOOTH_STEP = 49, EXT_LENGTH = 66, EXT_DISTANCE = 67, EXT_CROSS = 68,
   EXT_NORMALIZE = 69
};

enum
{
   DEC_COL_MAJOR = 5, DEC_ARRAY_STRIDE = 6, DEC_MATRIX_STRIDE = 7, DEC_BUILTIN = 11,
   DEC_NO_PERSPECTIVE = 13, DEC_FLAT = 14, DEC_CENTROID = 16, DEC_SAMPLE = 17,
   DEC_LOCATION = 30, DEC_COMPONENT = 31, DEC_INDEX = 32, DEC_BINDING = 33, DEC_SET = 34,
   DEC_OFFSET = 35
};

enum
{
   BI_POSITION = 0, BI_POINT_SIZE = 1, BI_CLIP_DISTANCE = 3, BI_CULL_DISTANCE = 4,
   BI_LAYER = 9, BI_FRAG_COORD = 15, BI_FRAG_DEPTH = 22, BI_VERTEX_INDEX = 42,
   BI_INSTANCE_INDEX = 43, BI_NONE = 0xFFFF
};

enum
{
   SC_UNIFORM_CONSTANT = 0, SC_INPUT = 1, SC_UNIFORM = 2, SC_OUTPUT = 3, SC_PRIVATE = 6,
   SC_FUNCTION = 7, SC_STORAGE_BUFFER = 12
};

/* The attribute space */
#define ATTR_LAYER      0x064u
#define ATTR_POINT_SIZE 0x06Cu
#define ATTR_POSITION   0x070u
#define ATTR_GENERIC    0x080u
#define ATTR_CLIP       0x2C0u
#define ATTR_INSTANCE   0x2F8u
#define ATTR_VERTEX     0x2FCu

/* deko3d's constant buffer 0: a stage's texture handles, and its storage
 * buffers' addresses past them; its uniform buffers are from 2 on */
#define DRIVER_VERTEX   0x010u
#define DRIVER_FRAGMENT 0x690u
#define CB_UNIFORM      2u

#define QUAD_DX 0x99u  /* - + - +: the other pixel less this, whichever is this */
#define QUAD_DY 0xA5u

#define DYN_MAX 64u    /* elements of an array a variable index picks from */

enum type_kind
{
   T_NONE = 0, T_VOID, T_BOOL, T_INT, T_UINT, T_FLOAT, T_VECTOR, T_MATRIX, T_ARRAY, T_RUNTIME,
   T_STRUCT, T_IMAGE, T_POINTER, T_FUNCTION
};

struct member
{
   uint32_t type;
   uint32_t offset;
   uint32_t mat_stride;
   uint32_t slot;       /* its first scalar in the struct */
   uint32_t location;
   uint16_t builtin;
   bool     flat;
   bool     centroid;
   bool     linear;
};

enum id_kind
{
   ID_NONE = 0, ID_TYPE, ID_REFS, ID_POINTER, ID_FUNCTION, ID_TEXTURE
};

struct id
{
   uint32_t type;       /* a value's */
   uint32_t first;      /* refs, a pointer, a function's first word, a type's members */
   uint32_t n;          /* refs, members, elements */
   uint32_t elem;       /* a type's element type or pointee */
   uint32_t slots;      /* a type's scalars */
   uint32_t stride;     /* decorations from here */
   uint32_t location;
   uint32_t binding;
   uint32_t set;
   uint32_t index;      /* a colour output's; a texture's, + 1, where it is chosen as it runs */
   uint32_t component;
   uint32_t block;      /* a label's, in the function at hand */
   uint32_t end;        /* the block a label's own ends as */
   uint32_t loop;       /* a label's OpLoopMerge, its word */
   uint16_t builtin;
   uint8_t  kind;
   uint8_t  tkind;
   bool     flat;
   bool     centroid;
   bool     linear;
   bool     buffer;     /* an image: a texel buffer */
   bool     arrayed;
   bool     is_bool;
};

struct pointer
{
   struct mxw_ref dyn;  /* an index known at run time, NONE without */
   uint32_t storage;
   uint32_t type;       /* what it points to */
   uint32_t var;
   uint32_t off;        /* scalars, or bytes in a buffer */
   uint32_t dyn_stride; /* scalars an element takes; bytes are in dyn itself */
   uint32_t dyn_count;
   uint32_t mat_stride;
};

struct def
{
   struct mxw_ref ref;
   uint32_t slot;       /* + 1; 0 for a free entry */
   uint32_t block;
};

struct pending_phi
{
   uint32_t block;
   uint32_t slot;
   uint32_t phi;
   uint32_t value;      /* what stands for it: a predicate's own, else the phi's */
};

struct front
{
   struct mxw_ctx *c;
   struct id *ids;
   uint32_t nids;
   struct member *members;
   uint32_t nmembers, cap_members;
   struct mxw_ref *refs;
   uint32_t nrefs, cap_refs;
   struct pointer *ptrs;
   uint32_t nptrs, cap_ptrs;
   struct def *defs;       /* a hash table: a variable's value at a block's end */
   uint32_t ndefs, cap_defs;
   uint32_t *cse;          /* a hash table of instructions */
   uint32_t cap_cse;
   struct pending_phi *pending;
   uint32_t npending, cap_pending;
   struct mxw_ref *fwd;    /* a value another stands for, by value */
   uint32_t cap_fwd;
   uint8_t *slot_bool;
   uint32_t nslots, cap_slots;
   uint32_t ext;           /* GLSL.std.450's id */
   uint32_t entry_fn;
   uint32_t entry_words;   /* the entry point's word */
   uint32_t entry;         /* the first block */
   uint32_t cur;           /* the block being written, 0 where nothing gets */
   uint32_t cur_label;
   uint32_t depth;         /* of calls */
};

static void func_body(struct front *f, uint32_t fn, uint32_t ret_block, uint32_t ret_first,
      uint32_t ret_slots);

static struct mxw_ref ref_none(void)
{
   struct mxw_ref r;
   r.v = 0; r.cb = 0; r.kind = MXW_REF_NONE; r.mod = 0;
   return r;
}

static struct mxw_ref imm_u(uint32_t v)
{
   struct mxw_ref r;
   r.v = v; r.cb = 0; r.kind = MXW_REF_IMM; r.mod = 0;
   return r;
}

static uint32_t f2w(float v)
{
   uint32_t w;
   memcpy(&w, &v, 4);
   return w;
}

static float w2f(uint32_t w)
{
   float v;
   memcpy(&v, &w, 4);
   return v;
}

static struct mxw_ref imm_f(float v)
{
   return imm_u(f2w(v));
}

static struct mxw_ref ref_bool(bool v)
{
   struct mxw_ref r;
   r.v = v ? 1 : 0; r.cb = 0; r.kind = MXW_REF_BOOL; r.mod = 0;
   return r;
}

static struct mxw_ref ref_val(uint32_t v)
{
   struct mxw_ref r;
   r.v = v; r.cb = 0; r.kind = MXW_REF_VAL; r.mod = 0;
   return r;
}

static struct mxw_ref ref_cb(uint32_t cb, uint32_t off)
{
   struct mxw_ref r;
   r.v = off; r.cb = (uint16_t)cb; r.kind = MXW_REF_CB; r.mod = 0;
   return r;
}

static bool ref_same(struct mxw_ref a, struct mxw_ref b)
{
   return a.v == b.v && a.cb == b.cb && a.kind == b.kind && a.mod == b.mod;
}

static bool is_imm(struct mxw_ref a)
{
   return a.kind == MXW_REF_IMM;
}

static bool is_imm_v(struct mxw_ref a, uint32_t v)
{
   return a.kind == MXW_REF_IMM && a.v == v;
}

/* What stands for a value now */
static struct mxw_ref resolve(const struct front *f, struct mxw_ref r)
{
   while (r.kind == MXW_REF_VAL && r.v < f->cap_fwd && f->fwd[r.v].kind != MXW_REF_NONE)
   {
      const uint8_t mod = r.mod;
      r = f->fwd[r.v];
      if (r.kind == MXW_REF_BOOL)
      {
         if (mod & MXW_MOD_NOT)
            r.v ^= 1;
      }
      else
         r.mod ^= mod;  /* only MXW_MOD_NOT: variables hold no others */
   }
   return r;
}

static void forward(struct front *f, uint32_t val, struct mxw_ref to)
{
   while (val >= f->cap_fwd)
   {
      const uint32_t had = f->cap_fwd;
      f->fwd = (struct mxw_ref*)mxw_grow(f->c, f->fwd, had, &f->cap_fwd, sizeof(*f->fwd));
   }
   f->fwd[val] = to;
}

static uint32_t push_refs(struct front *f, uint32_t n)
{
   const uint32_t first = f->nrefs;
   while (f->nrefs + n > f->cap_refs)
      f->refs = (struct mxw_ref*)mxw_grow(f->c, f->refs, f->cap_refs, &f->cap_refs,
            sizeof(*f->refs));
   f->nrefs += n;
   return first;
}

static struct mxw_ref get(const struct front *f, uint32_t id, uint32_t comp)
{
   const struct id *d = &f->ids[id];
   if (d->kind != ID_REFS || comp >= d->n)
      mxw_fail(f->c, "a value that is none", id);
   return resolve(f, f->refs[d->first + comp]);
}

/* ---- instructions ---- */

static bool dominates(const struct mxw_ctx *c, uint32_t a, uint32_t b)
{
   while (c->blocks[b].depth > c->blocks[a].depth)
      b = c->blocks[b].idom;
   return a == b;
}

static uint32_t hash_ins(const struct mxw_irins *i)
{
   uint32_t h = i->op * 0x9E3779B1u ^ i->aux * 0x85EBCA77u ^ i->imm * 0xC2B2AE3Du ^ i->handle;
   unsigned n;
   for (n = 0; n < 4; n++)
   {
      h ^= i->s[n].v + ((uint32_t)i->s[n].kind << 24) + ((uint32_t)i->s[n].cb << 16) +
            ((uint32_t)i->s[n].mod << 12);
      h *= 0x01000193u;
      h ^= h >> 15;
   }
   return h;
}

static bool same_ins(const struct mxw_irins *a, const struct mxw_irins *b)
{
   return a->op == b->op && a->aux == b->aux && a->imm == b->imm && a->handle == b->handle &&
         a->nd == b->nd && ref_same(a->s[0], b->s[0]) && ref_same(a->s[1], b->s[1]) &&
         ref_same(a->s[2], b->s[2]) && ref_same(a->s[3], b->s[3]);
}

static void cse_insert(struct front *f, uint32_t ins)
{
   uint32_t at = hash_ins(&f->c->ins[ins]) & (f->cap_cse - 1);
   unsigned tries;
   for (tries = 0; tries < 8; tries++)
   {
      if (!f->cse[at])
         break;
      at = (at + 1) & (f->cap_cse - 1);
   }
   f->cse[at] = ins;
}

static uint32_t cse_find(const struct front *f, const struct mxw_irins *want, uint32_t block)
{
   uint32_t at = hash_ins(want) & (f->cap_cse - 1);
   unsigned tries;
   for (tries = 0; tries < 9; tries++)
   {
      const uint32_t i = f->cse[at];
      if (i && same_ins(&f->c->ins[i], want) && f->c->ins[i].op != MXW_IR_DEAD &&
            dominates(f->c, f->c->ins[i].block, block))
         return i;
      at = (at + 1) & (f->cap_cse - 1);
   }
   return 0;
}

/* An instruction with n results at the end of the block being written: the
 * first result, that of the same one made before where it is pure */
static uint32_t emit(struct front *f, struct mxw_irins *tmpl, unsigned n, bool pred, bool pure)
{
   struct mxw_ctx *c = f->c;
   uint32_t i;
   tmpl->nd = (uint8_t)n;
   if (pure)
   {
      i = cse_find(f, tmpl, f->cur);
      if (i)
         return c->ins[i].d;
   }
   i = mxw_new_ins(c, tmpl->op);
   tmpl->prev = c->ins[i].prev;
   tmpl->next = c->ins[i].next;
   tmpl->d    = n ? mxw_new_vals(c, n, pred, i) : 0;
   c->ins[i]  = *tmpl;
   mxw_link_last(c, f->cur, i);
   if (pure)
      cse_insert(f, i);
   return tmpl->d;
}

static void tmpl_init(struct mxw_irins *t, unsigned op, struct mxw_ref a, struct mxw_ref b)
{
   memset(t, 0, sizeof(*t));
   t->op   = (uint8_t)op;
   t->s[0] = a;
   t->s[1] = b;
   t->ns   = b.kind != MXW_REF_NONE ? 2 : a.kind != MXW_REF_NONE ? 1 : 0;
   t->na   = 1;
   t->nb   = 1;
}

/* The common shapes: d = a op b */
static struct mxw_ref op2(struct front *f, unsigned op, uint32_t aux, struct mxw_ref a,
      struct mxw_ref b)
{
   struct mxw_irins t;
   tmpl_init(&t, op, a, b);
   t.aux = aux;
   return ref_val(emit(f, &t, 1, false, true));
}

static struct mxw_ref op1(struct front *f, unsigned op, uint32_t aux, struct mxw_ref a)
{
   return op2(f, op, aux, a, ref_none());
}

static struct mxw_ref op3(struct front *f, unsigned op, uint32_t aux, struct mxw_ref a,
      struct mxw_ref b, struct mxw_ref d)
{
   struct mxw_irins t;
   tmpl_init(&t, op, a, b);
   t.aux  = aux;
   t.s[2] = d;
   t.ns   = 3;
   return ref_val(emit(f, &t, 1, false, true));
}

static struct mxw_ref op_pred(struct front *f, unsigned op, uint32_t aux, struct mxw_ref a,
      struct mxw_ref b)
{
   struct mxw_irins t;
   tmpl_init(&t, op, a, b);
   t.aux = aux;
   return ref_val(emit(f, &t, 1, true, true));
}

/* ---- integers ---- */

static void range_of(const struct front *f, struct mxw_ref a, int64_t *lo, int64_t *hi)
{
   *lo = -(int64_t)0x7FFFFFFF - 1;
   *hi = 0x7FFFFFFF;
   if (a.kind == MXW_REF_IMM)
      *lo = *hi = (int32_t)a.v;
   else if (a.kind == MXW_REF_VAL)
   {
      *lo = f->c->vals[a.v].lo;
      *hi = f->c->vals[a.v].hi;
   }
}

static struct mxw_ref with_range(struct front *f, struct mxw_ref a, int64_t lo, int64_t hi)
{
   if (a.kind == MXW_REF_VAL && lo >= -(int64_t)0x7FFFFFFF - 1 && hi <= 0x7FFFFFFF)
   {
      struct mxw_val *v = &f->c->vals[a.v];
      if (lo > v->lo)
         v->lo = (int32_t)lo;
      if (hi < v->hi)
         v->hi = (int32_t)hi;
   }
   return a;
}

static struct mxw_ref i_and(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   int64_t lo, hi;
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_u(a.v & b.v);
   if (is_imm(b))
   {
      if (b.v == 0)
         return b;
      if (b.v == 0xFFFFFFFFu)
         return a;
      range_of(f, a, &lo, &hi);
      /* nothing above the mask's low ones */
      if ((b.v & (b.v + 1)) == 0 && lo >= 0 && hi <= (int64_t)b.v)
         return a;
   }
   if (ref_same(a, b))
      return a;
   a = op2(f, MXW_LOP, MXW_SUB(MXW_LOP_AND), a, b);
   if (is_imm(b) && (int32_t)b.v >= 0)
      with_range(f, a, 0, (int64_t)b.v);
   return a;
}

static struct mxw_ref i_or(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_u(a.v | b.v);
   if (is_imm_v(b, 0) || ref_same(a, b))
      return a;
   if (is_imm_v(b, 0xFFFFFFFFu))
      return b;
   return op2(f, MXW_LOP, MXW_SUB(MXW_LOP_OR), a, b);
}

static struct mxw_ref i_xor(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_u(a.v ^ b.v);
   if (is_imm_v(b, 0))
      return a;
   return op2(f, MXW_LOP, MXW_SUB(MXW_LOP_XOR), a, b);
}

/* A float operand's sign and magnitude made part of its bits */
static struct mxw_ref strip(struct front *f, struct mxw_ref a)
{
   const uint8_t mod = a.mod & (MXW_MOD_NEG | MXW_MOD_ABS);
   if (!mod)
      return a;
   a.mod = 0;
   if (mod & MXW_MOD_ABS)
      a = mod & MXW_MOD_NEG ? i_or(f, a, imm_u(0x80000000u)) : i_and(f, a, imm_u(0x7FFFFFFFu));
   else
      a = i_xor(f, a, imm_u(0x80000000u));
   return a;
}

static struct mxw_ref i_shl(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   int64_t lo, hi;
   if (is_imm(b))
   {
      const uint32_t n = b.v;
      if (n == 0)
         return a;
      if (n > 31)
         return imm_u(0);
      if (is_imm(a))
         return imm_u(a.v << n);
      range_of(f, a, &lo, &hi);
      a = op2(f, MXW_SHL, 0, a, b);
      return with_range(f, a, lo * ((int64_t)1 << n), hi * ((int64_t)1 << n));
   }
   if (is_imm_v(a, 0))
      return a;
   return op2(f, MXW_SHL, 0, a, b);
}

static struct mxw_ref i_shr(struct front *f, struct mxw_ref a, struct mxw_ref b, bool sgn)
{
   int64_t lo, hi;
   if (is_imm_v(b, 0) || is_imm_v(a, 0))
      return a;
   if (is_imm(b))
   {
      const uint32_t n = b.v;
      if (n > 31 && !sgn)
         return imm_u(0);
      if (is_imm(a))
      {
         const uint32_t m = n > 31 ? 31 : n;
         const uint32_t u = a.v >> m;
         return imm_u(sgn && (a.v >> 31) && m ? u | ~(0xFFFFFFFFu >> m) : u);
      }
      if (n < 32)
      {
         range_of(f, a, &lo, &hi);
         if (lo >= 0)
            sgn = false;
         a = op2(f, MXW_SHR, sgn ? MXW_SIGNED : 0, a, b);
         if (sgn)
            return with_range(f, a, -((-lo + ((int64_t)1 << n) - 1) >> n), hi >> n);
         if (lo >= 0)
            return with_range(f, a, lo >> n, hi >> n);
         return with_range(f, a, 0, (int64_t)(0xFFFFFFFFu >> n));
      }
   }
   return op2(f, MXW_SHR, sgn ? MXW_SIGNED : 0, a, b);
}

static struct mxw_ref i_add(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   int64_t alo, ahi, blo, bhi;
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_u(a.v + b.v);
   if (is_imm_v(b, 0))
      return a;
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   a = op2(f, MXW_IADD, 0, a, b);
   return with_range(f, a, alo + blo, ahi + bhi);
}

static struct mxw_ref i_sub(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   int64_t alo, ahi, blo, bhi;
   struct mxw_ref r;
   if (is_imm(b))
      return i_add(f, a, imm_u(0u - b.v));
   if (ref_same(a, b))
      return imm_u(0);
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   if (is_imm(a))
      r = op2(f, MXW_IADD, MXW_NEG_A, b, a);
   else
      r = op2(f, MXW_IADD, MXW_NEG_B, a, b);
   return with_range(f, r, alo - bhi, ahi - blo);
}

static struct mxw_ref i_minmax(struct front *f, struct mxw_ref a, struct mxw_ref b, bool is_max,
      bool sgn)
{
   int64_t alo, ahi, blo, bhi;
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
   {
      const bool less = sgn ? (int32_t)a.v < (int32_t)b.v : a.v < b.v;
      return less == is_max ? b : a;
   }
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   if (sgn || (alo >= 0 && blo >= 0))
   {
      if (is_max ? alo >= bhi : ahi <= blo)
         return a;
      if (is_max ? blo >= ahi : bhi <= alo)
         return b;
   }
   a = op2(f, MXW_IMNMX, MXW_SUB(is_max ? MXW_MNMX_MAX : MXW_MNMX_MIN) | (sgn ? MXW_SIGNED : 0),
         a, b);
   if (sgn)
      with_range(f, a, is_max ? (alo > blo ? alo : blo) : (alo < blo ? alo : blo),
            is_max ? (ahi > bhi ? ahi : bhi) : (ahi < bhi ? ahi : bhi));
   else if (!is_max && blo >= 0)
      with_range(f, a, 0, bhi);
   return a;
}

static struct mxw_ref i_mul(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   int64_t alo, ahi, blo, bhi, p[4];
   int64_t lo, hi;
   struct mxw_ref x, y;
   unsigned i;
   uint32_t sb;
   if (is_imm(a))
   {
      x = a;
      a = b;
      b = x;
   }
   if (is_imm(a))
      return imm_u(a.v * b.v);
   if (is_imm_v(b, 0))
      return b;
   if (is_imm_v(b, 1))
      return a;
   if (is_imm(b) && (b.v & (b.v - 1)) == 0)
   {
      for (i = 0; (b.v >> i) != 1; i++) {}
      return i_shl(f, a, imm_u(i));
   }
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   p[0] = alo * blo; p[1] = alo * bhi; p[2] = ahi * blo; p[3] = ahi * bhi;
   lo = hi = p[0];
   for (i = 1; i < 4; i++)
   {
      if (p[i] < lo)
         lo = p[i];
      if (p[i] > hi)
         hi = p[i];
   }
   /* the narrow one, 16 bits with or without a sign, as b */
   if (!is_imm(b) && alo >= -32768 && ahi <= 65535 && (alo >= 0 || ahi <= 32767) &&
         !(blo >= -32768 && bhi <= 65535 && (blo >= 0 || bhi <= 32767)))
   {
      x = a;
      a = b;
      b = x;
      range_of(f, a, &alo, &ahi);
      range_of(f, b, &blo, &bhi);
   }
   if (blo >= -32768 && bhi <= 65535 && (blo >= 0 || bhi <= 32767))
   {
      sb = blo < 0 ? MXW_XMAD_SB : 0;
      if (is_imm(b))
         b.v &= 0xFFFF;
      if (alo >= -32768 && ahi <= 65535 && (alo >= 0 || ahi <= 32767))
         x = op3(f, MXW_XMAD, MXW_SUB(sb | (alo < 0 ? MXW_XMAD_SA : 0)), a, b, imm_u(0));
      else
      {
         x = op3(f, MXW_XMAD, MXW_SUB(sb), a, b, imm_u(0));
         x = op3(f, MXW_XMAD, MXW_SUB(sb | MXW_XMAD_PSL | MXW_XMAD_HA), a, b, x);
      }
      return with_range(f, x, lo, hi);
   }
   x = op3(f, MXW_XMAD, 0, a, b, imm_u(0));
   y = op3(f, MXW_XMAD, MXW_SUB(MXW_XMAD_MRG | MXW_XMAD_HB), a, b, imm_u(0));
   x = op3(f, MXW_XMAD, MXW_SUB(MXW_XMAD_PSL | MXW_XMAD_CBCC | MXW_XMAD_HA | MXW_XMAD_HB), a, y, x);
   return with_range(f, x, lo, hi);
}

static struct mxw_ref bit_extract(struct front *f, struct mxw_ref a, struct mxw_ref pos,
      struct mxw_ref bits, bool sgn)
{
   struct mxw_ref b;
   if (is_imm(pos) && is_imm(bits))
   {
      if (bits.v == 0)
         return imm_u(0);
      if (is_imm(a))
      {
         const uint32_t up = 32 - pos.v - bits.v;
         return i_shr(f, imm_u(a.v << up), imm_u(32 - bits.v), sgn);
      }
      if (pos.v + bits.v == 32)
         return i_shr(f, a, pos, sgn);
      a = op2(f, MXW_BFE, sgn ? MXW_SIGNED : 0, a, imm_u(pos.v | bits.v << 8));
      if (sgn)
         return with_range(f, a, -((int64_t)1 << (bits.v - 1)), ((int64_t)1 << (bits.v - 1)) - 1);
      return with_range(f, a, 0, ((int64_t)1 << bits.v) - 1);
   }
   b = i_or(f, pos, i_shl(f, bits, imm_u(8)));
   return op2(f, MXW_BFE, sgn ? MXW_SIGNED : 0, a, b);
}

/* ---- floats ---- */

static struct mxw_ref f_neg(struct mxw_ref a)
{
   if (is_imm(a))
      a.v ^= 0x80000000u;
   else
      a.mod ^= MXW_MOD_NEG;
   return a;
}

static struct mxw_ref f_abs(struct mxw_ref a)
{
   if (is_imm(a))
      a.v &= 0x7FFFFFFFu;
   else
      a.mod = MXW_MOD_ABS;
   return a;
}

static struct mxw_ref f_add(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_f(w2f(a.v) + w2f(b.v));
   if (is_imm_v(b, 0x80000000u))
      return a;
   return op2(f, MXW_FADD, 0, a, b);
}

static struct mxw_ref f_mul(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return imm_f(w2f(a.v) * w2f(b.v));
   if (is_imm_v(b, 0x3F800000u))
      return a;
   if (is_imm_v(b, 0xBF800000u))
      return f_neg(a);
   /* the operation takes a sign and no magnitude */
   if (a.mod & MXW_MOD_ABS)
      a = strip(f, a);
   if (b.mod & MXW_MOD_ABS)
      b = strip(f, b);
   return op2(f, MXW_FMUL, 0, a, b);
}

static struct mxw_ref f_minmax(struct front *f, struct mxw_ref a, struct mxw_ref b, bool is_max)
{
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (is_imm(a))
      return (w2f(a.v) < w2f(b.v)) == is_max ? b : a;
   return op2(f, MXW_FMNMX, MXW_SUB(is_max ? MXW_MNMX_MAX : MXW_MNMX_MIN), a, b);
}

static struct mxw_ref f_unary(struct front *f, unsigned mufu, struct mxw_ref a)
{
   if (is_imm(a) && mufu == MXW_MUFU_RCP)
      return imm_f(1.0f / w2f(a.v));
   if (mufu == MXW_MUFU_EX2)
      a = op1(f, MXW_RRO, MXW_SUB(MXW_MUFU_EX2), a);
   return op1(f, MXW_MUFU, MXW_SUB(mufu), a);
}

/* the reciprocal root of the reciprocal: zero's is zero */
static struct mxw_ref f_sqrt(struct front *f, struct mxw_ref a)
{
   if (is_imm(a))
      return imm_f((float)sqrt(w2f(a.v)));
   return f_unary(f, MXW_MUFU_RSQ, f_unary(f, MXW_MUFU_RCP, a));
}

static struct mxw_ref f_div(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a) && is_imm(b))
      return imm_f(w2f(a.v) / w2f(b.v));
   if (is_imm_v(a, 0x3F800000u))
      return f_unary(f, MXW_MUFU_RCP, b);
   return f_mul(f, a, f_unary(f, MXW_MUFU_RCP, b));
}

static struct mxw_ref f_round(struct front *f, struct mxw_ref a, unsigned rnd)
{
   if (is_imm(a))
   {
      const double v = w2f(a.v);
      double r       = floor(v);
      if (rnd == MXW_RND_CEIL)
         r = ceil(v);
      else if (rnd == MXW_RND_TRUNC && v < 0)
         r = ceil(v);
      else if (rnd == MXW_RND_NEAREST && (v - r > 0.5 || (v - r == 0.5 && fmod(r, 2.0) != 0)))
         r += 1.0;
      return imm_f((float)r);
   }
   return op1(f, MXW_F2F, MXW_SUB(rnd), a);
}

static struct mxw_ref f_to_i(struct front *f, struct mxw_ref a, bool sgn)
{
   uint32_t rnd = MXW_RND_TRUNC;
   if (is_imm(a))
   {
      const double v = w2f(a.v);
      if (sgn)
         return imm_u(v >= 2147483647.0 ? 0x7FFFFFFFu : v <= -2147483648.0 ? 0x80000000u :
               v == v ? (uint32_t)(int32_t)v : 0);
      return imm_u(v >= 4294967295.0 ? 0xFFFFFFFFu : v > 0 ? (uint32_t)v : 0);
   }
   if (a.kind == MXW_REF_VAL && !a.mod)
   {
      /* a rounding just before is this one's own */
      const struct mxw_irins *i = &f->c->ins[f->c->vals[a.v].ins];
      if (i->op == MXW_F2F)
      {
         rnd = MXW_SUB_OF(i->aux);
         a   = i->s[0];
      }
   }
   return op1(f, MXW_F2I, MXW_SUB(rnd) | (sgn ? MXW_SIGNED : 0), a);
}

static struct mxw_ref i_to_f(struct front *f, struct mxw_ref a, bool sgn)
{
   int64_t lo, hi;
   if (is_imm(a))
      return sgn ? imm_f((float)(int32_t)a.v) : imm_f((float)a.v);
   range_of(f, a, &lo, &hi);
   if (lo >= 0)
      sgn = false;
   return op1(f, MXW_I2F, sgn ? MXW_SIGNED : 0, a);
}

static struct mxw_ref f_pow(struct front *f, struct mxw_ref a, struct mxw_ref b)
{
   struct mxw_ref l = f_unary(f, MXW_MUFU_LG2, a);
   if (b.mod & MXW_MOD_ABS)
      b = strip(f, b);
   l = op2(f, MXW_FMUL, MXW_SUB(MXW_FMUL_FMZ), l, b);
   return f_unary(f, MXW_MUFU_EX2, l);
}

/* ---- predicates ---- */

static struct mxw_ref p_not(struct mxw_ref a)
{
   if (a.kind == MXW_REF_BOOL)
      a.v ^= 1;
   else
      a.mod ^= MXW_MOD_NOT;
   return a;
}

static struct mxw_ref p_op(struct front *f, unsigned lop, struct mxw_ref a, struct mxw_ref b)
{
   if (a.kind == MXW_REF_BOOL)
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
   }
   if (b.kind == MXW_REF_BOOL)
   {
      if (lop == MXW_LOP_AND)
         return b.v ? a : b;
      if (lop == MXW_LOP_OR)
         return b.v ? b : a;
      return b.v ? p_not(a) : a;
   }
   if (a.v == b.v && lop != MXW_LOP_XOR && a.mod == b.mod)
      return a;
   return op_pred(f, MXW_PSETP, MXW_SUB(lop), a, b);
}

static struct mxw_ref i_cmp(struct front *f, unsigned cond, bool sgn, struct mxw_ref a,
      struct mxw_ref b)
{
   int64_t alo, ahi, blo, bhi;
   if (is_imm(a) && is_imm(b))
   {
      const int32_t x = (int32_t)a.v;
      const int32_t y = (int32_t)b.v;
      const bool lt   = sgn ? x < y : a.v < b.v;
      const bool eq   = a.v == b.v;
      return ref_bool(((cond & 1) && lt) || ((cond & 2) && eq) || ((cond & 4) && !lt && !eq));
   }
   if (is_imm(a))
   {
      /* a cond b is b cond' a: less and greater change places */
      struct mxw_ref t = a;
      a = b;
      b = t;
      cond = (cond & 2) | ((cond & 1) << 2) | ((cond & 4) >> 2);
   }
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   if (sgn || (alo >= 0 && blo >= 0))
   {
      if (ahi < blo)
         return ref_bool((cond & 1) != 0);
      if (alo > bhi)
         return ref_bool((cond & 4) != 0);
   }
   return op_pred(f, MXW_ISETP, MXW_SUB(cond) | (sgn ? MXW_SIGNED : 0), a, b);
}

static struct mxw_ref f_cmp(struct front *f, unsigned cond, struct mxw_ref a, struct mxw_ref b)
{
   if (is_imm(a) && is_imm(b))
   {
      const float x = w2f(a.v);
      const float y = w2f(b.v);
      return ref_bool(((cond & 1) && x < y) || ((cond & 2) && x == y) || ((cond & 4) && x > y) ||
            ((cond & 8) && (x != x || y != y)));
   }
   if (is_imm(a))
   {
      struct mxw_ref t = a;
      a = b;
      b = t;
      cond = (cond & 10) | ((cond & 1) << 2) | ((cond & 4) >> 2);
   }
   return op_pred(f, MXW_FSETP, MXW_SUB(cond), a, b);
}

static struct mxw_ref sel(struct front *f, struct mxw_ref p, struct mxw_ref a, struct mxw_ref b)
{
   int64_t alo, ahi, blo, bhi;
   struct mxw_irins t;
   struct mxw_ref r;
   if (p.kind == MXW_REF_BOOL)
      return p.v ? a : b;
   if (ref_same(a, b))
      return a;
   a = strip(f, a);
   b = strip(f, b);
   if (a.kind != MXW_REF_VAL && !is_imm_v(a, 0) && (b.kind == MXW_REF_VAL || is_imm_v(b, 0)))
   {
      r = a;
      a = b;
      b = r;
      p = p_not(p);
   }
   range_of(f, a, &alo, &ahi);
   range_of(f, b, &blo, &bhi);
   tmpl_init(&t, MXW_SEL, a, b);
   t.s[2] = p;
   t.ns   = 3;
   r = ref_val(emit(f, &t, 1, false, true));
   return with_range(f, r, alo < blo ? alo : blo, ahi > bhi ? ahi : bhi);
}

static struct mxw_ref p_sel(struct front *f, struct mxw_ref p, struct mxw_ref a,
      struct mxw_ref b)
{
   if (p.kind == MXW_REF_BOOL)
      return p.v ? a : b;
   if (ref_same(a, b))
      return a;
   return p_op(f, MXW_LOP_OR, p_op(f, MXW_LOP_AND, p, a), p_op(f, MXW_LOP_AND, p_not(p), b));
}

/* ---- variables ---- */

static uint32_t new_slots(struct front *f, uint32_t n)
{
   const uint32_t first = f->nslots;
   while (f->nslots + n > f->cap_slots)
      f->slot_bool = (uint8_t*)mxw_grow(f->c, f->slot_bool, f->cap_slots, &f->cap_slots, 1);
   f->nslots += n;
   return first;
}

static void mark_bools(struct front *f, uint32_t type, uint32_t slot)
{
   const struct id *t = &f->ids[type];
   uint32_t i;
   if (t->tkind == T_BOOL)
      f->slot_bool[slot] = 1;
   else if (t->tkind == T_VECTOR || t->tkind == T_ARRAY)
   {
      const uint32_t each = f->ids[t->elem].slots;
      for (i = 0; i < t->n; i++)
         mark_bools(f, t->elem, slot + i * each);
   }
   else if (t->tkind == T_STRUCT)
      for (i = 0; i < t->n; i++)
         mark_bools(f, f->members[t->first + i].type, slot + f->members[t->first + i].slot);
}

static uint32_t def_hash(uint32_t slot, uint32_t block)
{
   uint32_t h = slot * 0x9E3779B1u + block * 0x85EBCA77u;
   return h ^ (h >> 15);
}

static struct def *def_at(const struct front *f, uint32_t slot, uint32_t block)
{
   uint32_t at = def_hash(slot, block) & (f->cap_defs - 1);
   for (;;)
   {
      struct def *d = &f->defs[at];
      if (!d->slot || (d->slot == slot + 1 && d->block == block))
         return d;
      at = (at + 1) & (f->cap_defs - 1);
   }
}

static void write_slot(struct front *f, uint32_t slot, uint32_t block, struct mxw_ref ref)
{
   struct def *d;
   if ((f->ndefs + 1) * 4 > f->cap_defs * 3)
   {
      struct def *old     = f->defs;
      const uint32_t cap  = f->cap_defs;
      uint32_t i;
      f->cap_defs = cap * 2;
      f->defs     = (struct def*)mxw_alloc(f->c, f->cap_defs * sizeof(*f->defs));
      for (i = 0; i < cap; i++)
         if (old[i].slot)
            *def_at(f, old[i].slot - 1, old[i].block) = old[i];
   }
   d = def_at(f, slot, block);
   if (!d->slot)
      f->ndefs++;
   d->slot  = slot + 1;
   d->block = block;
   d->ref   = ref;
}

/* A bool as a register holds it: 0 or -1 */
static struct mxw_ref bool_to_reg(struct front *f, struct mxw_ref a, uint32_t block)
{
   const uint32_t cur = f->cur;
   struct mxw_irins t;
   if (a.kind == MXW_REF_BOOL)
      return imm_u(a.v ? 0xFFFFFFFFu : 0);
   if (!a.mod && f->c->ins[f->c->vals[a.v].ins].op == MXW_IR_I2B)
      return f->c->ins[f->c->vals[a.v].ins].s[0];
   f->cur = block;
   tmpl_init(&t, MXW_IR_B2I, a, ref_none());
   a = ref_val(emit(f, &t, 1, false, true));
   f->cur = cur;
   return a;
}

static uint32_t new_phi(struct front *f, uint32_t block, uint32_t nargs, bool is_bool,
      uint32_t *value)
{
   struct mxw_ctx *c = f->c;
   const uint32_t phi = mxw_new_ins(c, MXW_IR_PHI);
   uint32_t i;
   while (c->nargs + nargs > c->cap_args)
      c->args = (struct mxw_ref*)mxw_grow(c, c->args, c->cap_args, &c->cap_args,
            sizeof(*c->args));
   c->ins[phi].imm = c->nargs;
   c->ins[phi].aux = nargs;
   c->ins[phi].nd  = 1;
   for (i = 0; i < nargs; i++)
      c->args[c->nargs + i] = ref_none();
   c->nargs += nargs;
   i = mxw_new_vals(c, 1, false, phi);
   c->ins[phi].d = i;
   mxw_link_first(c, block, phi);
   *value = i;
   if (is_bool)
   {
      /* the predicate it is read as, past the phis */
      const uint32_t conv = mxw_new_ins(c, MXW_IR_I2B);
      int32_t at          = c->blocks[block].first;
      c->ins[conv].s[0]   = ref_val(i);
      c->ins[conv].ns     = 1;
      c->ins[conv].nd     = 1;
      i = mxw_new_vals(c, 1, true, conv);
      c->ins[conv].d      = i;
      while (c->ins[at].next >= 0 && c->ins[c->ins[at].next].op == MXW_IR_PHI)
         at = c->ins[at].next;
      mxw_link_after(c, (uint32_t)at, conv);
      *value = i;
   }
   return phi;
}

static struct mxw_ref read_slot(struct front *f, uint32_t slot, uint32_t block);

/* A phi's operands, now that every way into its block is known: gone where
 * they are all one */
static struct mxw_ref fill_phi(struct front *f, uint32_t block, uint32_t slot, uint32_t phi,
      uint32_t value)
{
   struct mxw_ctx *c     = f->c;
   const bool is_bool    = f->slot_bool[slot] != 0;
   const uint32_t first  = c->ins[phi].imm;
   struct mxw_ref same   = ref_none();
   bool trivial          = true;
   uint32_t e            = c->blocks[block].preds;
   uint32_t n;
   for (n = 0; e; e = c->edges[e].next, n++)
   {
      struct mxw_ref a = resolve(f, read_slot(f, slot, c->edges[e].block));
      if (n >= c->ins[phi].aux)
         mxw_fail(c, "a loop with more than one way back", block);
      c->args[first + n] = a;
      if (a.kind == MXW_REF_VAL && a.v == value && !a.mod)
         continue;
      if (same.kind == MXW_REF_NONE)
         same = a;
      else if (!ref_same(same, a))
         trivial = false;
   }
   if (trivial)
   {
      if (same.kind == MXW_REF_NONE)
         same = is_bool ? ref_bool(false) : imm_u(0);
      mxw_unlink(c, phi);
      forward(f, value, same);
      return same;
   }
   if (is_bool)
   {
      e = c->blocks[block].preds;
      for (n = 0; e; e = c->edges[e].next, n++)
      {
         const struct mxw_ref a = bool_to_reg(f, c->args[first + n], c->edges[e].block);
         c->args[first + n] = a;
      }
   }
   return ref_val(value);
}

static struct mxw_ref read_slot(struct front *f, uint32_t slot, uint32_t block)
{
   struct mxw_ctx *c = f->c;
   uint32_t from     = block;
   struct mxw_ref r;
   uint32_t phi, value;
   for (;;)
   {
      const struct def *d = def_at(f, slot, from);
      const struct mxw_block *b = &c->blocks[from];
      if (d->slot)
      {
         r = resolve(f, d->ref);
         if (from != block)
            write_slot(f, slot, block, r);
         return r;
      }
      if (b->sealed && b->npreds == 1 && !b->loop)
      {
         from = c->edges[b->preds].block;
         continue;
      }
      break;
   }
   if (c->blocks[from].npreds == 0)
      r = f->slot_bool[slot] ? ref_bool(false) : imm_u(0);
   else if (!c->blocks[from].sealed)
   {
      /* one way back is to come */
      phi = new_phi(f, from, c->blocks[from].npreds + 1, f->slot_bool[slot] != 0, &value);
      f->pending = f->npending < f->cap_pending ? f->pending :
            (struct pending_phi*)mxw_grow(c, f->pending, f->npending, &f->cap_pending,
                  sizeof(*f->pending));
      f->pending[f->npending].block = from;
      f->pending[f->npending].slot  = slot;
      f->pending[f->npending].phi   = phi;
      f->pending[f->npending].value = value;
      f->npending++;
      r = ref_val(value);
   }
   else if (c->blocks[from].loop)
   {
      phi = new_phi(f, from, c->blocks[from].npreds, f->slot_bool[slot] != 0, &value);
      write_slot(f, slot, from, ref_val(value));
      r = fill_phi(f, from, slot, phi, value);
   }
   else
   {
      uint32_t e  = c->blocks[from].preds;
      bool same   = true;
      r = resolve(f, read_slot(f, slot, c->edges[e].block));
      for (e = c->edges[e].next; e && same; e = c->edges[e].next)
         same = ref_same(r, resolve(f, read_slot(f, slot, c->edges[e].block)));
      if (!same)
      {
         phi = new_phi(f, from, c->blocks[from].npreds, f->slot_bool[slot] != 0, &value);
         r   = fill_phi(f, from, slot, phi, value);
      }
   }
   write_slot(f, slot, from, r);
   if (from != block)
      write_slot(f, slot, block, r);
   return r;
}

/* The loop header's phis made before its way back was */
static void seal(struct front *f, uint32_t block)
{
   uint32_t i;
   f->c->blocks[block].sealed = true;
   for (i = 0; i < f->npending; i++)
      if (f->pending[i].block == block)
      {
         const struct pending_phi p = f->pending[i];
         f->pending[i].block = 0;
         fill_phi(f, block, p.slot, p.phi, p.value);
      }
   while (f->npending && !f->pending[f->npending - 1].block)
      f->npending--;
}

/* ---- memory ---- */

static uint32_t new_pointer(struct front *f, uint32_t id, const struct pointer *p)
{
   f->ptrs = f->nptrs < f->cap_ptrs ? f->ptrs :
         (struct pointer*)mxw_grow(f->c, f->ptrs, f->nptrs, &f->cap_ptrs, sizeof(*f->ptrs));
   f->ptrs[f->nptrs]  = *p;
   f->ids[id].kind    = ID_POINTER;
   f->ids[id].first   = f->nptrs;
   return f->nptrs++;
}

static bool in_buffer(uint32_t storage)
{
   return storage == SC_UNIFORM || storage == SC_STORAGE_BUFFER;
}

static struct pointer pointer_of(const struct front *f, uint32_t id)
{
   if (f->ids[id].kind != ID_POINTER)
      mxw_fail(f->c, "a pointer that is none", id);
   return f->ptrs[f->ids[id].first];
}

static void access_chain(struct front *f, uint32_t id, uint32_t base, const uint32_t *idx,
      uint32_t n)
{
   struct pointer p;
   uint32_t i;
   if (f->ids[base].kind == ID_TEXTURE)
   {
      /* one of an array of textures */
      const struct mxw_ref at = get(f, idx[0], 0);
      const uint32_t count    = f->ids[f->ids[base].type].n;
      if (n != 1 || f->ids[f->ids[base].type].tkind != T_ARRAY || f->ids[base].index)
         mxw_fail(f->c, "an index into a texture that is no array", base);
      f->ids[id].kind    = ID_TEXTURE;
      f->ids[id].binding = f->ids[base].binding;
      f->ids[id].index   = 0;
      if (is_imm(at))
         f->ids[id].binding += at.v < count ? at.v : 0;
      else
      {
         /* chosen as it runs: which, kept past the number of them */
         const uint32_t r   = push_refs(f, 1);
         f->refs[r]         = at;
         f->ids[id].index   = r + 1;
         f->ids[id].n       = count;
      }
      return;
   }
   p = pointer_of(f, base);
   for (i = 0; i < n; i++)
   {
      const struct id *t       = &f->ids[p.type];
      const struct mxw_ref at  = get(f, idx[i], 0);
      const bool buffer        = in_buffer(p.storage);
      uint32_t stride;
      if (t->tkind == T_STRUCT)
      {
         const struct member *m;
         if (!is_imm(at) || at.v >= t->n)
            mxw_fail(f->c, "a member that is none", idx[i]);
         m            = &f->members[t->first + at.v];
         p.off       += buffer ? m->offset : m->slot;
         p.type       = m->type;
         p.mat_stride = m->mat_stride;
         continue;
      }
      if (t->tkind == T_ARRAY || t->tkind == T_RUNTIME)
         stride = buffer ? t->stride : f->ids[t->elem].slots;
      else if (t->tkind == T_MATRIX)
         stride = buffer ? p.mat_stride : f->ids[t->elem].slots;
      else if (t->tkind == T_VECTOR)
         stride = buffer ? 4 : 1;
      else
         stride = 0;
      if (!stride)
         mxw_fail(f->c, "an index into what has no elements", id);
      if (is_imm(at))
         p.off += at.v * stride;
      else if (buffer)
      {
         const struct mxw_ref bytes = i_mul(f, at, imm_u(stride));
         p.dyn = p.dyn.kind == MXW_REF_NONE ? bytes : i_add(f, p.dyn, bytes);
      }
      else
      {
         if (p.dyn.kind != MXW_REF_NONE || t->n > DYN_MAX)
            mxw_fail(f->c, "a variable indexed by more than one value", id);
         p.dyn        = at;
         p.dyn_stride = stride;
         p.dyn_count  = t->n;
      }
      p.type = f->ids[p.type].elem;
   }
   new_pointer(f, id, &p);
}

/* Appends the scalars of a type in a buffer */
static void load_buffer(struct front *f, const struct pointer *p, uint32_t type, uint32_t off,
      uint32_t mat_stride, uint32_t *at)
{
   const struct id *t   = &f->ids[type];
   const struct id *var = &f->ids[p->var];
   uint32_t i;
   switch (t->tkind)
   {
      case T_INT:
      case T_UINT:
      case T_FLOAT:
      {
         struct mxw_irins ins;
         struct mxw_ref r;
         if (p->storage == SC_STORAGE_BUFFER)
         {
            uint32_t addr;
            tmpl_init(&ins, MXW_IR_ADDR, p->dyn.kind == MXW_REF_NONE ? imm_u(0) : p->dyn,
                  ref_none());
            ins.imm = (f->c->fragment ? DRIVER_FRAGMENT : DRIVER_VERTEX) + 0xA0u +
                  16u * var->binding;
            addr = emit(f, &ins, 2, false, true);
            tmpl_init(&ins, MXW_LDG, ref_val(addr), ref_none());
            ins.na  = 2;
            ins.imm = off;
            f->c->loads = true;
            r = ref_val(emit(f, &ins, 1, false, false));
         }
         else if (p->dyn.kind == MXW_REF_NONE)
            r = ref_cb(CB_UNIFORM + var->binding, off);
         else
         {
            tmpl_init(&ins, MXW_LDC, p->dyn, ref_none());
            ins.imm    = off;
            ins.handle = (uint16_t)(CB_UNIFORM + var->binding);
            r = ref_val(emit(f, &ins, 1, false, true));
         }
         f->refs[(*at)++] = r;
         break;
      }
      case T_VECTOR:
         for (i = 0; i < t->n; i++)
            load_buffer(f, p, t->elem, off + 4 * i, 0, at);
         break;
      case T_MATRIX:
         for (i = 0; i < t->n; i++)
            load_buffer(f, p, t->elem, off + mat_stride * i, 0, at);
         break;
      case T_ARRAY:
         for (i = 0; i < t->n; i++)
            load_buffer(f, p, t->elem, off + t->stride * i, mat_stride, at);
         break;
      case T_STRUCT:
         for (i = 0; i < t->n; i++)
         {
            const struct member *m = &f->members[t->first + i];
            load_buffer(f, p, m->type, off + m->offset, m->mat_stride, at);
         }
         break;
      default:
         mxw_fail(f->c, "a buffer of a type that is not read", type);
   }
}

/* An instruction of the program's first block, where everything can read it */
static struct mxw_ref emit_at_entry(struct front *f, struct mxw_irins *t)
{
   const uint32_t cur = f->cur;
   struct mxw_ref r;
   f->cur = f->entry;
   r      = ref_val(emit(f, t, 1, false, true));
   f->cur = cur;
   return r;
}

static struct mxw_ref interpolate(struct front *f, uint32_t attr, unsigned mode)
{
   struct mxw_irins t;
   if ((mode & 3) == MXW_IPA_PERSPECTIVE)
   {
      struct mxw_ref w = interpolate(f, ATTR_POSITION + 12, MXW_IPA_PASS | (mode & ~3u));
      tmpl_init(&t, MXW_MUFU, w, ref_none());
      t.aux = MXW_SUB(MXW_MUFU_RCP);
      w     = emit_at_entry(f, &t);
      tmpl_init(&t, MXW_IPA, w, ref_none());
   }
   else
      tmpl_init(&t, MXW_IPA, ref_none(), ref_none());
   t.imm = attr;
   t.aux = MXW_SUB(mode);
   return emit_at_entry(f, &t);
}

static void mark_system(struct mxw_ctx *c, uint32_t attr, bool out)
{
   uint32_t *ab = out ? &c->omap_ab : &c->imap_ab;
   uint32_t *cc = out ? &c->omap_c : &c->imap_c;
   if (attr < ATTR_GENERIC)
      *ab |= 1u << (24 + (attr - 0x060u) / 4);
   else
      *cc |= 1u << ((attr - ATTR_CLIP) / 4);
}

struct io
{
   uint32_t location;
   uint16_t builtin;
   bool     flat;
   bool     centroid;
   bool     linear;
};

/* One scalar the stage is given: number comp of what io describes */
static struct mxw_ref load_input(struct front *f, const struct io *io, uint32_t comp)
{
   struct mxw_ctx *c = f->c;
   struct mxw_irins t;
   uint32_t attr;
   if (c->fragment)
   {
      if (io->builtin == BI_FRAG_COORD)
      {
         attr = ATTR_POSITION + 4 * comp;
         mark_system(c, attr, false);
         return interpolate(f, attr, MXW_IPA_PASS);
      }
      if (io->builtin != BI_NONE)
         mxw_fail(c, "a builtin input that is not supported", io->builtin);
      comp += io->location * 4;
      if (comp >= 128)
         mxw_fail(c, "a varying out of range", comp);
      c->imap[comp / 4] |= (uint8_t)((io->flat ? 1u : io->linear ? 3u : 2u) << (2 * (comp & 3)));
      return interpolate(f, ATTR_GENERIC + 4 * comp, io->flat ? MXW_IPA_CONSTANT :
            (io->linear ? MXW_IPA_PASS : MXW_IPA_PERSPECTIVE) |
            (io->centroid ? MXW_IPA_CENTROID : 0));
   }
   if (io->builtin == BI_VERTEX_INDEX || io->builtin == BI_INSTANCE_INDEX)
   {
      attr = io->builtin == BI_VERTEX_INDEX ? ATTR_VERTEX : ATTR_INSTANCE;
      mark_system(c, attr, false);
   }
   else if (io->builtin != BI_NONE)
   {
      mxw_fail(c, "a builtin input that is not supported", io->builtin);
      return ref_none();
   }
   else
   {
      comp += io->location * 4;
      if (comp >= 128)
         mxw_fail(c, "an attribute out of range", comp);
      c->imap[comp / 8] |= (uint8_t)(1u << (comp & 7));
      attr = ATTR_GENERIC + 4 * comp;
   }
   tmpl_init(&t, MXW_ALD, ref_none(), ref_none());
   t.imm = attr;
   return emit_at_entry(f, &t);
}

/* Which input or output a scalar of a variable is: locations are counted a
 * vector at a time, as GLSL gives them */
static uint32_t locate(const struct front *f, uint32_t type, uint32_t slot, struct io *io)
{
   for (;;)
   {
      const struct id *t = &f->ids[type];
      uint32_t i, each;
      switch (t->tkind)
      {
         case T_STRUCT:
            for (i = 0; i + 1 < t->n && f->members[t->first + i + 1].slot <= slot; i++)
            {
               const uint32_t mt = f->members[t->first + i].type;
               io->location += (f->ids[mt].tkind == T_ARRAY || f->ids[mt].tkind == T_MATRIX) ?
                     f->ids[mt].n : 1;
            }
            slot -= f->members[t->first + i].slot;
            if (f->members[t->first + i].location != 0xFFFFFFFFu)
               io->location = f->members[t->first + i].location;
            if (f->members[t->first + i].builtin != BI_NONE)
               io->builtin = f->members[t->first + i].builtin;
            io->flat     = io->flat || f->members[t->first + i].flat;
            io->centroid = io->centroid || f->members[t->first + i].centroid;
            io->linear   = io->linear || f->members[t->first + i].linear;
            type = f->members[t->first + i].type;
            break;
         case T_ARRAY:
         case T_MATRIX:
            each = f->ids[t->elem].slots;
            if (io->builtin != BI_NONE)
               return slot;  /* the distances: scalars one after the other */
            io->location += slot / each;
            slot         %= each;
            type          = t->elem;
            break;
         default:
            return slot;
      }
   }
}

static struct io io_of(const struct front *f, uint32_t var)
{
   const struct id *v = &f->ids[var];
   struct io io;
   io.location = v->location == 0xFFFFFFFFu ? 0 : v->location;
   io.builtin  = v->builtin;
   io.flat     = v->flat;
   io.centroid = v->centroid;
   io.linear   = v->linear;
   return io;
}

static struct mxw_ref load_scalar(struct front *f, const struct pointer *p, uint32_t slot)
{
   if (p->storage == SC_INPUT)
   {
      struct io io        = io_of(f, p->var);
      const uint32_t type = f->ids[f->ids[p->var].type].elem;
      const uint32_t comp = locate(f, type, slot, &io);
      return load_input(f, &io, comp + f->ids[p->var].component);
   }
   return read_slot(f, f->ids[p->var].slots + slot, f->cur);
}

static uint32_t load(struct front *f, const struct pointer *p)
{
   const uint32_t n     = f->ids[p->type].slots;
   const uint32_t first = push_refs(f, n);
   uint32_t at          = first;
   uint32_t i, e;
   if (in_buffer(p->storage))
   {
      load_buffer(f, p, p->type, p->off, p->mat_stride, &at);
      return first;
   }
   for (i = 0; i < n; i++)
   {
      struct mxw_ref r = load_scalar(f, p, p->off + i);
      if (p->dyn.kind != MXW_REF_NONE)
         for (e = 1; e < p->dyn_count; e++)
         {
            const struct mxw_ref v = load_scalar(f, p, p->off + e * p->dyn_stride + i);
            const struct mxw_ref q = i_cmp(f, MXW_COND_EQ, false, p->dyn, imm_u(e));
            r = v.kind == MXW_REF_BOOL || (v.kind == MXW_REF_VAL && f->c->vals[v.v].pred) ?
                  p_sel(f, q, v, r) : sel(f, q, v, r);
         }
      f->refs[first + i] = r;
   }
   return first;
}

static void store(struct front *f, const struct pointer *p, uint32_t value)
{
   const uint32_t n    = f->ids[p->type].slots;
   const uint32_t base = f->ids[p->var].slots;
   uint32_t i, e;
   if (p->storage != SC_FUNCTION && p->storage != SC_PRIVATE && p->storage != SC_OUTPUT)
      mxw_fail(f->c, "a store that is not supported", p->storage);
   for (i = 0; i < n; i++)
   {
      const struct mxw_ref r = strip(f, get(f, value, i));
      if (p->dyn.kind == MXW_REF_NONE)
      {
         write_slot(f, base + p->off + i, f->cur, r);
         continue;
      }
      for (e = 0; e < p->dyn_count; e++)
      {
         const uint32_t slot    = base + p->off + e * p->dyn_stride + i;
         const struct mxw_ref v = read_slot(f, slot, f->cur);
         const struct mxw_ref q = i_cmp(f, MXW_COND_EQ, false, p->dyn, imm_u(e));
         write_slot(f, slot, f->cur, f->slot_bool[slot] ? p_sel(f, q, r, v) : sel(f, q, r, v));
      }
   }
}

/* ---- textures ---- */

/* n operands in registers one after the other: the first of them */
static struct mxw_ref group(struct front *f, const struct mxw_ref *s, unsigned n)
{
   struct mxw_irins t;
   unsigned i;
   if (n == 0)
      return ref_none();
   if (n == 1)
      return strip(f, s[0]);
   tmpl_init(&t, MXW_IR_GROUP, ref_none(), ref_none());
   for (i = 0; i < n; i++)
      t.s[i] = strip(f, s[i]);
   t.ns = (uint8_t)n;
   return ref_val(emit(f, &t, n, false, true));
}

static uint32_t texture_handle(const struct front *f, uint32_t var)
{
   const struct id *v = &f->ids[var];
   if (v->kind != ID_TEXTURE)
      mxw_fail(f->c, "a texture that is none", var);
   return ((f->c->fragment ? DRIVER_FRAGMENT : DRIVER_VERTEX) + 4u * v->binding) / 4u;
}

static void texture(struct front *f, unsigned op, uint32_t id, const uint32_t *w, uint32_t n)
{
   /* w: the image, the coordinate, the operand mask and its operands */
   const struct id tex    = f->ids[w[0]];
   const struct id img    = f->ids[tex.type];
   const uint32_t ncoord  = f->ids[w[1]].n;
   const uint32_t mask    = n > 2 ? w[2] : 0;
   uint32_t sub           = 0;
   uint32_t lod           = MXW_TEX_LOD_AUTO;
   struct mxw_ref a[4];
   struct mxw_ref b[4];
   struct mxw_irins t;
   unsigned na = 0;
   unsigned nb = 0;
   uint32_t i  = 3;
   uint32_t d;

   if (mask & ~0xBu)
      mxw_fail(f->c, "an image operand that is not supported", mask);
   if (img.arrayed)
   {
      struct mxw_ref layer = get(f, w[1], 2);
      if (op == MXW_TEX)
         layer = is_imm(layer) ? imm_u(w2f(layer.v) > 0 ? (uint32_t)(w2f(layer.v) + 0.5f) : 0) :
               op1(f, MXW_F2I, MXW_SUB(MXW_F2I_16 | MXW_RND_NEAREST), layer);
      else
         layer = i_minmax(f, layer, imm_u(0xFFFF), false, false);
      a[na++] = layer;
      sub    |= MXW_TEX_ARRAY;
   }
   else if (ncoord > 2)
      mxw_fail(f->c, "a texture that is not supported", w[0]);
   a[na++] = get(f, w[1], 0);
   if (img.buffer)
      sub |= MXW_TEX_1D;
   else
      a[na++] = get(f, w[1], 1);
   if (op == MXW_TLD)
      lod = MXW_TEX_LOD_ZERO;
   if (tex.index)
   {
      struct mxw_irins h;
      tmpl_init(&h, MXW_LDC, i_shl(f, resolve(f, f->refs[tex.index - 1]), imm_u(2)), ref_none());
      h.imm   = texture_handle(f, w[0]) * 4;
      b[nb++] = ref_val(emit(f, &h, 1, false, true));
      sub    |= MXW_TEX_BINDLESS;
   }
   if (mask & 1)
   {
      b[nb++] = get(f, w[i++], 0);
      lod     = MXW_TEX_LOD_BIAS;
   }
   if (mask & 2)
   {
      const struct mxw_ref l = get(f, w[i++], 0);
      if (is_imm_v(l, 0))
         lod = MXW_TEX_LOD_ZERO;
      else
      {
         b[nb++] = l;
         lod     = MXW_TEX_LOD_GIVEN;
      }
   }
   if (mask & 8)
   {
      const struct mxw_ref x = get(f, w[i], 0);
      const struct mxw_ref y = get(f, w[i], 1);
      if (!is_imm(x) || !is_imm(y))
         mxw_fail(f->c, "a texel offset that is not constant", w[i]);
      b[nb++] = imm_u((x.v & 0xF) | (y.v & 0xF) << 4);
      sub    |= MXW_TEX_OFFSETS;
   }
   tmpl_init(&t, op, group(f, a, na), group(f, b, nb));
   t.aux    = MXW_SUB(sub | lod);
   t.na     = (uint8_t)na;
   t.nb     = (uint8_t)nb;
   t.mask   = 0xF;
   t.handle = (uint16_t)(tex.index ? 0 : texture_handle(f, w[0]));
   d = emit(f, &t, 4, false, true);
   f->ids[id].kind  = ID_REFS;
   f->ids[id].n     = 4;
   f->ids[id].first = push_refs(f, 4);
   for (i = 0; i < 4; i++)
      f->refs[f->ids[id].first + i] = ref_val(d + i);
}

static struct mxw_ref texture_query(struct front *f, uint32_t image, struct mxw_ref lod,
      unsigned comp)
{
   const struct id tex = f->ids[image];
   struct mxw_ref r    = imm_u(0);
   struct mxw_irins t;
   uint32_t n;
   tmpl_init(&t, MXW_TXQ, lod, ref_none());
   t.mask = 0xF;
   for (n = 0; n < (tex.index ? tex.n : 1); n++)
   {
      struct mxw_ref q;
      t.handle = (uint16_t)(texture_handle(f, image) + n);
      t.d      = 0;
      q = with_range(f, ref_val(emit(f, &t, 4, false, true) + comp), 0, 65536);
      r = n ? sel(f, i_cmp(f, MXW_COND_EQ, false, resolve(f, f->refs[tex.index - 1]), imm_u(n)),
            q, r) : q;
   }
   return r;
}

static struct mxw_ref derivative(struct front *f, struct mxw_ref a, bool y)
{
   struct mxw_ref other;
   a = strip(f, a);
   if (a.kind != MXW_REF_VAL)
      return imm_u(0);
   other = op1(f, MXW_SHFL, MXW_SUB(y ? 2 : 1), a);
   return op2(f, MXW_FSWZADD, MXW_SUB(y ? QUAD_DY : QUAD_DX), other, a);
}

static void atomic(struct front *f, unsigned op, uint32_t id, const uint32_t *w)
{
   const struct pointer p = pointer_of(f, w[0]);
   struct mxw_irins t;
   uint32_t addr;
   uint32_t sub;
   bool sgn = false;
   switch (op)
   {
      case OP_ATOMIC_S_MIN: sub = MXW_ATOM_MIN; sgn = true; break;
      case OP_ATOMIC_U_MIN: sub = MXW_ATOM_MIN; break;
      case OP_ATOMIC_S_MAX: sub = MXW_ATOM_MAX; sgn = true; break;
      case OP_ATOMIC_U_MAX: sub = MXW_ATOM_MAX; break;
      case OP_ATOMIC_I_ADD: sub = MXW_ATOM_ADD; break;
      case OP_ATOMIC_AND:   sub = MXW_ATOM_AND; break;
      case OP_ATOMIC_OR:    sub = MXW_ATOM_OR; break;
      case OP_ATOMIC_XOR:   sub = MXW_ATOM_XOR; break;
      default:              sub = MXW_ATOM_XCHG; break;
   }
   if (p.storage != SC_STORAGE_BUFFER)
      mxw_fail(f->c, "an atomic outside a storage buffer", w[0]);
   tmpl_init(&t, MXW_IR_ADDR, p.dyn.kind == MXW_REF_NONE ? imm_u(0) : p.dyn, ref_none());
   t.imm = (f->c->fragment ? DRIVER_FRAGMENT : DRIVER_VERTEX) + 0xA0u +
         16u * f->ids[p.var].binding;
   addr = emit(f, &t, 2, false, true);
   tmpl_init(&t, MXW_ATOM, ref_val(addr), get(f, w[3], 0));
   t.na  = 2;
   t.imm = p.off;
   t.aux = MXW_SUB(sub) | (sgn ? MXW_SIGNED : 0);
   f->c->stores = f->c->loads = true;
   f->ids[id].kind  = ID_REFS;
   f->ids[id].n     = 1;
   f->ids[id].first = push_refs(f, 1);
   addr             = emit(f, &t, 1, false, false);
   f->refs[f->ids[id].first] = ref_val(addr);
}

/* ---- expressions ---- */

static struct mxw_ref dot(struct front *f, uint32_t a, uint32_t b, uint32_t n)
{
   struct mxw_ref r = f_mul(f, get(f, a, 0), get(f, b, 0));
   uint32_t i;
   for (i = 1; i < n; i++)
      r = f_add(f, r, f_mul(f, get(f, a, i), get(f, b, i)));
   return r;
}

static struct mxw_ref u_div(struct front *f, struct mxw_ref a, struct mxw_ref b, bool rem)
{
   struct mxw_ref q, r, inv, p;
   unsigned i;
   if (is_imm(a) && is_imm(b))
      return imm_u(b.v == 0 ? 0 : rem ? a.v % b.v : a.v / b.v);
   if (is_imm(b) && b.v && (b.v & (b.v - 1)) == 0)
   {
      if (rem)
         return i_and(f, a, imm_u(b.v - 1));
      for (i = 0; (b.v >> i) != 1; i++) {}
      return i_shr(f, a, imm_u(i), false);
   }
   /* the quotient from below, by a reciprocal a little under the divisor's,
    * brought up by what is left twice, then the last step or two */
   inv = f_unary(f, MXW_MUFU_RCP, i_to_f(f, b, false));
   inv = f_mul(f, inv, imm_u(0x3F7FFFF0u));
   q   = imm_u(0);
   r   = a;
   for (i = 0; i < 3; i++)
   {
      const struct mxw_ref s = f_to_i(f, f_mul(f, i_to_f(f, r, false), inv), false);
      q = i_add(f, q, s);
      r = i_sub(f, r, i_mul(f, s, b));
   }
   for (i = 0; i < 2; i++)
   {
      p = i_cmp(f, MXW_COND_GE, false, r, b);
      q = sel(f, p, i_add(f, q, imm_u(1)), q);
      r = sel(f, p, i_sub(f, r, b), r);
   }
   return rem ? r : q;
}

/* by magnitudes; the remainder has the sign of a, or of b for a modulo */
static struct mxw_ref s_div(struct front *f, unsigned op, struct mxw_ref a, struct mxw_ref b)
{
   const struct mxw_ref ua   = i_minmax(f, a, i_sub(f, imm_u(0), a), true, true);
   const struct mxw_ref ub   = i_minmax(f, b, i_sub(f, imm_u(0), b), true, true);
   const struct mxw_ref neg  = i_cmp(f, MXW_COND_LT, true, op == OP_S_DIV ? i_xor(f, a, b) : a,
         imm_u(0));
   struct mxw_ref r          = u_div(f, ua, ub, op != OP_S_DIV);
   r = sel(f, neg, i_sub(f, imm_u(0), r), r);
   if (op == OP_S_MOD)
      r = sel(f, p_op(f, MXW_LOP_AND, i_cmp(f, MXW_COND_NE, true, r, imm_u(0)),
            i_cmp(f, MXW_COND_LT, true, i_xor(f, r, b), imm_u(0))), i_add(f, r, b), r);
   return r;
}

static struct mxw_ref ext_scalar(struct front *f, unsigned op, const struct mxw_ref *s)
{
   switch (op)
   {
      case EXT_ROUND:
      case EXT_ROUND_EVEN:   return f_round(f, s[0], MXW_RND_NEAREST);
      case EXT_TRUNC:        return f_round(f, s[0], MXW_RND_TRUNC);
      case EXT_FLOOR:        return f_round(f, s[0], MXW_RND_FLOOR);
      case EXT_CEIL:         return f_round(f, s[0], MXW_RND_CEIL);
      case EXT_FRACT:        return f_add(f, s[0], f_neg(f_round(f, s[0], MXW_RND_FLOOR)));
      case EXT_F_ABS:        return f_abs(s[0]);
      case EXT_S_ABS:        return i_minmax(f, s[0], i_sub(f, imm_u(0), s[0]), true, true);
      case EXT_F_SIGN:
         return sel(f, f_cmp(f, MXW_COND_GT, s[0], imm_u(0)), imm_f(1.0f),
               sel(f, f_cmp(f, MXW_COND_LT, s[0], imm_u(0)), imm_f(-1.0f), imm_u(0)));
      case EXT_S_SIGN:
         return i_minmax(f, i_minmax(f, s[0], imm_u(0xFFFFFFFFu), true, true), imm_u(1), false,
               true);
      case EXT_POW:          return f_pow(f, s[0], s[1]);
      case EXT_EXP2:         return f_unary(f, MXW_MUFU_EX2, s[0]);
      case EXT_LOG2:         return f_unary(f, MXW_MUFU_LG2, s[0]);
      case EXT_SQRT:         return f_sqrt(f, s[0]);
      case EXT_INVERSE_SQRT: return f_unary(f, MXW_MUFU_RSQ, s[0]);
      case EXT_F_MIN:        return f_minmax(f, s[0], s[1], false);
      case EXT_F_MAX:        return f_minmax(f, s[0], s[1], true);
      case EXT_U_MIN:        return i_minmax(f, s[0], s[1], false, false);
      case EXT_U_MAX:        return i_minmax(f, s[0], s[1], true, false);
      case EXT_S_MIN:        return i_minmax(f, s[0], s[1], false, true);
      case EXT_S_MAX:        return i_minmax(f, s[0], s[1], true, true);
      case EXT_F_CLAMP:      return f_minmax(f, f_minmax(f, s[0], s[1], true), s[2], false);
      case EXT_U_CLAMP:
         return i_minmax(f, i_minmax(f, s[0], s[1], true, false), s[2], false, false);
      case EXT_S_CLAMP:
         return i_minmax(f, i_minmax(f, s[0], s[1], true, true), s[2], false, true);
      case EXT_F_MIX:
         return f_add(f, f_mul(f, s[0], f_add(f, imm_f(1.0f), f_neg(s[2]))),
               f_mul(f, s[1], s[2]));
      case EXT_STEP:
         return sel(f, f_cmp(f, MXW_COND_LT, s[1], s[0]), imm_u(0), imm_f(1.0f));
      default:
         mxw_fail(f->c, "a builtin function that is not supported", op);
   }
   return ref_none();
}

static struct mxw_ref scalar_op(struct front *f, unsigned op, const struct mxw_ref *s,
      bool is_bool)
{
   static const uint8_t f_conds[12] = {
      MXW_COND_EQ, MXW_COND_EQ | MXW_COND_U, MXW_COND_NE, MXW_COND_NE | MXW_COND_U,
      MXW_COND_LT, MXW_COND_LT | MXW_COND_U, MXW_COND_GT, MXW_COND_GT | MXW_COND_U,
      MXW_COND_LE, MXW_COND_LE | MXW_COND_U, MXW_COND_GE, MXW_COND_GE | MXW_COND_U
   };
   if (op >= OP_F_ORD_EQUAL && op <= OP_F_UNORD_GREATER_EQUAL)
      return f_cmp(f, f_conds[op - OP_F_ORD_EQUAL], s[0], s[1]);
   switch (op)
   {
      case OP_CONVERT_F_TO_U:  return f_to_i(f, s[0], false);
      case OP_CONVERT_F_TO_S:  return f_to_i(f, s[0], true);
      case OP_CONVERT_S_TO_F:  return i_to_f(f, s[0], true);
      case OP_CONVERT_U_TO_F:  return i_to_f(f, s[0], false);
      case OP_BITCAST:         return strip(f, s[0]);
      case OP_COPY_OBJECT:     return s[0];
      case OP_S_NEGATE:        return i_sub(f, imm_u(0), s[0]);
      case OP_F_NEGATE:        return f_neg(s[0]);
      case OP_I_ADD:           return i_add(f, s[0], s[1]);
      case OP_F_ADD:           return f_add(f, s[0], s[1]);
      case OP_I_SUB:           return i_sub(f, s[0], s[1]);
      case OP_F_SUB:           return f_add(f, s[0], f_neg(s[1]));
      case OP_I_MUL:           return i_mul(f, s[0], s[1]);
      case OP_F_MUL:           return f_mul(f, s[0], s[1]);
      case OP_U_DIV:           return u_div(f, s[0], s[1], false);
      case OP_U_MOD:           return u_div(f, s[0], s[1], true);
      case OP_S_DIV:
      case OP_S_REM:
      case OP_S_MOD:           return s_div(f, op, s[0], s[1]);
      case OP_F_DIV:           return f_div(f, s[0], s[1]);
      case OP_F_MOD:
         return f_add(f, s[0], f_neg(f_mul(f, s[1],
               f_round(f, f_div(f, s[0], s[1]), MXW_RND_FLOOR))));
      case OP_IS_NAN:          return f_cmp(f, MXW_COND_NE | MXW_COND_U, s[0], s[0]);
      case OP_LOGICAL_EQUAL:   return p_not(p_op(f, MXW_LOP_XOR, s[0], s[1]));
      case OP_LOGICAL_NOT_EQUAL: return p_op(f, MXW_LOP_XOR, s[0], s[1]);
      case OP_LOGICAL_OR:      return p_op(f, MXW_LOP_OR, s[0], s[1]);
      case OP_LOGICAL_AND:     return p_op(f, MXW_LOP_AND, s[0], s[1]);
      case OP_LOGICAL_NOT:     return p_not(s[0]);
      case OP_SELECT:
         return is_bool ? p_sel(f, s[0], s[1], s[2]) : sel(f, s[0], s[1], s[2]);
      case OP_I_EQUAL:         return i_cmp(f, MXW_COND_EQ, true, s[0], s[1]);
      case OP_I_NOT_EQUAL:     return i_cmp(f, MXW_COND_NE, true, s[0], s[1]);
      case OP_U_GREATER:       return i_cmp(f, MXW_COND_GT, false, s[0], s[1]);
      case OP_S_GREATER:       return i_cmp(f, MXW_COND_GT, true, s[0], s[1]);
      case OP_U_GREATER_EQUAL: return i_cmp(f, MXW_COND_GE, false, s[0], s[1]);
      case OP_S_GREATER_EQUAL: return i_cmp(f, MXW_COND_GE, true, s[0], s[1]);
      case OP_U_LESS:          return i_cmp(f, MXW_COND_LT, false, s[0], s[1]);
      case OP_S_LESS:          return i_cmp(f, MXW_COND_LT, true, s[0], s[1]);
      case OP_U_LESS_EQUAL:    return i_cmp(f, MXW_COND_LE, false, s[0], s[1]);
      case OP_S_LESS_EQUAL:    return i_cmp(f, MXW_COND_LE, true, s[0], s[1]);
      case OP_SHIFT_RIGHT_LOGICAL:    return i_shr(f, s[0], s[1], false);
      case OP_SHIFT_RIGHT_ARITHMETIC: return i_shr(f, s[0], s[1], true);
      case OP_SHIFT_LEFT_LOGICAL:     return i_shl(f, s[0], s[1]);
      case OP_BITWISE_OR:      return i_or(f, s[0], s[1]);
      case OP_BITWISE_XOR:     return i_xor(f, s[0], s[1]);
      case OP_BITWISE_AND:     return i_and(f, s[0], s[1]);
      case OP_NOT:             return i_xor(f, s[0], imm_u(0xFFFFFFFFu));
      case OP_BIT_FIELD_S_EXTRACT: return bit_extract(f, s[0], s[1], s[2], true);
      case OP_BIT_FIELD_U_EXTRACT: return bit_extract(f, s[0], s[1], s[2], false);
      case OP_DPDX:
      case OP_DPDX_FINE:
      case OP_DPDX_COARSE:     return derivative(f, s[0], false);
      case OP_DPDY:
      case OP_DPDY_FINE:
      case OP_DPDY_COARSE:     return derivative(f, s[0], true);
      default:
         mxw_fail(f->c, "an operation that is not supported", op);
   }
   return ref_none();
}

/* The operands of a scalar or vector operation, component by component */
static void by_component(struct front *f, unsigned op, bool ext, uint32_t type, uint32_t id,
      const uint32_t *w, uint32_t n)
{
   const uint32_t slots = f->ids[type].slots;
   const uint32_t first = push_refs(f, slots);
   const bool is_bool   = f->ids[type].is_bool;
   uint32_t i, k;
   if (n > 3)
      mxw_fail(f->c, "too many operands", op);
   for (i = 0; i < slots; i++)
   {
      struct mxw_ref s[3];
      struct mxw_ref r;
      s[0] = s[1] = s[2] = ref_none();
      for (k = 0; k < n; k++)
         /* a scalar chosen for, or shifted by, the whole vector */
         s[k] = get(f, w[k], f->ids[w[k]].n == 1 ? 0 : i);
      r = ext ? ext_scalar(f, op, s) : scalar_op(f, op, s, is_bool);
      f->refs[first + i] = r;
   }
   f->ids[id].kind  = ID_REFS;
   f->ids[id].first = first;
   f->ids[id].n     = slots;
}

/* A slot in id for n refs, whose first is returned */
static uint32_t result(struct front *f, uint32_t id, uint32_t n)
{
   const uint32_t first = push_refs(f, n);
   f->ids[id].kind  = ID_REFS;
   f->ids[id].first = first;
   f->ids[id].n     = n;
   return first;
}

static uint32_t component_of(const struct front *f, uint32_t type, const uint32_t *idx,
      uint32_t n, uint32_t *out_type)
{
   uint32_t at = 0;
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      const struct id *t = &f->ids[type];
      if (idx[i] >= t->n)
         mxw_fail(f->c, "a component that is none", idx[i]);
      if (t->tkind == T_STRUCT)
      {
         at  += f->members[t->first + idx[i]].slot;
         type = f->members[t->first + idx[i]].type;
      }
      else
      {
         at  += idx[i] * f->ids[t->elem].slots;
         type = t->elem;
      }
   }
   *out_type = type;
   return at;
}

static void geometric(struct front *f, unsigned op, uint32_t id, const uint32_t *w)
{
   const uint32_t n = f->ids[w[0]].n;
   struct mxw_ref r[4];
   struct mxw_ref k;
   uint32_t first, i;
   if (op == EXT_LENGTH || op == EXT_NORMALIZE)
   {
      k = dot(f, w[0], w[0], n);
      if (op == EXT_LENGTH)
      {
         r[0]  = f_sqrt(f, k);
         first = result(f, id, 1);
         f->refs[first] = r[0];
         return;
      }
      k = f_unary(f, MXW_MUFU_RSQ, k);
      for (i = 0; i < n; i++)
         r[i] = f_mul(f, get(f, w[0], i), k);
      first = result(f, id, n);
      for (i = 0; i < n; i++)
         f->refs[first + i] = r[i];
      return;
   }
   for (i = 0; i < 3; i++)
   {
      const uint32_t y = (i + 1) % 3;
      const uint32_t z = (i + 2) % 3;
      r[i] = f_add(f, f_mul(f, get(f, w[0], y), get(f, w[1], z)),
            f_neg(f_mul(f, get(f, w[1], y), get(f, w[0], z))));
   }
   first = result(f, id, 3);
   for (i = 0; i < 3; i++)
      f->refs[first + i] = r[i];
}

/* An instruction that makes a value: false where it is not one of these */
static bool expression(struct front *f, unsigned op, const uint32_t *w, uint32_t n)
{
   const uint32_t type = w[1];
   const uint32_t id   = w[2];
   uint32_t first, at, i, k, t;

   switch (op)
   {
      case OP_UNDEF:
      case OP_CONSTANT_NULL:
         first = result(f, id, f->ids[type].slots);
         for (i = 0; i < f->ids[type].slots; i++)
            f->refs[first + i] = f->ids[type].is_bool ? ref_bool(false) : imm_u(0);
         break;
      case OP_LOAD:
         if (f->ids[w[3]].kind == ID_TEXTURE)
         {
            const struct id tex = f->ids[w[3]];
            f->ids[id].kind    = ID_TEXTURE;
            f->ids[id].binding = tex.binding;
            f->ids[id].index   = tex.index;
            f->ids[id].n       = tex.n;
            f->ids[id].type    = type;
            return true;
         }
         else
         {
            const struct pointer p = pointer_of(f, w[3]);
            first = load(f, &p);
            f->ids[id].kind  = ID_REFS;
            f->ids[id].first = first;
            f->ids[id].n     = f->ids[type].slots;
         }
         break;
      case OP_IMAGE:
         f->ids[id].kind    = ID_TEXTURE;
         f->ids[id].binding = f->ids[w[3]].binding;
         f->ids[id].index   = f->ids[w[3]].index;
         f->ids[id].n       = f->ids[w[3]].n;
         break;
      case OP_ACCESS_CHAIN:
         access_chain(f, id, w[3], w + 4, n - 4);
         break;
      case OP_COMPOSITE_CONSTRUCT:
         first = result(f, id, f->ids[type].slots);
         at    = first;
         for (i = 3; i < n; i++)
            for (k = 0; k < f->ids[w[i]].n && at < first + f->ids[type].slots; k++)
               f->refs[at++] = get(f, w[i], k);
         if (at != first + f->ids[type].slots)
            mxw_fail(f->c, "a composite of too few parts", id);
         break;
      case OP_COMPOSITE_EXTRACT:
         at    = component_of(f, f->ids[w[3]].type, w + 4, n - 4, &t);
         first = result(f, id, f->ids[t].slots);
         for (i = 0; i < f->ids[t].slots; i++)
            f->refs[first + i] = get(f, w[3], at + i);
         break;
      case OP_COMPOSITE_INSERT:
         at    = component_of(f, type, w + 5, n - 5, &t);
         first = result(f, id, f->ids[type].slots);
         for (i = 0; i < f->ids[type].slots; i++)
            f->refs[first + i] = i >= at && i < at + f->ids[t].slots ? get(f, w[3], i - at) :
                  get(f, w[4], i);
         break;
      case OP_VECTOR_SHUFFLE:
         first = result(f, id, n - 5);
         for (i = 5; i < n; i++)
            f->refs[first + i - 5] = w[i] == 0xFFFFFFFFu ? imm_u(0) :
                  w[i] < f->ids[w[3]].n ? get(f, w[3], w[i]) : get(f, w[4], w[i] - f->ids[w[3]].n);
         break;
      case OP_VECTOR_EXTRACT_DYNAMIC:
      {
         struct mxw_ref r = get(f, w[3], 0);
         for (i = 1; i < f->ids[w[3]].n; i++)
         {
            const struct mxw_ref p = i_cmp(f, MXW_COND_EQ, false, get(f, w[4], 0), imm_u(i));
            r = f->ids[type].is_bool ? p_sel(f, p, get(f, w[3], i), r) :
                  sel(f, p, get(f, w[3], i), r);
         }
         first = result(f, id, 1);
         f->refs[first] = r;
         break;
      }
      case OP_DOT:
      {
         const struct mxw_ref r = dot(f, w[3], w[4], f->ids[w[3]].n);
         first = result(f, id, 1);
         f->refs[first] = r;
         break;
      }
      case OP_ANY:
      case OP_ALL:
      {
         struct mxw_ref r = get(f, w[3], 0);
         for (i = 1; i < f->ids[w[3]].n; i++)
            r = p_op(f, op == OP_ANY ? MXW_LOP_OR : MXW_LOP_AND, r, get(f, w[3], i));
         first = result(f, id, 1);
         f->refs[first] = r;
         break;
      }
      case OP_VECTOR_TIMES_SCALAR:
      case OP_MATRIX_TIMES_SCALAR:
         by_component(f, OP_F_MUL, false, type, id, w + 3, 2);
         break;
      case OP_VECTOR_TIMES_MATRIX:
      case OP_MATRIX_TIMES_VECTOR:
      {
         /* columns one after the other */
         const bool left     = op == OP_VECTOR_TIMES_MATRIX;
         const uint32_t m    = left ? w[4] : w[3];
         const uint32_t v    = left ? w[3] : w[4];
         const uint32_t rows = f->ids[f->ids[f->ids[m].type].elem].n;
         const uint32_t nv   = f->ids[v].n;
         struct mxw_ref r[4];
         for (i = 0; i < f->ids[type].slots && i < 4; i++)
         {
            r[i] = f_mul(f, get(f, m, left ? i * rows : i), get(f, v, 0));
            for (k = 1; k < nv; k++)
               r[i] = f_add(f, r[i], f_mul(f, get(f, m, left ? i * rows + k : k * rows + i),
                     get(f, v, k)));
         }
         first = result(f, id, f->ids[type].slots);
         for (i = 0; i < f->ids[type].slots && i < 4; i++)
            f->refs[first + i] = r[i];
         break;
      }
      case OP_SAMPLE_IMPLICIT:
      case OP_SAMPLE_EXPLICIT:
         texture(f, MXW_TEX, id, w + 3, n - 3);
         break;
      case OP_IMAGE_FETCH:
         texture(f, MXW_TLD, id, w + 3, n - 3);
         break;
      case OP_QUERY_SIZE_LOD:
      case OP_QUERY_SIZE:
      case OP_QUERY_LEVELS:
      {
         struct mxw_ref r[3];
         const struct mxw_ref lod = op == OP_QUERY_SIZE_LOD ? get(f, w[4], 0) : imm_u(0);
         const uint32_t slots     = f->ids[type].slots;
         for (i = 0; i < slots && i < 3; i++)
            r[i] = texture_query(f, w[3], lod, op == OP_QUERY_LEVELS ? 3 : i);
         first = result(f, id, slots);
         for (i = 0; i < slots && i < 3; i++)
            f->refs[first + i] = r[i];
         break;
      }
      case OP_EXT_INST:
         if (w[3] != f->ext)
            mxw_fail(f->c, "an instruction set that is not known", w[3]);
         if (w[4] == EXT_LENGTH || w[4] == EXT_CROSS || w[4] == EXT_NORMALIZE)
            geometric(f, w[4], id, w + 5);
         else
            by_component(f, w[4], true, type, id, w + 5, n - 5);
         break;
      case OP_ATOMIC_EXCHANGE:
      case OP_ATOMIC_I_ADD:
      case OP_ATOMIC_S_MIN:
      case OP_ATOMIC_U_MIN:
      case OP_ATOMIC_S_MAX:
      case OP_ATOMIC_U_MAX:
      case OP_ATOMIC_AND:
      case OP_ATOMIC_OR:
      case OP_ATOMIC_XOR:
         atomic(f, op, id, w + 3);
         break;
      default:
         if (op < OP_CONVERT_F_TO_U || op > OP_DPDY_COARSE)
            return false;
         by_component(f, op, false, type, id, w + 3, n - 3);
         break;
   }
   f->ids[id].type = type;
   return true;
}

/* ---- control flow ---- */

static uint32_t new_region(struct front *f, unsigned kind, uint32_t parent, uint32_t merge)
{
   struct mxw_ctx *c = f->c;
   if (c->nregions >= c->cap_regions)
      c->regions = (struct mxw_region*)mxw_grow(c, c->regions, c->nregions, &c->cap_regions,
            sizeof(*c->regions));
   memset(&c->regions[c->nregions], 0, sizeof(c->regions[0]));
   c->regions[c->nregions].kind   = (uint8_t)kind;
   c->regions[c->nregions].parent = parent;
   c->regions[c->nregions].merge  = merge;
   return c->nregions++;
}

static uint32_t label_block(struct front *f, uint32_t label)
{
   if (label >= f->nids)
      mxw_fail(f->c, "a label that is none", label);
   if (!f->ids[label].block)
   {
      const uint32_t b = mxw_new_block(f->c);
      f->ids[label].block = b;
   }
   return f->ids[label].block;
}

/* The program's way from the block being written to another, in region unless
 * it is in one already */
static void go(struct front *f, uint32_t to, uint32_t region)
{
   struct mxw_ctx *c = f->c;
   if (c->blocks[to].region == 0xFFFFFFFFu)
      c->blocks[to].region = region;
   if (c->blocks[to].visited && (!c->blocks[to].loop || c->blocks[to].sealed))
      mxw_fail(c, "a branch back that is no loop's", to);
   mxw_add_edge(c, f->cur, to);
}

static void enter_block(struct front *f, uint32_t b)
{
   struct mxw_ctx *c = f->c;
   uint32_t e        = c->blocks[b].preds;
   uint32_t idom;
   c->blocks[b].visited = true;
   if (c->norder >= c->cap_order)
      c->order = (uint32_t*)mxw_grow(c, c->order, c->norder, &c->cap_order, sizeof(*c->order));
   c->order[c->norder++] = b;
   c->blocks[b].sealed   = !c->blocks[b].loop;
   if (e)
   {
      idom = c->edges[e].block;
      for (e = c->edges[e].next; e; e = c->edges[e].next)
      {
         uint32_t o = c->edges[e].block;
         while (o != idom)
         {
            if (c->blocks[o].depth >= c->blocks[idom].depth)
               o = c->blocks[o].idom;
            else
               idom = c->blocks[idom].idom;
         }
      }
      c->blocks[b].idom  = idom;
      c->blocks[b].depth = c->blocks[idom].depth + 1;
   }
   f->cur = b;
}

static void branch(struct front *f, const uint32_t *w, uint32_t n, unsigned op,
      uint32_t merge_label)
{
   struct mxw_ctx *c     = f->c;
   const uint32_t cur    = f->cur;
   const uint32_t region = c->blocks[cur].region;
   uint32_t inner        = region;
   struct mxw_ref cond;

   if (op == OP_BRANCH)
   {
      const uint32_t to = label_block(f, w[1]);
      go(f, to, region);
      c->blocks[cur].term    = MXW_TERM_JUMP;
      c->blocks[cur].succ[0] = to;
      if (c->blocks[to].visited)
         seal(f, to);
      return;
   }
   cond = get(f, w[1], 0);
   if (merge_label)
   {
      const uint32_t merge = label_block(f, merge_label);
      if (c->blocks[merge].region == 0xFFFFFFFFu)
         c->blocks[merge].region = region;
      if (op == OP_SWITCH || cond.kind != MXW_REF_BOOL)
      {
         inner = new_region(f, op == OP_SWITCH ? MXW_REGION_BREAK : MXW_REGION_SELECT, region,
               merge);
         c->blocks[cur].opens = inner;
      }
   }
   if (op == OP_BRANCH_CONDITIONAL)
   {
      const uint32_t yes = label_block(f, w[2]);
      const uint32_t no  = label_block(f, w[3]);
      if (cond.kind == MXW_REF_BOOL || yes == no)
      {
         const uint32_t to = cond.kind != MXW_REF_BOOL || cond.v ? yes : no;
         go(f, to, inner);
         c->blocks[cur].term    = MXW_TERM_JUMP;
         c->blocks[cur].succ[0] = to;
         if (c->blocks[to].visited)
            seal(f, to);
         return;
      }
      go(f, yes, inner);
      go(f, no, inner);
      c->blocks[cur].term    = MXW_TERM_COND;
      c->blocks[cur].cond    = cond;
      c->blocks[cur].succ[0] = yes;
      c->blocks[cur].succ[1] = no;
      if (c->blocks[yes].visited)
         seal(f, yes);
      if (c->blocks[no].visited)
         seal(f, no);
   }
   else
   {
      const uint32_t other = label_block(f, w[2]);
      uint32_t first       = c->ncases;
      uint32_t i, k;
      if (is_imm(cond))
      {
         uint32_t to = other;
         for (i = 3; i + 1 < n; i += 2)
            if (w[i] == cond.v)
               to = label_block(f, w[i + 1]);
         go(f, to, inner);
         c->blocks[cur].term    = MXW_TERM_JUMP;
         c->blocks[cur].succ[0] = to;
         return;
      }
      go(f, other, inner);
      for (i = 3; i + 1 < n; i += 2)
      {
         const uint32_t to = label_block(f, w[i + 1]);
         bool had          = to == other;
         for (k = first; k < c->ncases; k++)
            had = had || c->cases[k].block == to;
         if (!had)
            go(f, to, inner);
         if (c->ncases >= c->cap_cases)
            c->cases = (struct mxw_case*)mxw_grow(c, c->cases, c->ncases, &c->cap_cases,
                  sizeof(*c->cases));
         c->cases[c->ncases].value = w[i];
         c->cases[c->ncases].block = to;
         c->ncases++;
      }
      c->blocks[cur].term    = MXW_TERM_SWITCH;
      c->blocks[cur].cond    = cond;
      c->blocks[cur].succ[0] = other;
      c->blocks[cur].cases   = first;
      c->blocks[cur].ncases  = c->ncases - first;
   }
}

static void spirv_phi(struct front *f, uint32_t type, uint32_t id, const uint32_t *w, uint32_t n)
{
   struct mxw_ctx *c    = f->c;
   const uint32_t slots = f->ids[type].slots;
   const uint32_t slot  = new_slots(f, slots);
   const uint32_t cur   = f->cur;
   uint32_t first, i, k;
   if (!c->blocks[cur].sealed)
      mxw_fail(c, "a phi in a loop's header", id);
   mark_bools(f, type, slot);
   /* through a variable: written where each way comes from, read here */
   for (i = 0; i + 1 < n; i += 2)
   {
      const uint32_t from = f->ids[w[i + 1]].end;
      if (!from)
         continue;  /* a way that is not taken */
      f->cur = from;
      for (k = 0; k < slots; k++)
         write_slot(f, slot + k, from, strip(f, get(f, w[i], k)));
      f->cur = cur;
   }
   first = push_refs(f, slots);
   for (k = 0; k < slots; k++)
   {
      const struct mxw_ref r = read_slot(f, slot + k, cur);
      f->refs[first + k] = r;
   }
   f->ids[id].kind  = ID_REFS;
   f->ids[id].type  = type;
   f->ids[id].first = first;
   f->ids[id].n     = slots;
}

static void call(struct front *f, uint32_t type, uint32_t id, const uint32_t *w, uint32_t n)
{
   struct mxw_ctx *c     = f->c;
   const uint32_t fn     = w[0];
   const uint32_t slots  = f->ids[type].slots;
   const uint32_t ret    = new_slots(f, slots);
   const uint32_t caller = f->cur;
   const uint32_t label  = f->cur_label;
   uint32_t at, k, b, region, first, body;

   if (f->ids[fn].kind != ID_FUNCTION)
      mxw_fail(c, "a call of what is no function", fn);
   if (++f->depth > 16)
      mxw_fail(c, "calls too deep", fn);
   mark_bools(f, type, ret);
   /* the parameters are the arguments */
   at = f->ids[fn].first;
   at += c->words[at] >> 16;
   for (k = 1; (c->words[at] & 0xFFFF) == OP_FUNCTION_PARAMETER; k++)
   {
      const uint32_t p = c->words[at + 2];
      if (k >= n)
         mxw_fail(c, "a call with too few arguments", fn);
      f->ids[p].kind    = f->ids[w[k]].kind;
      f->ids[p].first   = f->ids[w[k]].first;
      f->ids[p].n       = f->ids[w[k]].n;
      f->ids[p].type    = f->ids[w[k]].type;
      f->ids[p].binding = f->ids[w[k]].binding;
      f->ids[p].index   = f->ids[w[k]].index;
      at += c->words[at] >> 16;
   }
   /* the caller goes on in a block of its own past the function */
   b = mxw_new_block(c);
   c->blocks[b].region = c->blocks[caller].region;
   region = new_region(f, MXW_REGION_RETURN, c->blocks[caller].region, b);
   body   = mxw_new_block(c);
   c->blocks[body].region    = region;
   c->blocks[caller].opens   = region;
   c->blocks[caller].term    = MXW_TERM_JUMP;
   c->blocks[caller].succ[0] = body;
   mxw_add_edge(c, caller, body);
   enter_block(f, body);
   func_body(f, fn, b, ret, slots);
   f->depth--;
   if (!c->blocks[b].npreds)
      f->cur = 0;
   else
   {
      enter_block(f, b);
      first = push_refs(f, slots);
      for (k = 0; k < slots; k++)
      {
         const struct mxw_ref r = read_slot(f, ret + k, b);
         f->refs[first + k] = r;
      }
      f->ids[id].kind  = ID_REFS;
      f->ids[id].type  = type;
      f->ids[id].first = first;
      f->ids[id].n     = slots;
   }
   f->cur_label = label;
}

/* Everything between two labels, functions called on the way too */
static void func_body(struct front *f, uint32_t fn, uint32_t ret_block, uint32_t ret_first,
      uint32_t ret_slots)
{
   struct mxw_ctx *c   = f->c;
   const uint32_t *w   = c->words;
   uint32_t at         = f->ids[fn].first;
   uint32_t label      = 0;
   uint32_t merge      = 0;
   bool first_label    = true;
   uint32_t i;

   /* the labels are this call's own */
   for (i = at; (w[i] & 0xFFFF) != OP_FUNCTION_END; i += w[i] >> 16)
   {
      const unsigned op = w[i] & 0xFFFF;
      if (op == OP_LABEL)
      {
         label = w[i + 1];
         f->ids[label].block = 0;
         f->ids[label].end   = 0;
         f->ids[label].loop  = 0;
      }
      else if (op == OP_LOOP_MERGE)
         f->ids[label].loop = i;
   }
   for (; (w[at] & 0xFFFF) != OP_FUNCTION_END; at += w[at] >> 16)
   {
      const unsigned op = w[at] & 0xFFFF;
      const uint32_t n  = w[at] >> 16;
      const uint32_t *o = w + at;
      switch (op)
      {
         case OP_FUNCTION:
         case OP_FUNCTION_PARAMETER:
            continue;
         case OP_LABEL:
            f->cur_label = o[1];
            if (first_label)
            {
               f->ids[o[1]].block = f->cur;
               first_label = false;
            }
            else
            {
               const uint32_t b = f->ids[o[1]].block;
               f->cur = 0;
               if (!b || !c->blocks[b].npreds)
                  continue;
               if (f->ids[o[1]].loop)
               {
                  const uint32_t lm = f->ids[o[1]].loop;
                  const uint32_t mb = label_block(f, w[lm + 1]);
                  const uint32_t cb = label_block(f, w[lm + 2]);
                  const uint32_t rg = new_region(f, MXW_REGION_LOOP, c->blocks[b].region, mb);
                  c->regions[rg].cont = cb;
                  c->regions[rg].head = b;
                  if (c->blocks[mb].region == 0xFFFFFFFFu)
                     c->blocks[mb].region = c->blocks[b].region;
                  if (cb != b)
                     c->blocks[cb].region = rg;
                  c->blocks[b].region = rg;
                  c->blocks[b].loop   = rg;
               }
               enter_block(f, b);
            }
            continue;
         default:
            break;
      }
      if (!f->cur)
         continue;
      switch (op)
      {
         case OP_VARIABLE:
         {
            const uint32_t pt = f->ids[o[1]].elem;
            struct pointer p;
            memset(&p, 0, sizeof(p));
            p.storage = SC_FUNCTION;
            p.type    = pt;
            p.var     = o[2];
            i = new_slots(f, f->ids[pt].slots);
            f->ids[o[2]].slots = i;
            f->ids[o[2]].type  = o[1];
            mark_bools(f, pt, i);
            new_pointer(f, o[2], &p);
            if (n > 4)
               store(f, &p, o[4]);
            break;
         }
         case OP_STORE:
         {
            const struct pointer p = pointer_of(f, o[1]);
            store(f, &p, o[2]);
            break;
         }
         case OP_PHI:
            spirv_phi(f, o[1], o[2], o + 3, n - 3);
            break;
         case OP_FUNCTION_CALL:
            call(f, o[1], o[2], o + 3, n - 3);
            break;
         case OP_LOOP_MERGE:
            break;
         case OP_SELECTION_MERGE:
            merge = o[1];
            continue;
         case OP_BRANCH:
         case OP_BRANCH_CONDITIONAL:
         case OP_SWITCH:
            f->ids[f->cur_label].end = f->cur;
            branch(f, o, n, op, merge);
            f->cur = 0;
            break;
         case OP_KILL:
            c->kills = true;
            c->blocks[f->cur].term = MXW_TERM_KILL;
            f->cur = 0;
            break;
         case OP_UNREACHABLE:
            c->blocks[f->cur].term = MXW_TERM_END;
            f->cur = 0;
            break;
         case OP_RETURN:
         case OP_RETURN_VALUE:
            if (op == OP_RETURN_VALUE)
               for (i = 0; i < ret_slots; i++)
                  write_slot(f, ret_first + i, f->cur, strip(f, get(f, o[1], i)));
            c->blocks[f->cur].term    = MXW_TERM_JUMP;
            c->blocks[f->cur].succ[0] = ret_block;
            mxw_add_edge(c, f->cur, ret_block);
            f->cur = 0;
            break;
         default:
            if (n < 3 || !expression(f, op, o, n))
               mxw_fail(c, "an instruction that is not supported", op);
            break;
      }
      merge = 0;
   }
}

/* ---- the module ---- */

static uint32_t type_slots(const struct front *f, uint32_t type)
{
   if (type >= f->nids || f->ids[type].kind != ID_TYPE)
      mxw_fail(f->c, "a type that is none", type);
   return f->ids[type].slots;
}

static void member_decoration(struct front *f, const uint32_t *w, uint32_t n)
{
   struct member *m;
   if (f->ids[w[1]].kind != ID_TYPE || w[2] >= f->ids[w[1]].n)
      return;
   m = &f->members[f->ids[w[1]].first + w[2]];
   switch (w[3])
   {
      case DEC_OFFSET:         m->offset = n > 4 ? w[4] : 0; break;
      case DEC_MATRIX_STRIDE:  m->mat_stride = n > 4 ? w[4] : 0; break;
      case DEC_BUILTIN:        m->builtin = (uint16_t)(n > 4 ? w[4] : 0); break;
      case DEC_LOCATION:       m->location = n > 4 ? w[4] : 0; break;
      case DEC_FLAT:           m->flat = true; break;
      case DEC_CENTROID:
      case DEC_SAMPLE:         m->centroid = true; break;
      case DEC_NO_PERSPECTIVE: m->linear = true; break;
      default: break;
   }
}

static void decoration(struct front *f, const uint32_t *w, uint32_t n)
{
   struct id *d     = &f->ids[w[1]];
   const uint32_t v = n > 3 ? w[3] : 0;
   switch (w[2])
   {
      case DEC_ARRAY_STRIDE:   d->stride = v; break;
      case DEC_BUILTIN:        d->builtin = (uint16_t)v; break;
      case DEC_LOCATION:       d->location = v; break;
      case DEC_COMPONENT:      d->component = v; break;
      case DEC_INDEX:          d->index = v; break;
      case DEC_BINDING:        d->binding = v; break;
      case DEC_SET:            d->set = v; break;
      case DEC_FLAT:           d->flat = true; break;
      case DEC_CENTROID:
      case DEC_SAMPLE:         d->centroid = true; break;
      case DEC_NO_PERSPECTIVE: d->linear = true; break;
      default: break;
   }
}

static void type(struct front *f, unsigned op, const uint32_t *w, uint32_t n)
{
   struct id *t = &f->ids[w[1]];
   uint32_t i;
   t->kind = ID_TYPE;
   switch (op)
   {
      case OP_TYPE_VOID:  t->tkind = T_VOID; break;
      case OP_TYPE_BOOL:  t->tkind = T_BOOL; t->slots = 1; t->is_bool = true; break;
      case OP_TYPE_INT:
         t->tkind = w[3] ? T_INT : T_UINT;
         t->slots = 1;
         if (w[2] != 32)
            mxw_fail(f->c, "an integer that is not of 32 bits", w[2]);
         break;
      case OP_TYPE_FLOAT:
         t->tkind = T_FLOAT;
         t->slots = 1;
         if (w[2] != 32)
            mxw_fail(f->c, "a float that is not of 32 bits", w[2]);
         break;
      case OP_TYPE_VECTOR:
      case OP_TYPE_MATRIX:
         t->tkind   = op == OP_TYPE_VECTOR ? T_VECTOR : T_MATRIX;
         t->elem    = w[2];
         t->n       = w[3];
         t->slots   = w[3] * type_slots(f, w[2]);
         t->is_bool = f->ids[w[2]].is_bool;
         break;
      case OP_TYPE_ARRAY:
         t->tkind   = T_ARRAY;
         t->elem    = w[2];
         t->n       = get(f, w[3], 0).v;
         t->slots   = t->n * type_slots(f, w[2]);
         t->is_bool = f->ids[w[2]].is_bool;
         break;
      case OP_TYPE_RUNTIME_ARRAY:
         t->tkind = T_RUNTIME;
         t->elem  = w[2];
         t->n     = 0xFFFFFFFFu;
         break;
      case OP_TYPE_STRUCT:
         t->tkind = T_STRUCT;
         t->n     = n - 2;
         t->first = f->nmembers;
         for (i = 0; i < n - 2; i++)
         {
            struct member *m;
            if (f->nmembers >= f->cap_members)
               f->members = (struct member*)mxw_grow(f->c, f->members, f->nmembers,
                     &f->cap_members, sizeof(*f->members));
            m = &f->members[f->nmembers++];
            memset(m, 0, sizeof(*m));
            m->type     = w[2 + i];
            m->builtin  = BI_NONE;
            m->location = 0xFFFFFFFFu;
            m->slot     = t->slots;
            t->slots   += type_slots(f, w[2 + i]);
         }
         break;
      case OP_TYPE_IMAGE:
         t->tkind   = T_IMAGE;
         t->buffer  = w[3] == 5;
         t->arrayed = w[5] == 1;
         if ((w[3] != 1 && w[3] != 5) || w[6] || w[4])
            mxw_fail(f->c, "an image type that is not supported", w[3]);
         break;
      case OP_TYPE_SAMPLED_IMAGE:
         t->tkind   = T_IMAGE;
         t->buffer  = f->ids[w[2]].buffer;
         t->arrayed = f->ids[w[2]].arrayed;
         break;
      case OP_TYPE_POINTER:
         t->tkind = T_POINTER;
         t->elem  = w[3];
         t->n     = w[2];
         break;
      default:
         t->tkind = T_FUNCTION;
         break;
   }
}

static void global_variable(struct front *f, const uint32_t *w)
{
   const uint32_t id = w[2];
   const uint32_t pt = f->ids[w[1]].elem;
   uint32_t storage  = w[3];
   struct pointer p;

   f->ids[id].type = w[1];
   if (storage == SC_UNIFORM_CONSTANT)
   {
      if (f->ids[id].set != 1 || f->ids[id].binding >= 32)
         mxw_fail(f->c, "a texture out of its set", f->ids[id].binding);
      f->ids[id].kind = ID_TEXTURE;
      f->ids[id].type = pt;
      return;
   }
   if (storage == SC_UNIFORM && f->ids[id].set == 2)
      storage = SC_STORAGE_BUFFER;
   memset(&p, 0, sizeof(p));
   p.storage = storage;
   p.type    = pt;
   p.var     = id;
   if (in_buffer(storage))
   {
      if (f->ids[id].binding >= 16 || f->ids[id].set != (storage == SC_UNIFORM ? 0u : 2u))
         mxw_fail(f->c, "a buffer out of its set", f->ids[id].binding);
   }
   else if (storage == SC_OUTPUT || storage == SC_PRIVATE)
   {
      f->ids[id].slots = new_slots(f, f->ids[pt].slots);
      mark_bools(f, pt, f->ids[id].slots);
   }
   else if (storage != SC_INPUT)
      mxw_fail(f->c, "a storage class that is not supported", storage);
   new_pointer(f, id, &p);
}

/* Whether a scalar was ever stored to: outputs that were not have no value */
static bool slot_written(const struct front *f, uint32_t slot)
{
   uint32_t i;
   for (i = 0; i < f->cap_defs; i++)
      if (f->defs[i].slot == slot + 1)
         return true;
   return false;
}

static void put_output(struct front *f, unsigned op, uint32_t at, struct mxw_ref v)
{
   struct mxw_irins t;
   tmpl_init(&t, op, op == MXW_AST ? ref_none() : v, op == MXW_AST ? v : ref_none());
   t.imm = at;
   emit(f, &t, 0, false, false);
}

/* What the program leaves, in its last block */
static void outputs(struct front *f)
{
   struct mxw_ctx *c     = f->c;
   const uint32_t *w     = c->words;
   const uint32_t words  = w[f->entry_words] >> 16;
   struct mxw_ref depth  = ref_none();
   struct mxw_ref color[8];
   uint32_t i, k;
   bool written[2];

   written[0] = written[1] = false;
   for (i = 0; i < 8; i++)
      color[i] = imm_u(0);
   i = f->entry_words + 3;
   while (i < f->entry_words + words)  /* past the name */
   {
      const uint32_t v = w[i++];
      if (!(v & 0xFF) || !(v & 0xFF00) || !(v & 0xFF0000) || !(v & 0xFF000000u))
         break;
   }
   for (; i < f->entry_words + words; i++)
   {
      const uint32_t var = w[i];
      const uint32_t pt  = f->ids[f->ids[var].type].elem;
      struct pointer p;
      if (f->ids[var].kind != ID_POINTER)
         continue;
      p = pointer_of(f, var);
      if (p.storage != SC_OUTPUT)
         continue;
      for (k = 0; k < f->ids[pt].slots; k++)
      {
         const uint32_t slot = f->ids[var].slots + k;
         struct io io        = io_of(f, var);
         uint32_t comp       = locate(f, pt, k, &io) + f->ids[var].component;
         struct mxw_ref v;
         if (!slot_written(f, slot))
            continue;
         v = read_slot(f, slot, f->cur);
         if (c->fragment)
         {
            const uint32_t target = io.location + f->ids[var].index;
            if (io.builtin == BI_FRAG_DEPTH)
            {
               depth        = v;
               c->depth_out = true;
            }
            else if (io.builtin != BI_NONE || target > 1)
               mxw_fail(c, "an output that is not supported", var);
            else
            {
               color[target * 4 + comp] = v;
               written[target]          = true;
            }
            continue;
         }
         if (io.builtin == BI_NONE)
         {
            comp += io.location * 4;
            if (comp >= 128)
               mxw_fail(c, "a varying out of range", comp);
            c->omap[comp / 8] |= (uint8_t)(1u << (comp & 7));
            comp = ATTR_GENERIC + 4 * comp;
         }
         else
         {
            comp = io.builtin == BI_POSITION ? ATTR_POSITION + 4 * comp :
                  io.builtin == BI_POINT_SIZE ? ATTR_POINT_SIZE :
                  io.builtin == BI_CLIP_DISTANCE ? ATTR_CLIP + 4 * comp :
                  io.builtin == BI_LAYER ? ATTR_LAYER : 0;
            if (!comp)
               mxw_fail(c, "a builtin output that is not supported", io.builtin);
            mark_system(c, comp, true);
         }
         put_output(f, MXW_AST, comp, v);
      }
   }
   if (!c->fragment)
      return;
   /* a stage that writes nothing still has a first colour, to run at all */
   c->colors = (written[0] || (!written[1] && !c->depth_out) ? 1u : 0) | (written[1] ? 2u : 0);
   k = 0;
   for (i = 0; i < 2; i++)
      if ((c->colors >> i) & 1)
      {
         uint32_t n;
         for (n = 0; n < 4; n++)
            put_output(f, MXW_IR_OUT, k++, color[i * 4 + n]);
      }
   if (c->depth_out)
      put_output(f, MXW_IR_OUT, k + 1, depth);  /* past the sample mask's place */
}

void mxw_front(struct mxw_ctx *c)
{
   const uint32_t *w = c->words;
   struct front *f   = (struct front*)mxw_alloc(c, sizeof(*f));
   uint32_t at, i, last;

   if (c->nwords < 5 || w[0] != 0x07230203u || w[3] > 0x100000u)
      mxw_fail(c, "not SPIR-V", 0);
   for (at = 5; at < c->nwords; at += w[at] >> 16)
      if (!(w[at] >> 16) || (w[at] >> 16) > c->nwords - at)
         mxw_fail(c, "an instruction past the end", at);
   f->c        = c;
   f->nids     = w[3];
   f->ids      = (struct id*)mxw_alloc(c, f->nids * sizeof(*f->ids));
   f->cap_defs = 8192;
   f->defs     = (struct def*)mxw_alloc(c, f->cap_defs * sizeof(*f->defs));
   f->cap_cse  = 16384;
   f->cse      = (uint32_t*)mxw_alloc(c, f->cap_cse * sizeof(*f->cse));
   f->fwd      = (struct mxw_ref*)mxw_alloc(c, 2048 * sizeof(*f->fwd));
   f->cap_fwd  = 2048;
   f->nptrs    = 0;
   for (i = 0; i < f->nids; i++)
   {
      f->ids[i].builtin  = BI_NONE;
      f->ids[i].location = 0xFFFFFFFFu;
   }

   for (at = 5; at < c->nwords; at += w[at] >> 16)
   {
      const unsigned op = w[at] & 0xFFFF;
      const uint32_t n  = w[at] >> 16;
      const uint32_t *o = w + at;
      if (op == OP_FUNCTION)
      {
         f->ids[o[2]].kind  = ID_FUNCTION;
         f->ids[o[2]].first = at;
         while ((w[at] & 0xFFFF) != OP_FUNCTION_END)
         {
            at += w[at] >> 16;
            if (at >= c->nwords)
               mxw_fail(c, "a function without an end", o[2]);
         }
      }
      else if (op >= OP_TYPE_VOID && op <= OP_TYPE_FUNCTION)
         type(f, op, o, n);
      else switch (op)
      {
         case OP_EXT_INST_IMPORT:
            f->ext = o[1];
            break;
         case OP_ENTRY_POINT:
            if (o[1] != 0 && o[1] != 4)
               mxw_fail(c, "a stage that is not supported", o[1]);
            c->fragment    = o[1] == 4;
            f->entry_fn    = o[2];
            f->entry_words = at;
            break;
         case OP_EXECUTION_MODE:
            if (o[2] == 9)
               c->early_z = true;
            break;
         case OP_DECORATE:
            decoration(f, o, n);
            break;
         case OP_CONSTANT_TRUE:
         case OP_CONSTANT_FALSE:
            f->ids[o[2]].type = o[1];
            i = result(f, o[2], 1);
            f->refs[i] = ref_bool(op == OP_CONSTANT_TRUE);
            break;
         case OP_CONSTANT:
            f->ids[o[2]].type = o[1];
            i = result(f, o[2], 1);
            f->refs[i] = imm_u(o[3]);
            break;
         case OP_CONSTANT_COMPOSITE:
         case OP_CONSTANT_NULL:
            expression(f, op == OP_CONSTANT_NULL ? OP_CONSTANT_NULL : OP_COMPOSITE_CONSTRUCT, o,
                  n);
            break;
         default:
            break;
      }
   }
   /* the members' decorations come before their types, and are read after */
   for (at = 5; at < c->nwords; at += w[at] >> 16)
      if ((w[at] & 0xFFFF) == OP_MEMBER_DECORATE)
         member_decoration(f, w + at, w[at] >> 16);
   for (at = 5; at < c->nwords && (w[at] & 0xFFFF) != OP_FUNCTION; at += w[at] >> 16)
      if ((w[at] & 0xFFFF) == OP_VARIABLE)
         global_variable(f, w + at);

   if (f->ids[f->entry_fn].kind != ID_FUNCTION)
      mxw_fail(c, "no entry point", f->entry_fn);
   f->entry = mxw_new_block(c);
   c->blocks[f->entry].region = 0;
   enter_block(f, f->entry);
   last = mxw_new_block(c);
   c->blocks[last].region = 0;
   i = new_region(f, MXW_REGION_RETURN, 0, last);
   c->blocks[f->entry].term  = MXW_TERM_JUMP;
   c->blocks[f->entry].opens = i;
   at = mxw_new_block(c);
   c->blocks[at].region = i;
   c->blocks[f->entry].succ[0] = at;
   mxw_add_edge(c, f->entry, at);
   enter_block(f, at);
   func_body(f, f->entry_fn, last, 0, 0);
   if (c->blocks[last].npreds)
   {
      enter_block(f, last);
      outputs(f);
      c->blocks[last].term = MXW_TERM_END;
   }
   else if (c->fragment)
      c->colors = 1;

   /* the values that others came to stand for */
   for (i = 1; i < c->nins; i++)
   {
      unsigned k;
      for (k = 0; k < c->ins[i].ns; k++)
         c->ins[i].s[k] = resolve(f, c->ins[i].s[k]);
   }
   for (i = 0; i < c->nargs; i++)
      c->args[i] = resolve(f, c->args[i]);
   for (i = 1; i < c->nblocks; i++)
      c->blocks[i].cond = resolve(f, c->blocks[i].cond);
}
