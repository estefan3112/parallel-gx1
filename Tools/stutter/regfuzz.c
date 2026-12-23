/* regfuzz: writes a GameCube program (.dol) of random straight-line cases,
 * to check which registers the recompiler keeps, flushes, discards and
 * saves around calls. Each case loads every register, runs a few dozen
 * random instructions over them (integer, carry, condition register,
 * floating point, paired single, quantized and multiple loads and stores,
 * hardware registers at known and at unknown addresses, the gather pipe,
 * short forward branches, system calls), and saves every register to a log
 * in RAM.
 *
 *    regfuzz <out.dol> [seed]
 *    regfuzz -c <ram a> <ram b>
 *
 * The second form compares the logs of two runs and names the registers
 * that differ in the first case that does. regfuzz.sh runs the program on the recompiler
 * and on the interpreter and compares.
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int u32;

#define LOAD_ADDRESS 0x80003100u
#define DATA_ADDRESS 0x80700000u
#define LOG_ADDRESS 0x80800000u
#define MARKER 0x600df00du
#define CASES 500u

/* what a case saves: r0-r29, CR, XER, CTR, LR, then both halves of each
 * paired single */
#define LOG_FPRS 0x90u
#define LOG_SIZE 0x290u

/* The data, by offset from r31. What one kind of store writes is only read
 * back as that kind, so no floating point case starts from arbitrary bits. */
#define INTS 0x0000u    /* integer loads and stores, 4 KiB */
#define DOUBLES 0x1000u /* lfd, stfd */
#define SINGLES 0x1400u /* lfs, stfs, psq_l and psq_st as singles */
#define QUANTS 0x1800u  /* psq_l and psq_st, quantized */
#define SPILL 0x1c00u   /* stmw and lmw */
#define ADDRS 0x1e00u   /* hardware register addresses */
#define GPRS 0x2000u    /* what the cases load: 16 sets of r0-r29 */
#define FPRS 0x2800u    /* and of f0-f31, as doubles: 4 sets */
#define DATA_SIZE 0x2c00u

#define MMIO_REVISION 0xcc00302cu /* reads as a constant */
#define MMIO_VOLUME 0xcc006c04u   /* keeps what is written */
#define GATHER_PIPE 0xcc008000u

static u32 code[0x80000];
static u32 ncode;
static u32 data[DATA_SIZE / 4u];
static u32 state;

static u32 rnd(u32 n)
{
   state ^= state << 13;
   state ^= state >> 17;
   state ^= state << 5;
   return (state >> 3) % n;
}

static u32 rnd32(void)
{
   u32 hi = rnd(0x10000u);
   return (hi << 16) | rnd(0x10000u);
}

static void emit(u32 insn)
{
   if (ncode < sizeof(code) / sizeof(code[0]))
      code[ncode++] = insn;
   else
   {
      fprintf(stderr, "regfuzz: program too long\n");
      exit(1);
   }
}

static u32 d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu);
}

static u32 x_form(u32 op, u32 rt, u32 ra, u32 rb, u32 xo, u32 rc)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc;
}

static u32 a_form(u32 op, u32 d, u32 a, u32 b, u32 c, u32 xo)
{
   return (op << 26) | (d << 21) | (a << 16) | (b << 11) | (c << 6) | (xo << 1);
}

static u32 spr_field(u32 spr)
{
   return ((spr & 0x1fu) << 16) | ((spr >> 5) << 11);
}

static void mtspr(u32 spr, u32 rs)
{
   emit((31u << 26) | (rs << 21) | spr_field(spr) | (467u << 1));
}

static void mfspr(u32 rd, u32 spr)
{
   emit((31u << 26) | (rd << 21) | spr_field(spr) | (339u << 1));
}

static void li32(u32 rd, u32 v)
{
   emit(d_form(15, rd, 0, v >> 16)); /* lis */
   emit(d_form(24, rd, rd, v));      /* ori */
}

#define XER 1u
#define LR 8u
#define CTR 9u
#define GQR0 912u
#define HID2 920u

/* r30 (the log) and r31 (the data) are the program's own */
static u32 gpr(void) { return rnd(30); }
static u32 base(void) { return 1u + rnd(28); }
static u32 fpr(void) { return rnd(32); }

static u32 gpr_but(u32 a, u32 b)
{
   u32 r;
   do
      r = gpr();
   while (r == a || r == b);
   return r;
}

