/* blrdeep: writes a GameCube program (.dol) whose calls go far deeper than
 * the recompiler's host stack holds, to check that it bounds what it keeps
 * there. Three parts, each run several times:
 *
 *  - a function that calls itself with bl, 40000 deep, and returns through
 *    all of it, adding to a sum on the way down and on the way up;
 *  - the same through the count register (bctrl);
 *  - a loop of bl that never returns, two million calls of the fewest
 *    cycles there are.
 *
 * It saves the sums to RAM with a marker after, and loops.
 *
 *    blrdeep <out.dol>
 *
 * blrdeep.sh runs it on the recompiler and on the interpreter and compares.
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#include <stdio.h>
#include <string.h>

typedef unsigned int u32;

#define LOAD_ADDRESS 0x80003100u
#define STACK_ADDRESS 0x80700000u
#define SAVE_ADDRESS 0x80500000u
#define MARKER 0x600df00du
#define DEPTH 40000u
#define REPEATS 4u
#define ENDLESS_CALLS 2000000u

static u32 code[256];
static u32 ncode;

static void emit(u32 insn)
{
   if (ncode < sizeof(code) / sizeof(code[0]))
      code[ncode++] = insn;
   else
      fprintf(stderr, "blrdeep: program too long\n");
}

static u32 d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu);
}

static void li32(u32 rd, u32 v)
{
   emit(d_form(15, rd, 0, v >> 16)); /* lis */
   emit(d_form(24, rd, rd, v));      /* ori */
}

static void mtspr(u32 spr, u32 rs)
{
   emit((31u << 26) | (rs << 21) | (spr << 16) | (467u << 1));
}

static void mfspr(u32 rd, u32 spr)
{
   emit((31u << 26) | (rd << 21) | (spr << 16) | (339u << 1));
}

#define LR 8u
#define CTR 9u
#define BLR 0x4e800020u
#define BCTRL 0x4e800421u

/* to word index target, from here; link when lk */
static void branch(u32 target, u32 lk)
{
   emit((18u << 26) | (((target - ncode) * 4u) & 0x03fffffcu) | lk);
}

/* rlwinm rd, rs, sh, 0, 31 */
static void rotlwi(u32 rd, u32 rs, u32 sh)
{
   emit((21u << 26) | (rs << 21) | (rd << 16) | (sh << 11) | (31u << 1));
}

/* add rd, ra, rb */
static void add(u32 rd, u32 ra, u32 rb)
{
   emit((31u << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266u << 1));
}

/* r3 levels left, r5 the sum: calls itself until none are left */
static u32 recursion(int indirect)
{
   const u32 entry = ncode;
   mfspr(0, LR);
   emit(d_form(37, 1, 1, (u32)-16));  /* stwu r1 */
   emit(d_form(36, 0, 1, 8));         /* stw r0 */
   emit(d_form(36, 3, 1, 12));        /* stw r3 */
   rotlwi(5, 5, 3);
   add(5, 5, 3);
   emit((13u << 26) | (3u << 21) | (3u << 16) | 0xffffu); /* addic. r3, r3, -1 */
   emit((16u << 26) | (12u << 21) | (2u << 16) | 8u);     /* beq over the call */
   if (indirect)
      emit(BCTRL);
   else
      branch(entry, 1);
   emit(d_form(32, 3, 1, 12));        /* lwz r3 */
   rotlwi(5, 5, 5);
   add(5, 5, 3);
   emit(d_form(32, 0, 1, 8));         /* lwz r0 */
   emit(d_form(14, 1, 1, 16));        /* addi r1 */
   mtspr(LR, 0);
   emit(BLR);
   return entry;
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

int main(int argc, char **argv)
{
   u32 header[64];
   u32 direct, indirect, start, i;
   FILE *f;

   if (argc < 2)
   {
      fprintf(stderr, "usage: blrdeep <out.dol>\n");
      return 2;
   }

   direct   = recursion(0);
   indirect = recursion(1);

   start = ncode;
   li32(1, STACK_ADDRESS);
   li32(5, 0x12345678u);
   li32(30, SAVE_ADDRESS);
   for (i = 0; i < REPEATS; i++)
   {
      u32 loop;
      li32(3, DEPTH);
      branch(direct, 1);
      emit(d_form(36, 5, 30, 0x80 + i * 12));

      li32(4, LOAD_ADDRESS + indirect * 4u);
      mtspr(CTR, 4);
      li32(3, DEPTH);
      branch(indirect, 1);
      emit(d_form(36, 5, 30, 0x84 + i * 12));

      /* calls that never return, the last one's return address saved */
      li32(4, ENDLESS_CALLS / 4u);
      mtspr(CTR, 4);
      loop = ncode;
      branch(ncode + 1, 1);
      branch(ncode + 1, 1);
      branch(ncode + 1, 1);
      branch(ncode + 1, 1);
      emit((16u << 26) | (16u << 21) | (((loop - ncode) * 4u) & 0xfffcu)); /* bdnz */
      mfspr(6, LR);
      add(5, 5, 6);
      emit(d_form(36, 5, 30, 0x88 + i * 12));
   }
   li32(4, MARKER);
   emit(d_form(36, 4, 30, 0x100));
   emit(18u << 26); /* b . */

   f = fopen(argv[1], "wb");
   if (!f)
   {
      perror(argv[1]);
      return 1;
   }
   /* whole 32-byte blocks */
   while (ncode & 7u)
      emit(0x60000000u);
   memset(header, 0, sizeof(header));
   header[0]  = 0x100;
   header[18] = LOAD_ADDRESS;
   header[36] = ncode * 4u;
   header[56] = LOAD_ADDRESS + start * 4u;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   fclose(f);
   printf("%u instructions\n", (unsigned)ncode);
   return 0;
}
