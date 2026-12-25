/* fpurc: writes a GameCube program (.dol) that runs floating point and
 * paired single instructions with their record bit set, each the last
 * use of its result in its block, so the recompiler hands each to the
 * interpreter and then writes back a register it holds in no host
 * register. Then it converts NaNs and ordinary values to integers with
 * fctiw and fctiwz, with the record bit clear so the recompiler converts
 * them itself, from a double and from a single, storing each result. Then
 * a store of a denormal after a change of the floating point mode, each
 * field of the FPSCR moved to CR, which clears its exception bits, and
 * four compares, one of each result, with the FPSCR stored after each. The
 * program saves CR and every FPR to RAM after, with a marker, and loops.
 *
 *    fpurc <out.dol>
 *
 * fpurc.sh runs it on the recompiler and on the interpreter and compares
 * what each saved: the core must not stop, and both must agree. The FPSCR
 * after the compares is looked at for the interpreter alone: the recompiler
 * leaves its result flags out unless a game's settings ask for them.
 *
 * Each case loads its inputs, runs one instruction into a register of
 * its own (f8 up) and ends the block with a system call, which returns
 * to the next instruction (the 0xC00 vector holds a bare rfi).
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#include <stdio.h>
#include <string.h>

typedef unsigned int u32;

#define LOAD_ADDRESS 0x80003100u
#define DATA_ADDRESS 0x80300000u
#define SAVE_ADDRESS 0x80500000u
#define MARKER 0x600df00du

static u32 code[1024];
static u32 ncode;

static void emit(u32 insn)
{
   if (ncode == sizeof(code) / sizeof(code[0]))
   {
      fprintf(stderr, "fpurc: program too long\n");
      return;
   }
   code[ncode++] = insn;
}

static u32 d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu);
}

/* A-form: floating point and paired single arithmetic, record bit set */
#define A_FORM(op, d, a, b, c, xo) \
   (((u32)(op) << 26) | ((u32)(d) << 21) | ((u32)(a) << 16) | ((u32)(b) << 11) | \
    ((u32)(c) << 6) | ((u32)(xo) << 1) | 1u)

/* X-form, record bit set */
#define X_FORM(op, d, a, b, xo) \
   (((u32)(op) << 26) | ((u32)(d) << 21) | ((u32)(a) << 16) | ((u32)(b) << 11) | \
    ((u32)(xo) << 1) | 1u)

/* fctiw (xo 14) and fctiwz (xo 15) into f31, record bit clear */
#define FCTIW(xo, b) ((63u << 26) | (31u << 21) | ((u32)(b) << 11) | ((u32)(xo) << 1))

static u32 spr_field(u32 spr)
{
   return ((spr & 0x1fu) << 5) | (spr >> 5);
}

static void mtspr(u32 spr, u32 rs)
{
   emit((31u << 26) | (rs << 21) | (spr_field(spr) << 11) | (467u << 1));
}