/* a condition bit that is not a field's SO: the recompiler sets SO from the
 * sign of a result, not from XER, and no program here looks at it */
static u32 crbit(void)
{
   const u32 bit = rnd(24);
   return bit + bit / 3u;
}

/* the condition register into r, without its SO bits; t is overwritten */
static void read_cr(u32 r, u32 t)
{
   li32(t, 0xeeeeeeeeu);
   emit((31u << 26) | (r << 21) | (19u << 1));   /* mfcr */
   emit(x_form(31, r, r, t, 28, 0));             /* and */
}

/* rlwinm r, r, 0, 20, 28: an index within the integers */
static void index_into_ints(u32 r)
{
   emit((21u << 26) | (r << 21) | (r << 16) | (20u << 6) | (28u << 1));
}

/* Operands are drawn one by one into variables: C leaves the order of a
 * call's arguments open, and a seed is to mean one program everywhere. */
static void integer(void)
{
   static const u32 xo_arith[]  = {266, 10, 138, 40, 8, 136, 235, 75, 11, 459, 491};
   static const u32 xo_unary[]  = {202, 234, 200, 232, 104};
   static const u32 xo_logic[]  = {28, 60, 444, 412, 124, 476, 316, 284, 24, 536, 792};
   static const u32 xo_extend[] = {954, 922, 26};
   static const u32 op_imm[]    = {14, 15, 12, 13, 8, 7, 24, 25, 26, 27, 28, 29};
   const u32 kind = rnd(8);
   const u32 d    = gpr();
   const u32 a    = gpr();
   const u32 b    = gpr();
   const u32 rc   = rnd(2);
   const u32 x    = rnd(0x10000);

   switch (kind)
   {
   case 0:
   case 1: emit(d_form(op_imm[rnd(12)], d, a, x)); break;
   case 2: emit(x_form(31, d, a, b, xo_arith[x % 11u], rc)); break;
   case 3: emit(x_form(31, d, a, 0, xo_unary[x % 5u], rc)); break;
   case 4: emit(x_form(31, d, a, b, xo_logic[x % 11u], rc)); break;
   case 5: emit(x_form(31, d, a, 0, xo_extend[x % 3u], rc)); break;
   case 6: emit(x_form(31, d, a, x % 32u, 824, rc)); break; /* srawi */
   default:
   {
      /* rlwimi, rlwinm, rlwnm; the last takes its shift from a register */
      static const u32 op[] = {20, 21, 23};
      const u32 which = rnd(3);
      emit((op[which] << 26) | (d << 21) | (a << 16) | ((which == 2 ? b : x % 32u) << 11) |
           (((x >> 5) % 32u) << 6) | (((x >> 10) % 32u) << 1) | rc);
      break;
   }
   }
}

static void condition(void)
{
   static const u32 xo_cr[] = {257, 129, 289, 225, 33, 449, 417, 193};
   const u32 kind = rnd(8);
   const u32 a    = gpr();
   const u32 b    = gpr();
   const u32 crf  = rnd(8) << 2;
   const u32 x    = rnd(0x10000);

   switch (kind)
   {
   case 0: emit(x_form(31, crf, a, b, 0, 0)); break;                      /* cmpw */
   case 1: emit(x_form(31, crf, a, b, 32, 0)); break;                     /* cmplw */
   case 2: emit(d_form(10u + rnd(2), crf, a, x)); break;                  /* cmpwi, cmplwi */
   case 3:
   {
      const u32 bit_a = crbit();
      const u32 bit_b = crbit();
      emit(x_form(19, crbit(), bit_a, bit_b, xo_cr[x % 8u], 0));
      break;
   }
   case 4: emit(x_form(19, crf, (x % 8u) << 2, 0, 0, 0)); break;          /* mcrf */
   case 5: read_cr(a, gpr_but(a, a)); break;
   case 6: emit((31u << 26) | (a << 21) | ((x & 255u) << 12) | (144u << 1)); break; /* mtcrf */
   default:
      if (x & 1u)
         mfspr(a, (x & 2u) ? XER : CTR);
      else
         mtspr(CTR, a);
      break;
   }
}

