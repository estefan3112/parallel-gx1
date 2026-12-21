/* fpurc: writes a GameCube program (.dol) that runs floating point and
 * paired single instructions with their record bit set, each the last
 * use of its result in its block, so the recompiler hands each to the
 * interpreter and then writes back a register it holds in no host
 * register. The program saves CR and every FPR to RAM after, with a
 * marker, and loops.
 *
 *    fpurc <out.dol>
 *
 * fpurc.sh runs it on the recompiler and on the interpreter and compares
 * what each saved: the core must not stop, and both must agree.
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

/* the inputs: doubles, loaded into f0-f7 before each case */
static const u32 inputs[8][2] = {
   {0x3ff80000u, 0x00000000u}, /*  1.5 */
   {0xc0040000u, 0x00000000u}, /* -2.5 */
   {0x40200000u, 0x00000000u}, /*  8.0 */
   {0x3fd00000u, 0x00000000u}, /*  0.25 */
   {0x00000000u, 0x00000000u}, /*  0.0 */
   {0x7ff80000u, 0x00000000u}, /*  NaN */
   {0x40590000u, 0x00000000u}, /*  100.0 */
   {0xbff00000u, 0x00000000u}, /* -1.0 */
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
   data_size = sizeof(inputs) / 4u * 4u;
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
   for (i = 0; i < 8; i++)
   {
      put32(f, inputs[i][0]);
      put32(f, inputs[i][1]);
   }
   fclose(f);
   printf("%u instructions, %u cases\n", (unsigned)ncode, (unsigned)ncases);
   return 0;
}