static void li32(u32 rd, u32 v)
{
   emit(d_form(15, rd, 0, v >> 16)); /* lis */
   emit(d_form(24, rd, rd, v));      /* ori */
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

/* the inputs: doubles, loaded into f0-f7 before each case, then two singles */
static const u32 inputs[11][2] = {
   {0x3ff80000u, 0x00000000u}, /*  1.5 */
   {0xc0040000u, 0x00000000u}, /* -2.5 */
   {0x40200000u, 0x00000000u}, /*  8.0 */
   {0x3fd00000u, 0x00000000u}, /*  0.25 */
   {0x00000000u, 0x00000000u}, /*  0.0 */
   {0x7ff80000u, 0x00000000u}, /*  NaN */
   {0x40590000u, 0x00000000u}, /*  100.0 */
   {0xbff00000u, 0x00000000u}, /* -1.0 */
   {0x7fc00000u, 0x3fc00000u}, /* single NaN, single 1.5 (lfs) */
   {0x38100000u, 0x00000000u}, /* the smallest normal single, as a double */
   {0x00000000u, 0x9ff80700u}, /* every exception bit of the FPSCR, for mtfsf */
};

int main(int argc, char **argv)
{
   /* one instruction per case; d is the result register, put in later */
   const u32 cases[] = {
      A_FORM(63, 0, 0, 1, 0, 21),  /* fadd. */
      A_FORM(59, 0, 0, 1, 0, 21),  /* fadds. */
      A_FORM(63, 0, 2, 3, 0, 20),  /* fsub. */
      A_FORM(63, 0, 0, 0, 2, 25),  /* fmul. */
      A_FORM(63, 0, 2, 3, 0, 18),  /* fdiv. */
      A_FORM(63, 0, 0, 3, 1, 29),  /* fmadd. */
      A_FORM(59, 0, 1, 2, 0, 28),  /* fmsubs. */
      A_FORM(63, 0, 1, 2, 3, 23),  /* fsel. */
      A_FORM(63, 0, 0, 2, 0, 26),  /* frsqrte. */
      A_FORM(59, 0, 0, 6, 0, 24),  /* fres. */
      X_FORM(63, 0, 0, 1, 264),    /* fabs. */
      X_FORM(63, 0, 0, 7, 40),     /* fneg. */
      X_FORM(63, 0, 0, 6, 72),     /* fmr. */
      X_FORM(63, 0, 0, 2, 12),     /* frsp. */
      X_FORM(63, 0, 0, 1, 14),     /* fctiw. */
      A_FORM(4, 0, 0, 1, 0, 21),   /* ps_add. */
      A_FORM(4, 0, 2, 3, 0, 20),   /* ps_sub. */
      A_FORM(4, 0, 0, 0, 2, 25),   /* ps_mul. */
      A_FORM(4, 0, 0, 3, 1, 29),   /* ps_madd. */
      A_FORM(4, 0, 0, 1, 2, 10),   /* ps_sum0. */
      X_FORM(4, 0, 0, 7, 40),      /* ps_neg. */
      X_FORM(4, 0, 2, 3, 528),     /* ps_merge00. */
      X_FORM(4, 0, 0, 5, 264),     /* ps_abs. */
   };
   const u32 ncases = sizeof(cases) / sizeof(cases[0]);
   /* conversions: the source register, loaded as a double (f0-f5) or with
    * lfs from the single inputs (f6: NaN, f7: 1.5) */
   const u32 conversions[][2] = {
      {14, 5},  /* fctiw NaN, double */
      {15, 5},  /* fctiwz NaN, double */
      {14, 6},  /* fctiw NaN, single */
      {15, 6},  /* fctiwz NaN, single */
      {14, 1},  /* fctiw -2.5, double */
      {15, 0},  /* fctiwz 1.5, double */
      {14, 7},  /* fctiw 1.5, single */
   };
   const u32 nconversions = sizeof(conversions) / sizeof(conversions[0]);
   /* less, greater, equal, unordered */
   const u32 compares[][2] = {{1, 0}, {0, 1}, {0, 0}, {5, 0}};
   const u32 ncompares = sizeof(compares) / sizeof(compares[0]);
   FILE *f;
   u32 i, k, text_size, data_size;

   if (argc < 2)
   {
      fprintf(stderr, "usage: fpurc <out.dol>\n");
      return 2;
   }

   /* floating point on (MSR[FP]), paired singles on (HID2[PSE]) */
   emit((31u << 26) | (3u << 21) | (83u << 1));                         /* mfmsr r3 */
   emit(d_form(24, 3, 3, 0x2000));                                      /* ori */
   emit((31u << 26) | (3u << 21) | (146u << 1));                        /* mtmsr r3 */
   li32(3, 0xa0000000u);
   mtspr(920, 3);

   /* the system call vector returns to the next instruction */
   li32(3, 0x80000c00u);
   li32(4, 0x4c000064u);                                                /* rfi */
   emit(d_form(36, 4, 3, 0));                                           /* stw */
   emit((31u << 26) | (3u << 16) | (982u << 1));                        /* icbi 0, r3 */
   emit((19u << 26) | (150u << 1));                                     /* isync */

   li32(31, DATA_ADDRESS);
   for (k = 0; k < ncases; k++)
   {
      for (i = 0; i < 8; i++)
         emit(d_form(50, i, 31, i * 8));                                /* lfd fi */
      emit(cases[k] | ((8u + k) << 21));
      emit((17u << 26) | 2u);                                           /* sc */
   }

   /* each conversion into f31, stored at +0x200 on */
   li32(30, SAVE_ADDRESS);
   for (k = 0; k < nconversions; k++)
   {
      for (i = 0; i < 8; i++)
         emit(d_form(50, i, 31, i * 8));                                /* lfd fi */
      emit(d_form(48, 6, 31, 64));                                      /* lfs f6 */
      emit(d_form(48, 7, 31, 68));                                      /* lfs f7 */
      emit(FCTIW(conversions[k][0], conversions[k][1]));
      emit(d_form(54, 31, 30, 0x200 + k * 8));                          /* stfd f31 */
      emit((17u << 26) | 2u);                                           /* sc */
   }

   /* a single's denormal made, then stored with the non-IEEE mode on, which flushes what is
    * calculated and not what is stored, at +0x240 */
   emit(d_form(50, 0, 31, 72));                                         /* lfd f0 */
   emit(d_form(50, 3, 31, 24));                                         /* lfd f3 */
   emit((59u << 26) | (31u << 21) | (3u << 6) | (25u << 1));            /* fmuls f31, f0, f3 */
   emit((63u << 26) | (29u << 21) | (38u << 1));                        /* mtfsb1 29 */
   emit(d_form(52, 31, 30, 0x240));                                     /* stfs f31 */
   emit((63u << 26) | (29u << 21) | (70u << 1));                        /* mtfsb0 29 */
   emit((17u << 26) | 2u);                                              /* sc */

   /* each field of an FPSCR with every exception bit on into cr1, which clears those of the
    * field: the FPSCR after it at +0x280 on, CR at +0x2a0 on */
   emit(d_form(50, 0, 31, 80));                                         /* lfd f0 */
   for (k = 0; k < 8; k++)
   {
      emit((63u << 26) | (255u << 17) | (711u << 1));                   /* mtfsf 255, f0 */
      emit((63u << 26) | (4u << 21) | (k << 18) | (64u << 1));          /* mcrfs cr1, k */
      emit((63u << 26) | (31u << 21) | (583u << 1));                    /* mffs f31 */
      emit(d_form(14, 5, 30, 0x280 + k * 4));                           /* addi r5, r30 */
      emit((31u << 26) | (31u << 21) | (5u << 11) | (983u << 1));       /* stfiwx f31, 0, r5 */
      emit((31u << 26) | (4u << 21) | (19u << 1));                      /* mfcr r4 */
      emit(d_form(36, 4, 30, 0x2a0 + k * 4));                           /* stw r4 */
   }
   emit(d_form(50, 0, 31, 72));                                         /* lfd f0 */
   emit((63u << 26) | (255u << 17) | (4u << 11) | (711u << 1));         /* mtfsf 255, f4 (0.0) */

   /* a compare of each result into cr7, the FPSCR after it at +0x400 on */
   for (k = 0; k < ncompares; k++)
   {
      emit((63u << 26) | (28u << 21) | (compares[k][0] << 16) | (compares[k][1] << 11)); /* fcmpu */
      emit((63u << 26) | (31u << 21) | (583u << 1));                    /* mffs f31 */
      emit(d_form(54, 31, 30, 0x400 + k * 8));                          /* stfd f31 */
   }
   emit(d_form(50, 31, 31, 0));                                         /* lfd f31 */

   /* save CR at +0x80, FPRs at +0x100, then the marker at +0x300 */
   li32(3, SAVE_ADDRESS);
   emit((31u << 26) | (4u << 21) | (19u << 1));                         /* mfcr r4 */
   emit(d_form(36, 4, 3, 0x80));
   for (i = 0; i < 32; i++)
      emit(d_form(54, i, 3, 0x100 + i * 8));                            /* stfd */
   li32(4, MARKER);
   emit(d_form(36, 4, 3, 0x300));
   emit(18u << 26);                                                     /* b . */

   text_size = ncode * 4u;
   /* sections are whole 32-byte blocks */
   data_size = (u32)(sizeof(inputs) + 31u) & ~31u;
   f = fopen(argv[1], "wb");
   if (!f)
   {
      perror(argv[1]);
      return 1;
   }
   /* header: 7 text and 11 data section file offsets, then their load
    * addresses, then their sizes, the bss address and size, the entry point,
    * padded to 0x100; one text section (0) and one data section (7) */
   {
      u32 header[64];
      memset(header, 0, sizeof(header));
      header[0]      = 0x100;
      header[7]      = 0x100 + text_size;
      header[18]     = LOAD_ADDRESS;
      header[18 + 7] = DATA_ADDRESS;
      header[36]     = text_size;
      header[36 + 7] = data_size;
      header[56]     = LOAD_ADDRESS;
      for (i = 0; i < 64; i++)
         put32(f, header[i]);
   }
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   for (i = 0; i < 11; i++)
   {
      put32(f, inputs[i][0]);
      put32(f, inputs[i][1]);
   }
   for (i = (u32)sizeof(inputs); i < data_size; i += 4)
      put32(f, 0);
   fclose(f);
   printf("%u instructions, %u cases, %u conversions\n", (unsigned)ncode, (unsigned)ncases,
          (unsigned)nconversions);
   return 0;
}