static void memory(void)
{
   static const u32 op_load[]   = {32, 34, 40, 42};
   static const u32 op_store[]  = {36, 38, 44};
   static const u32 xo_load[]   = {23, 87, 279, 343, 534, 790};
   static const u32 xo_store[]  = {151, 215, 407, 662, 918};
   static const u32 xo_update[] = {55, 119, 311, 375, 183, 247, 439};
   const u32 kind = rnd(7);
   const u32 a    = base();
   const u32 b    = gpr_but(a, a);
   const u32 c    = gpr_but(a, b);
   const u32 x    = rnd(0x10000);
   const u32 word = (x % 0x3f0u) * 4u;

   switch (kind)
   {
   case 0: emit(d_form(op_load[rnd(4)], b, 31, INTS + word)); break;
   case 1: emit(d_form(op_store[rnd(3)], b, 31, INTS + word)); break;
   case 2:
      index_into_ints(a);
      emit(x_form(31, (x & 1u) ? a : b, 31, a, xo_load[rnd(6)], 0));
      break;
   case 3:
      index_into_ints(a);
      emit(x_form(31, (x & 1u) ? a : b, 31, a, xo_store[rnd(5)], 0));
      break;
   case 4: /* the update forms, whose address register is another one */
      emit(d_form(14, a, 31, INTS + 0x100u + (x % 0x300u) * 4u));
      if (rnd(2))
      {
         const u32 op = rnd(2) ? op_load[rnd(4)] : op_store[rnd(3)];
         emit(d_form(op + 1u, b, a, (rnd(32) - 16u) * 4u));
      }
      else
      {
         emit(d_form(14, c, 0, rnd(32) * 4u));
         emit(x_form(31, b, a, c, xo_update[rnd(7)], 0));
      }
      break;
   case 5: /* dcbz */
      index_into_ints(a);
      emit(x_form(31, 0, 31, a, 1014, 0));
      break;
   default: /* stmw, something else, and the same registers back */
   {
      const u32 first = a + 1u + x % (29u - a);
      emit(d_form(47, first, 31, SPILL));
      if (rnd(2))
         integer();
      emit(d_form(14, a, 31, SPILL - 0x40u));
      emit(d_form(46, first, a, 0x40));
      break;
   }
   }
}

/* hardware registers: at an address the block sets, so known when it is
 * compiled, or one it loads, so not */
static void hardware(void)
{
   const u32 kind = rnd(7);
   const u32 a    = base();
   const u32 b    = gpr_but(a, a);
   const u32 c    = gpr();

   switch (kind)
   {
   case 0:
      li32(a, MMIO_REVISION);
      emit(d_form(32, b, a, 0));
      break;
   case 1:
      emit(d_form(32, a, 31, ADDRS));
      emit(d_form(32, b, a, 0));
      break;
   case 2:
      li32(a, MMIO_VOLUME);
      emit(d_form(36, b, a, 0));
      emit(d_form(32, c, a, 0));
      break;
   case 3:
      emit(d_form(32, a, 31, ADDRS + 4u));
      emit(d_form(36, b, a, 0));
      emit(d_form(32, c, a, 0));
      break;
   case 4: /* swapped before the store */
      li32(a, MMIO_VOLUME);
      emit(x_form(31, b, 0, a, 662, 0)); /* stwbrx */
      emit(x_form(31, c, 0, a, 534, 0)); /* lwbrx */
      break;
   case 5:
      emit(d_form(14, b, 0, 0));
      li32(a, GATHER_PIPE);
      emit(d_form(36, b, a, 0));
      break;
   default:
      emit(d_form(14, b, 0, 0));
      emit(d_form(32, a, 31, ADDRS + 8u));
      emit(d_form(38, b, a, 0));
      break;
   }
}

/* ps_merge00 d, d, b: what a double result leaves in ps1 is not defined */
static void define_ps1(u32 d, u32 b)
{
   emit(x_form(4, d, d, b, 528, 0));
}

static void floating(void)
{
   static const u32 xo_merge[] = {528, 560, 592, 624};
   static const u32 xo_move[]  = {72, 40, 264, 136};
   static const u32 ops[]      = {63, 59, 4};
   const u32 kind = rnd(9);
   const u32 op   = ops[rnd(3)];
   const u32 d    = fpr();
   const u32 a    = fpr();
   const u32 b    = fpr();
   const u32 c    = fpr();
   const u32 x    = rnd(0x100);

   switch (kind)
   {
   case 0: emit(a_form(op, d, a, b, 0, 20u + x % 2u)); break;             /* sub, add */
   case 1: emit(a_form(op, d, a, 0, c, 25)); break;                       /* mul */
   case 2: emit(a_form(op, d, a, b, c, 28u + x % 4u)); break;             /* madd and so on */
   case 3: emit(x_form((x & 4u) ? 63 : 4, d, 0, b, xo_move[x % 4u], 0)); break;
   case 4: emit(x_form(4, d, a, b, xo_merge[x % 4u], 0)); break;
   case 5: emit(a_form(4, d, a, b, c, 10u + x % 6u)); break;              /* sums, muls, madds */
   case 6: emit(a_form((x & 1u) ? 63 : 4, d, a, b, c, 23)); break;        /* sel */
   case 7: emit(x_form(63, d, 0, b, 12, 0)); break;                       /* frsp */
   default: emit(x_form(63, (d & 7u) << 2, a, b, (x & 1u) * 32u, 0)); return; /* fcmpu, fcmpo */
   }
   if (code[ncode - 1] >> 26 == 63)
      define_ps1(d, a);
}

static void floating_memory(void)
{
   const u32 kind = rnd(10);
   const u32 f    = fpr();
   const u32 a    = base();
   const u32 slot = rnd(0x7f);
   const u32 load = rnd(2);
   const u32 one  = rnd(2) << 15;
   const u32 gqr  = (1u + rnd(4)) << 12;

   switch (kind)
   {
   case 0:
   case 1:
      emit(d_form(load ? 50 : 54, f, 31, DOUBLES + slot * 8u));
      if (load)
         define_ps1(f, fpr());
      break;
   case 2:
   case 3: emit(d_form(load ? 48 : 52, f, 31, SINGLES + slot * 4u)); break;
   case 4: /* lfsx, stfsx */
      emit(d_form(14, a, 0, SINGLES + slot * 4u));
      emit(x_form(31, f, 31, a, load ? 535 : 663, 0));
      break;
   case 5: /* lfdu, stfdu */
      emit(d_form(14, a, 31, DOUBLES));
      emit(d_form(load ? 51 : 55, f, a, slot * 8u));
      if (load)
         define_ps1(f, fpr());
      break;
   case 6: /* psq_l, psq_st as singles; their displacement has 12 bits. What the
            * store makes of a value that is no single is not defined: round it */
      if (!load)
      {
         emit(x_form(63, f, 0, f, 12, 0)); /* frsp */
         define_ps1(f, f);
      }
      emit(d_form(14, a, 31, SINGLES));
      emit(d_form(load ? 56 : 60, f, a, one | (slot * 4u)));
      break;
   default: /* the same, quantized by one of GQR1-4 */
      emit(d_form(14, a, 31, QUANTS));
      emit(d_form(load ? 56 : 60, f, a, one | gqr | (slot * 4u)));
      break;
   }
}

static void instruction(int in_branch)
{
   const u32 kind = rnd(100);
   if (kind < 34)
      integer();
   else if (kind < 47)
      condition();
   else if (kind < 63)
      memory();
   else if (kind < 67)
      hardware();
   else if (kind < 82)
      floating();
   else if (kind < 93)
      floating_memory();
   else if (kind < 95)
      emit((17u << 26) | 2u); /* sc: ends the block */
   else if (!in_branch)
   {
      /* bc over the next few, on a condition bit, set or clear */
      const u32 at  = ncode;
      const u32 n   = 1u + rnd(4);
      const u32 bo  = rnd(2) ? 12u : 4u;
      const u32 bit = crbit();
      u32 i;
      emit(0);
      for (i = 0; i < n; i++)
         instruction(1);
      code[at] = (16u << 26) | (bo << 21) | (bit << 16) | (((ncode - at) * 4u) & 0xfffcu);
   }
   else
      integer();
}

static void one_case(void)
{
   const u32 gprs = GPRS + rnd(16) * 0x80u;
   const u32 fprs = FPRS + rnd(4) * 0x100u;
   const u32 n    = 10u + rnd(40);
   u32 i;

   for (i = 0; i < 32; i++)
      emit(d_form(50, i, 31, fprs + i * 8u));
   for (i = 0; i < 32; i++)
      emit(x_form(4, i, i, (i + 1u) & 31u, 528, 0)); /* ps_merge00 */
   for (i = 0; i < 30; i++)
      emit(d_form(32, i, 31, gprs + i * 4u));
   emit((31u << 26) | (rnd(30) << 21) | (255u << 12) | (144u << 1)); /* mtcrf */
   if (rnd(2))
      emit((17u << 26) | 2u);

   for (i = 0; i < n; i++)
      instruction(0);

   /* half the time in the same block, which then knows what is read next */
   if (rnd(2))
      emit((17u << 26) | 2u);
   for (i = 0; i < 30; i++)
      emit(d_form(36, i, 30, i * 4u));
   read_cr(4, 5);
   emit(d_form(36, 4, 30, 0x78));
   mfspr(4, XER);
   emit(d_form(36, 4, 30, 0x7c));
   mfspr(4, CTR);
   emit(d_form(36, 4, 30, 0x80));
   mfspr(4, LR);
   emit(d_form(36, 4, 30, 0x84));
   for (i = 0; i < 32; i++)
      emit(d_form(54, i, 30, LOG_FPRS + i * 8u));
   for (i = 0; i < 32; i++)
   {
      emit(x_form(4, i, i, i, 624, 0)); /* ps_merge11 */
      emit(d_form(54, i, 30, LOG_FPRS + 0x100u + i * 8u));
   }
   emit(d_form(14, 30, 30, LOG_SIZE));
   emit((17u << 26) | 2u);
}

static u32 rnd_single(void)
{
   const u32 sign     = rnd(2) << 31;
   const u32 exponent = (119u + rnd(16)) << 23; /* 2^-8 to 2^7 */
   return sign | exponent | (rnd32() & 0x7fffffu);
}

/* a double that a single holds exactly */
static void put_double(u32 offset, u32 single)
{
   const u32 exponent = ((single >> 23) & 0xffu) + 896u;
   data[offset / 4u]      = (single & 0x80000000u) | (exponent << 20) | ((single >> 3) & 0xfffffu);
   data[offset / 4u + 1u] = single << 29;
}

static void fill_data(void)
{
   static const u32 edges[] = {0, 1, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0xffff8000u};
   u32 i;
   for (i = 0; i < 0x400; i++)
      data[INTS / 4u + i] = rnd32();
   for (i = 0; i < 0x80; i++)
      put_double(DOUBLES + i * 8u, rnd_single());
   for (i = 0; i < 0x100; i++)
      data[SINGLES / 4u + i] = rnd_single();
   for (i = 0; i < 0x100; i++)
      data[QUANTS / 4u + i] = rnd32();
   data[ADDRS / 4u]      = MMIO_REVISION;
   data[ADDRS / 4u + 1u] = MMIO_VOLUME;
   data[ADDRS / 4u + 2u] = GATHER_PIPE;
   for (i = 0; i < 0x200; i++)
      data[GPRS / 4u + i] = rnd(4) ? rnd32() : edges[rnd(6)];
   for (i = 0; i < 0x80; i++)
      put_double(FPRS + i * 8u, rnd_single());
}

static void put32(FILE *f, u32 v)
{
   unsigned char b[4];
   b[0] = (unsigned char)(v >> 24);
   b[1] = (unsigned char)(v >> 16);
   b[2] = (unsigned char)(v >> 8);
   b[3] = (unsigned char)v;
   fwrite(b, 1, 4, f);
}

static int write_program(const char *path)
{
   /* GQR1-4: u8, u16, s8 and s16, each with a scale */
   static const u32 gqrs[] = {0x04040404u, 0x3c053c05u, 0x02060206u, 0x08070807u};
   u32 header[64];
   u32 i;
   FILE *f;

   fill_data();

   /* floating point on, paired singles and quantized accesses on */
   emit((31u << 26) | (3u << 21) | (83u << 1));  /* mfmsr */
   emit(d_form(24, 3, 3, 0x2000));
   emit((31u << 26) | (3u << 21) | (146u << 1)); /* mtmsr */
   li32(3, 0xa0000000u);
   mtspr(HID2, 3);
   li32(3, 0);
   mtspr(GQR0, 3);
   mtspr(XER, 3);
   mtspr(CTR, 3);
   mtspr(LR, 3);
   for (i = 0; i < 4; i++)
   {
      li32(3, gqrs[i]);
      mtspr(GQR0 + 1u + i, 3);
   }

   /* the system call vector returns to the next instruction */
   li32(3, 0x80000c00u);
   li32(4, 0x4c000064u);                         /* rfi */
   emit(d_form(36, 4, 3, 0));
   emit((31u << 26) | (3u << 16) | (982u << 1)); /* icbi */
   emit((19u << 26) | (150u << 1));              /* isync */

   /* where the gather pipe writes: 64 KiB of its own */
   li32(3, 0xcc003000u);
   li32(4, 0x00780000u);
   emit(d_form(36, 4, 3, 0x0c));
   emit(d_form(36, 4, 3, 0x14));
   li32(4, 0x0078ffe0u);
   emit(d_form(36, 4, 3, 0x10));

   li32(31, DATA_ADDRESS);
   li32(30, LOG_ADDRESS);
   for (i = 0; i < CASES; i++)
      one_case();
   li32(4, MARKER);
   emit(d_form(36, 4, 30, 0));
   emit(18u << 26); /* b . */

   /* whole 32-byte blocks */
   while (ncode & 7u)
      emit(0x60000000u);
   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   memset(header, 0, sizeof(header));
   header[0]      = 0x100;
   header[7]      = 0x100 + ncode * 4u;
   header[18]     = LOAD_ADDRESS;
   header[18 + 7] = DATA_ADDRESS;
   header[36]     = ncode * 4u;
   header[36 + 7] = DATA_SIZE;
   header[56]     = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   for (i = 0; i < DATA_SIZE / 4u; i++)
      put32(f, data[i]);
   fclose(f);
   printf("%u instructions, %u cases\n", (unsigned)ncode, (unsigned)CASES);
   return 0;
}

#define COMPARED ((LOG_ADDRESS - DATA_ADDRESS) + CASES * LOG_SIZE + 4u)

static unsigned char *load(const char *path)
{
   unsigned char *p = (unsigned char*)malloc(COMPARED);
   FILE *f          = fopen(path, "rb");
   if (!f || !p || fseek(f, (long)(DATA_ADDRESS & 0x01ffffffu), SEEK_SET) ||
       fread(p, 1, COMPARED, f) != COMPARED)
   {
      fprintf(stderr, "regfuzz: cannot read %s\n", path);
      exit(2);
   }
   fclose(f);
   return p;
}

static int compare(const char *path_a, const char *path_b)
{
   static const char *const special[] = {"CR", "XER", "CTR", "LR"};
   const u32 log            = LOG_ADDRESS - DATA_ADDRESS;
   unsigned char *a         = load(path_a);
   unsigned char *b         = load(path_b);
   const unsigned char *end = a + COMPARED - 4u;
   u32 i, n, shown          = 0;

   if (end[0] != 0x60 || end[1] != 0x0d || end[2] != 0xf0 || end[3] != 0x0d)
   {
      printf("the program did not finish\n");
      shown = 8;
   }
   /* the log first, whose order is the program's, then the data */
   for (n = 0; n < COMPARED && shown < 8; n += 4)
   {
      i = (n + log) % COMPARED;
      /* what follows the first case that differs follows from it */
      if (shown && (i < log || (i - log) % LOG_SIZE == 0))
         break;
      if (!memcmp(a + i, b + i, 4))
         continue;
      shown++;
      if (i < log)
         printf("data +0x%04x", (unsigned)i);
      else
      {
         const u32 at = (i - log) % LOG_SIZE;
         printf("case %u ", (unsigned)((i - log) / LOG_SIZE));
         if (at < 0x78)
            printf("r%u", (unsigned)(at / 4u));
         else if (at < 0x88)
            printf("%s", special[(at - 0x78) / 4u]);
         else
            printf("f%u ps%u%s", (unsigned)((at - LOG_FPRS) / 8u % 32u),
                   (unsigned)((at - LOG_FPRS) / 0x100u), (at & 4u) ? " low" : " high");
      }
      printf(": %02x%02x%02x%02x %02x%02x%02x%02x\n", a[i], a[i + 1], a[i + 2], a[i + 3], b[i],
             b[i + 1], b[i + 2], b[i + 3]);
   }
   free(a);
   free(b);
   return shown != 0;
}

int main(int argc, char **argv)
{
   if (argc == 4 && !strcmp(argv[1], "-c"))
      return compare(argv[2], argv[3]);
   if (argc < 2)
   {
      fprintf(stderr, "usage: regfuzz <out.dol> [seed] | regfuzz -c <ram a> <ram b>\n");
      return 2;
   }
   state = (argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 1u) * 0x9e3779b9u + 1u;
   if (!state)
      state = 1;
   return write_program(argv[1]);
}
