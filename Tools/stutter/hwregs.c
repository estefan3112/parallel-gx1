/* hwregs: a GameCube or Wii program that does what it is given in RAM with
 * the hardware's registers, its decrementer, its gather pipe and the GPU's
 * FIFO, and the frontend that gives it.
 *
 *    hwregs <out.dol> gc|wii
 *    hwregs <core> <dol> <system dir> <save dir> <mode> [seed] [rounds]
 *
 *    The modes:
 *    fuzz         random accesses of the processor interface, the audio
 *                 interface and the gather pipe, with states saved and
 *                 loaded in between; fuzz-wii has the IPC with IOS as well.
 *                 A line for each round has a hash of all that was read, of
 *                 the FIFO and of the state: the same for two cores.
 *    fifo         a FIFO linked to the command processor, with commands put
 *                 into it, breakpoints, watermarks, resets and states, the
 *                 same way. The GPU has to have taken all of it at the end
 *                 of each round. fifo-wii is for a Wii.
 *    fifo-dual    that with the GPU on its own thread: only the end of each
 *                 round is checked, as the rest is a matter of time.
 *    vi           random accesses of the video interface, with the beam's
 *                 position read and states, the same way, and the pictures it
 *                 shows, their shape and their rate too. vi-wii is for a Wii, vi-dual with the GPU
 *                 on its own thread, where only the end is checked.
 *    vi-modes     video modes that end a frame before where the beam is, or
 *                 have no width or no lines, after which fields go on.
 *    dsp          random accesses of the DSP interface: ARAM's DMA, up to and
 *                 past the ends of both memories, the audio DMA and the
 *                 control register, with states, the same way, and the sound
 *                 hashed too. dsp-wii is for a Wii.
 *    decrementer  is given values, and has to count each down to 0 in the
 *                 time that takes, however large it is.
 *
 * hwregs.sh runs it. Most of the frontend is exidev.c's, and so is the
 * program but for the addresses of the command processor in the list, which
 * are 16 bits wide, and two more: a value for DEC_SET goes to the
 * decrementer, and one for DEC_GET comes from there.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#ifndef _WIN32
/* sigaltstack */
#define _XOPEN_SOURCE 600
#include <signal.h>
#endif
#define main exidev_main
#include "exidev.c"
#undef main

#define DEC_SET 0x4u
#define DEC_GET 0x8u

#define CP_BASE 0xcc000000u
#define CP_STATUS 0x00u
#define CP_CONTROL 0x02u
#define CP_FIFO_START 0x20u
#define CP_FIFO_END 0x24u
#define CP_HIGH_WATERMARK 0x28u
#define CP_LOW_WATERMARK 0x2cu
#define CP_DISTANCE 0x30u
#define CP_WRITE_POINTER 0x34u
#define CP_READ_POINTER 0x38u
#define CP_BREAKPOINT 0x3cu
/* the control register's bits, and the status register's */
#define CP_READS 0x01u
#define CP_BREAKS 0x02u
#define CP_LINKED 0x10u
#define CP_IS_IDLE 0x0cu

#define VI_BASE 0xcc002000u
#define VI_MODE 0x00u /* the vertical timing and the control register */
#define VI_WIDTH 0x04u
#define VI_BLANKING 0x08u
#define VI_ODD 0x0cu
#define VI_EVEN 0x10u
#define VI_XFB_TOP 0x1cu
#define VI_XFB_BOTTOM 0x24u
#define VI_BEAM 0x2cu
#define VI_INTERRUPT 0x30u
#define VI_CLOCK 0x6cu
#define VI_END 0x78u

#define DSP_BASE 0xcc005000u
#define DSP_MAILS 0x00u
#define DSP_CONTROL 0x08u
#define DSP_AR_INFO 0x10u
#define DSP_AR_REFRESH 0x18u
#define DSP_AR_MAIN 0x20u
#define DSP_AR_ADDRESS 0x24u
#define DSP_AR_COUNT 0x28u /* bit 31: from ARAM; written, the DMA starts */
#define DSP_AUDIO_START 0x30u
#define DSP_AUDIO_CONTROL 0x34u
#define DSP_END 0x3cu
/* the control register */
#define DSP_RESET 0x001u
#define DSP_HALT 0x004u
#define DSP_INTERRUPTS 0x0a8u
#define DSP_MASKS 0x150u

#define PI_BASE 0xcc003000u
#define PI_FIFO_START 0x0cu
#define PI_FIFO_END 0x10u
#define PI_FIFO_WRITE_POINTER 0x14u
#define AI_BASE 0xcc006c00u
#define IPC_BASE 0xcd000000u
#define GATHER_PIPE 0xcc008000u

#define REQUEST BUFFER /* to IOS, and its path after that */
#define FIFO (BUFFER + 0x1000u)
#define FIFO_SIZE 0x400u
#define GPU_FIFO (BUFFER + 0x4000u)
#define GPU_FIFO_BLOCKS 128u

/* As the time base, a quarter of the bus clock */
#define DEC_FREQUENCY 40500000u

/* D-form ones and mtspr 0x7c0003a6 or mfspr 0x7c0002a6, with DEC, 22 */
#define SPR_DEC (22u << 16)

#define BGE 0x40800000u

static int write_hw_program(const char *path, int is_wii)
{
   u32 header[64];
   u32 idle, next, advance, i, text_size;
   u32 to_done, to_load, to_set, to_get, to_wide, to_load_half;
   FILE *f;

   d_form(15, 3, 0, 0xc000u | (MAILBOX >> 16));   /* lis r3, uncached */

   idle = ncode;
   d_form(32, 5, 3, MAIL_GO);                     /* a loop the core skips */
   cmpwi(5, 0);
   branch_if(BEQ, idle);

   d_form(14, 6, 3, LIST);
   next = ncode;
   d_form(32, 7, 6, 0);                           /* the address */
   d_form(32, 8, 6, 4);                           /* its value */
   cmpwi(7, 0);
   to_done = branch_if(BEQ, 0);
   cmpwi(7, DEC_SET);
   to_set = branch_if(BEQ, 0);
   cmpwi(7, DEC_GET);
   to_get = branch_if(BEQ, 0);
   d_form(15, 9, 7, 0x3400u);                     /* r9 = r7 - CP_BASE */
   d_form(10, 0, 9, 0x1000u);                     /* cmplwi */
   to_wide = branch_if(BGE, 0);
   d_form(28, 7, 9, 1);
   to_load_half = branch_if(BNE, 0);
   d_form(44, 8, 7, 0);                           /* sth */
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_load_half);
   d_form(40, 8, 7, 0xffffu);                     /* lhz r8, -1(r7) */
   d_form(36, 8, 6, 4);
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_wide);
   d_form(28, 7, 9, 1);
   to_load = branch_if(BNE, 0);
   d_form(36, 8, 7, 0);
   advance = ncode;
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_load);
   d_form(32, 8, 7, 0xffffu);                     /* lwz r8, -1(r7) */
   d_form(36, 8, 6, 4);
   branch(advance);

   aim(to_set);
   emit(0x7c0003a6u | (8u << 21) | SPR_DEC);      /* mtdec r8 */
   branch(advance);

   aim(to_get);
   emit(0x7c0002a6u | (8u << 21) | SPR_DEC);      /* mfdec r8 */
   d_form(36, 8, 6, 4);
   branch(advance);

   aim(to_done);
   d_form(14, 5, 0, 0);
   d_form(36, 5, 3, MAIL_GO);
   d_form(32, 5, 3, MAIL_DONE);
   d_form(14, 5, 5, 1);
   d_form(36, 5, 3, MAIL_DONE);
   branch(idle);

   if (is_wii)
      emit(0x7c13fba6u);                          /* mtspr HID4: what tells a Wii's program */
   while (ncode % 8u)
      emit(0);
   text_size = ncode * 4u;

   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   memset(header, 0, sizeof(header));
   header[0]  = 0x100;
   header[18] = LOAD_ADDRESS;
   header[36] = text_size;
   header[56] = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   fclose(f);
   return 0;
}

static u32 fifo_address(void)
{
   return FIFO + rnd(FIFO_SIZE / 32u) * 32u + (rnd(8) ? 0 : rnd(32));
}

static void random_pi(void)
{
   static const u32 values[] = { 0x00, 0x04, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30 };
   switch (rnd(4))
   {
      case 0:
         list_add(PI_BASE + 1u + rnd(13) * 4u, 0);
         break;
      case 1:
      {
         const u32 reg = values[rnd(8)];
         list_add(PI_BASE + reg, rnd(3) ? rnd(0) : 0xffffffffu);
         list_add(PI_BASE + reg + 1u, 0);
         break;
      }
      case 2:
      {
         /* not one that would send the FIFO elsewhere */
         const u32 first = rnd(FIFO_SIZE / 64u) * 32u;
         list_add(PI_BASE + PI_FIFO_START, 0xe0000000u * rnd(2) + FIFO + first);
         list_add(PI_BASE + PI_FIFO_END, FIFO + FIFO_SIZE - 32u);
         list_add(PI_BASE + PI_FIFO_WRITE_POINTER, fifo_address());
         break;
      }
      default:
         list_add(PI_BASE + 0x18u, rnd(2)); /* the gather pipe is empty then */
         break;
   }
}

static void random_ai(void)
{
   const u32 reg = AI_BASE + rnd(4) * 4u;
   if (rnd(2))
      list_add(reg, reg == AI_BASE ? rnd(0x80) : rnd(3) ? rnd(0x2000) : rnd(0));
   list_add(reg + 1u, 0);
   list_add(PI_BASE + 1u, 0);
}

static void random_pipe(void)
{
   u32 i;
   for (i = rnd(24); i; i--)
      list_add(GATHER_PIPE, rnd(0));
   list_add(PI_BASE + PI_FIFO_WRITE_POINTER + 1u, 0);
}

static void put_ram(u32 address, u32 value)
{
   u32 i;
   for (i = 0; i < 4; i++)
      ram[address + i] = (unsigned char)(value >> (24 - i * 8));
}

static void random_ipc(void)
{
   static const u32 registers[] = { 0x30, 0x34, 0xc0, 0xc4, 0xe0, 0xe4, 0x194 };
   static const u32 readable[]  = { 0x04, 0x08, 0x64, 0xc0, 0xc4, 0xc8, 0xe0, 0xe4, 0xe8, 0x194,
      0x180, 0x1cc, 0x1d0 };
   switch (rnd(4))
   {
      case 0:
         list_add(IPC_BASE + 1u + readable[rnd(13)], 0);
         break;
      case 1:
      {
         const u32 reg = registers[rnd(7)];
         list_add(IPC_BASE + reg, reg == 0x34u ? 0x40000000u * rnd(2) : rnd(0));
         break;
      }
      case 2: /* all but a request, or what lets IOS go on */
         list_add(IPC_BASE + 0x04u, rnd(4) ? 0x36u : rnd(0x40) & ~1u);
         list_add(IPC_BASE + 0x30u, 0x40000000u);
         break;
      default: /* a device that is not there is opened */
         put_ram(REQUEST, 1);
         put_ram(REQUEST + 4u, 0);
         put_ram(REQUEST + 8u, 0);
         put_ram(REQUEST + 12u, REQUEST + 0x40u);
         put_ram(REQUEST + 16u, rnd(3));
         memcpy(ram + REQUEST + 0x40, "/dev/none", 10);
         list_add(IPC_BASE, REQUEST);
         list_add(IPC_BASE + 0x04u, 0x31u);
         break;
   }
   list_add(IPC_BASE + 0x05u, 0);
   list_add(IPC_BASE + 0x09u, 0);
   list_add(PI_BASE + 1u, 0);
}

/* A state, of the size it has then: requests to IOS that wait add to it. What a Wii's says of
 * the host's clock, and the serial number made from it, vary from run to run, so only a
 * GameCube's hash is printed. */
typedef struct saved_state
{
   unsigned char *data;
   size_t size;
   int is_saved;
} saved_state_t;

static int state_save(saved_state_t *state, int has_hash)
{
   const size_t size = p_serialize_size();
   if (size > state->size)
   {
      free(state->data);
      state->data = (unsigned char *)calloc(1, size);
   }
   state->size     = size;
   state->is_saved = state->data && p_serialize(state->data, size);
   printf(" state");
   if (has_hash && state->is_saved)
      printf(" %08x", hash(0x811c9dc5u, state->data, size));
   if (!state->is_saved)
      printf(" not saved");
   return state->is_saved;
}

static int state_load(const saved_state_t *state)
{
   const int is_loaded = p_unserialize(state->data, state->size);
   printf(is_loaded ? " load" : " not loaded");
   return is_loaded;
}

static int fuzz_registers(u32 rounds, int is_wii)
{
   saved_state_t state;
   int failed = 0;
   u32 round, i;
   memset(&state, 0, sizeof(state));
   list_length = 0;
   list_add(PI_BASE + PI_FIFO_START, FIFO);
   list_add(PI_BASE + PI_FIFO_END, FIFO + FIFO_SIZE - 32u);
   list_add(PI_BASE + PI_FIFO_WRITE_POINTER, FIFO);
   if (!list_run())
      return 1;
   for (round = 0; round < rounds; round++)
   {
      u32 h       = 0x811c9dc5u;
      list_length = 0;
      for (i = rnd(24) + 1u; i; i--)
      {
         const u32 kind = rnd(is_wii ? 5 : 4);
         if (kind == 0)
            random_pi();
         else if (kind == 1)
            random_ai();
         else if (kind == 2)
            random_pipe();
         else if (kind == 3)
         {
            /* what counts down for less than 2^32 cycles, or is negative */
            if (rnd(2))
               list_add(DEC_SET, rnd(2) ? rnd(0x15000000) : rnd(0) | 0x80000000u);
            list_add(DEC_GET, 0);
         }
         else
            random_ipc();
      }
      if (!list_run())
         break;
      h = hash(h, ram + MAILBOX + LIST, list_length * 8u);
      printf("%u %08x fifo %08x", round, h, hash(0x811c9dc5u, ram + BUFFER, 0x2000));
      if (rnd(8) == 0)
         failed |= !state_save(&state, !is_wii);
      else if (state.is_saved && rnd(12) == 0)
         failed |= !state_load(&state);
      printf("\n");
   }
   free(state.data);
   return failed || round != rounds;
}

/* The GPU's FIFO */

/* What the program was made to do last: whether the CPU's FIFO is the GPU's, and how many blocks
 * still fit whatever the GPU does */
typedef struct gpu_fifo
{
   int is_linked;
   u32 room;
} gpu_fifo_t;

static void cp_write(u32 reg, u32 value)
{
   list_add(CP_BASE + reg, value & 0xffffu);
}

static void cp_write_both(u32 reg, u32 value)
{
   cp_write(reg, value);
   cp_write(reg + 2u, value >> 16);
}

static u32 cp_read(u32 reg)
{
   return list_add(CP_BASE + reg + 1u, 0);
}

/* A FIFO of NOPs, the GPU anywhere in it with some of them to go: only where a list starts */
static void gpu_fifo_set_up(gpu_fifo_t *fifo)
{
   const u32 blocks = GPU_FIFO_BLOCKS / 4u + rnd(GPU_FIFO_BLOCKS * 3u / 4u);
   const u32 base   = GPU_FIFO + rnd(GPU_FIFO_BLOCKS - blocks + 1u) * 32u;
   const u32 end    = base + (blocks - 1u) * 32u;
   const u32 first  = rnd(blocks);
   const u32 taken  = rnd(3) ? 0 : rnd(blocks / 2u);
   const u32 write  = base + (first + taken) % blocks * 32u;
   memset(ram + GPU_FIFO, 0, GPU_FIFO_BLOCKS * 32u);
   cp_write(CP_CONTROL, 0);
   cp_write_both(CP_FIFO_START, base);
   cp_write_both(CP_FIFO_END, end);
   cp_write_both(CP_WRITE_POINTER, write);
   cp_write_both(CP_READ_POINTER, base + first * 32u);
   cp_write_both(CP_DISTANCE, taken * 32u);
   cp_write_both(CP_HIGH_WATERMARK, rnd(blocks) * 32u);
   cp_write_both(CP_LOW_WATERMARK, rnd(blocks) * 32u);
   cp_write_both(CP_BREAKPOINT, base + rnd(blocks) * 32u);
   list_add(PI_BASE + PI_FIFO_START, base);
   list_add(PI_BASE + PI_FIFO_END, end);
   list_add(PI_BASE + PI_FIFO_WRITE_POINTER, write);
   cp_write(CP_CONTROL, CP_LINKED | rnd(0x10));
   fifo->is_linked = 1;
   fifo->room      = blocks - 1u - taken;
}

/* Whole blocks of NOPs and BP registers, whose commands may go on in the next */
static void random_commands(gpu_fifo_t *fifo)
{
   static const unsigned char registers[] = { 0x00, 0x40, 0x41, 0x47, 0x48 };
   unsigned char data[12 * 32];
   u32 blocks = rnd(12) + 1u;
   u32 i;
   if (blocks > fifo->room)
      blocks = fifo->room;
   memset(data, 0, sizeof(data));
   for (i = rnd(40); i + 5u <= blocks * 32u; i += 5u + (rnd(4) ? 0 : rnd(40)))
   {
      data[i]      = 0x61;
      data[i + 1u] = registers[rnd(5)];
      data[i + 4u] = (unsigned char)(data[i + 1u] ? rnd(0) : 0);
   }
   for (i = 0; i < blocks * 32u; i += 4u)
      list_add(GATHER_PIPE, (u32)data[i] << 24 | (u32)data[i + 1u] << 16
            | (u32)data[i + 2u] << 8 | data[i + 3u]);
   fifo->room -= blocks;
}

static void random_fifo(gpu_fifo_t *fifo)
{
   u32 i;
   switch (rnd(12))
   {
      case 0:
         for (i = 0; i < 0x40u; i += 2u)
            if (i < 0x08u || i == 0x0au || i >= CP_FIFO_START)
               cp_read(i);
         break;
      case 1:
         cp_read(0x40u + rnd(14) * 2u);
         cp_read(0x64u);
         break;
      case 2:
         cp_write_both(rnd(2) ? CP_HIGH_WATERMARK : CP_LOW_WATERMARK,
               rnd(4) ? rnd(GPU_FIFO_BLOCKS * 32u) : rnd(0));
         break;
      case 3:
         cp_write_both(CP_BREAKPOINT, GPU_FIFO + rnd(GPU_FIFO_BLOCKS) * 32u);
         break;
      case 4:
         /* the gather pipe is empty then; the FIFO linked, with nothing on */
         if (fifo->is_linked)
            list_add(PI_BASE + 0x18u, 1);
         break;
      case 5:
         if (rnd(4) == 0) /* and until it is set up again */
         {
            cp_write(CP_CONTROL, rnd(0x10));
            fifo->is_linked = 0;
         }
         break;
      case 6:
         cp_write(rnd(3) * 2u + 4u, rnd(0));
         cp_write(0x0au, rnd(0));
         break;
      case 7:
      case 8:
         if (fifo->is_linked)
            cp_write(CP_CONTROL, (rnd(0) & 0xffcfu) | CP_LINKED | (rnd(3) ? CP_READS : 0));
         break;
      default:
         random_commands(fifo);
         break;
   }
   cp_read(CP_STATUS);
   cp_read(CP_CONTROL);
   cp_read(CP_DISTANCE + rnd(6) * 2u);
   list_add(PI_BASE + 1u, 0);
}

/* The GPU takes what is left: whether it does */
static int gpu_fifo_empties(void)
{
   u32 low, high, status, read_low, read_high, write_low, write_high, k;
   list_length = 0;
   cp_write(CP_CONTROL, CP_LINKED | CP_READS);
   if (!list_run())
      return 0;
   for (k = 0; k < 3; k++)
      run();
   list_length = 0;
   low         = cp_read(CP_DISTANCE);
   high        = cp_read(CP_DISTANCE + 2u);
   read_low    = cp_read(CP_READ_POINTER);
   read_high   = cp_read(CP_READ_POINTER + 2u);
   write_low   = cp_read(CP_WRITE_POINTER);
   write_high  = cp_read(CP_WRITE_POINTER + 2u);
   status      = cp_read(CP_STATUS);
   if (!list_run())
      return 0;
   if (!mail_get(low) && !mail_get(high) && mail_get(read_low) == mail_get(write_low)
         && mail_get(read_high) == mail_get(write_high)
         && (mail_get(status) & CP_IS_IDLE) == CP_IS_IDLE)
      return 1;
   printf("%04x%04x bytes left, read at %04x%04x, written at %04x%04x, status %04x\n",
         mail_get(high), mail_get(low), mail_get(read_high), mail_get(read_low),
         mail_get(write_high), mail_get(write_low), mail_get(status));
   return 0;
}

static int fuzz_fifo(u32 rounds, int is_wii, int is_dual)
{
   saved_state_t state;
   gpu_fifo_t fifo, saved;
   u32 round, i;
   int failed = 0;
   memset(&state, 0, sizeof(state));
   fifo.is_linked = 0;
   fifo.room      = 0;
   saved          = fifo;
   for (round = 0; round < rounds; round++)
   {
      u32 h       = 0x811c9dc5u;
      list_length = 0;
      if (!fifo.is_linked || !fifo.room || rnd(3) == 0)
         gpu_fifo_set_up(&fifo);
      for (i = rnd(20) + 1u; i; i--)
         random_fifo(&fifo);
      if (!list_run())
         break;
      h = hash(h, ram + MAILBOX + LIST, list_length * 8u);
      h = hash(h, ram + GPU_FIFO, GPU_FIFO_BLOCKS * 32u);
      printf("%u", round);
      if (!is_dual)
         printf(" %08x", h);
      if (rnd(6) == 0)
      {
         failed |= !state_save(&state, !is_wii && !is_dual);
         saved   = fifo;
      }
      else if (state.is_saved && rnd(8) == 0)
      {
         failed |= !state_load(&state);
         fifo    = saved;
      }
      printf("\n");
      if (fifo.is_linked && rnd(2))
      {
         if (!gpu_fifo_empties())
         {
            failed = 1;
            break;
         }
         fifo.room = 0;
      }
   }
   free(state.data);
   return failed || round != rounds;
}

/* The video interface */

#define XFB (BUFFER + 0x100000u)
#define XFB_SIZE 0x200000u

static u32 pictures = 0x811c9dc5u;
static void (*p_av_info)(struct retro_system_av_info *);

/* Each picture, in the software renderer's 32 bits a pixel */
static void vi_video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   unsigned y;
   if (!data || data == RETRO_HW_FRAME_BUFFER_VALID)
      return;
   for (y = 0; y < height; y += 7)
      pictures = hash(pictures, (const unsigned char *)data + y * pitch, width * 4u);
   pictures = (pictures ^ width) * 0x01000193u ^ height;
}

/* A field's lines: equalization 6, @active ones, and what comes before and after, for a field of
 * 525 half-lines */
static void vi_write_mode(u32 active)
{
   list_add(VI_BASE + VI_MODE, (6u | active << 4) << 16 | 1u);
}

static void vi_write_blanking(u32 active)
{
   list_add(VI_BASE + VI_ODD, 3u << 16 | (504u - active * 2u));
   list_add(VI_BASE + VI_EVEN, 2u << 16 | (505u - active * 2u));
}

static void random_vi(u32 *active)
{
   u32 reg, value;
   switch (rnd(12))
   {
      case 0:
         for (reg = 0; reg < VI_END; reg += 4)
            list_add(VI_BASE + reg + 1u, 0);
         break;
      case 1: /* the frame is never shorter on the way */
         value = 200u + rnd(44);
         if (value > *active)
            vi_write_mode(value);
         vi_write_blanking(value);
         if (value <= *active)
            vi_write_mode(value);
         *active = value;
         break;
      case 2:
         list_add(VI_BASE + VI_WIDTH, rnd(0x7f7f) << 16 | (400u + rnd(70)));
         break;
      case 3:
         list_add(VI_BASE + VI_BLANKING, (330u + rnd(80)) << 17 | (120u + rnd(80)) << 7 | 64u);
         break;
      case 4:
         value = XFB + rnd(XFB_SIZE / 64u) * 32u;
         list_add(VI_BASE + (rnd(2) ? VI_XFB_TOP : VI_XFB_BOTTOM),
               rnd(6) == 0 ? 0u : rnd(2) ? value : value >> 5 | 0x10000000u
               | rnd(8) / 7u << 29);
         break;
      case 5: /* the interrupts, some raised by hand */
         reg = VI_INTERRUPT + rnd(4) * 4u;
         list_add(VI_BASE + reg, rnd(2) << 31 | rnd(2) << 28 | rnd(540) << 16 | rnd(900));
         break;
      case 6:
         reg = 0x14u + rnd(25) * 4u;
         if ((reg < VI_XFB_TOP || reg > VI_INTERRUPT + 0xcu) && reg != 0x48u && reg != VI_CLOCK)
            list_add(VI_BASE + reg, rnd(0));
         break;
      case 7:
         value = 20u + rnd(24);
         list_add(VI_BASE + 0x48u, (value << 8 | value * (1u + rnd(2))) << 16 | rnd(0x10000));
         break;
      case 8:
         if (rnd(4) == 0)
            list_add(VI_BASE + VI_CLOCK, rnd(2) << 16 | rnd(4));
         else if (rnd(8) == 0) /* reset: the interrupts go */
            list_add(VI_BASE + VI_MODE, (6u | *active << 4) << 16 | 3u | rnd(4) << 8);
         break;
      default:
         for (value = rnd(6); value; value--)
            list_add(VI_BASE + VI_BEAM + 1u, 0);
         break;
   }
   list_add(VI_BASE + VI_BEAM + 1u, 0);
   list_add(VI_BASE + VI_INTERRUPT + rnd(4) * 4u + 1u, 0);
   list_add(PI_BASE + 1u, 0);
}

static int fuzz_vi(u32 rounds, int is_wii, int is_dual)
{
   saved_state_t state;
   int failed       = 0;
   u32 active       = 240;
   u32 saved_active = active;
   u32 round, i;
   memset(&state, 0, sizeof(state));
   for (i = 0; i < XFB_SIZE; i += 4)
      put_ram(XFB + i, rnd(0));
   list_length = 0;
   list_add(VI_BASE + VI_CLOCK, 0);
   vi_write_mode(active); /* first, for the frame not to get shorter */
   vi_write_blanking(active);
   if (!list_run())
      return 1;
   for (round = 0; round < rounds; round++)
   {
      list_length = 0;
      for (i = rnd(20) + 1u; i; i--)
         random_vi(&active);
      if (!list_run())
         break;
      for (i = rnd(3); i; i--)
         run();
      printf("%u", round);
      if (!is_dual)
      {
         struct retro_system_av_info info;
         memset(&info, 0, sizeof(info));
         p_av_info(&info);
         printf(" %08x pictures %08x, %.6f by 1 at %.6f Hz",
               hash(0x811c9dc5u, ram + MAILBOX + LIST, list_length * 8u), pictures,
               info.geometry.aspect_ratio, info.timing.fps);
      }
      if (rnd(8) == 0)
      {
         failed      |= !state_save(&state, !is_wii && !is_dual);
         saved_active = active;
      }
      else if (state.is_saved && rnd(12) == 0)
      {
         failed |= !state_load(&state);
         active  = saved_active;
      }
      printf("\n");
   }
   free(state.data);
   return failed || round != rounds;
}

static int vi_modes(void)
{
   u32 i;
   for (i = 0; i < 120; i++)
   {
      u32 k;
      /* long, for the beam to go far down, then short, with no width or with no lines at all */
      list_length = 0;
      list_add(VI_BASE + VI_WIDTH, 0x47690000u | (i % 3 == 1 ? 0u : 429u));
      list_add(VI_BASE + VI_ODD, 0x03ff03ffu);
      list_add(VI_BASE + VI_EVEN, 0x03ff03ffu);
      vi_write_mode(i % 2 ? 240 : 1000);
      if (!list_run())
         return 1;
      for (k = rnd(3); k; k--)
         run();
      list_length = 0;
      if (i % 3 == 2)
      {
         list_add(VI_BASE + VI_ODD, 0);
         list_add(VI_BASE + VI_EVEN, 0);
         list_add(VI_BASE + VI_MODE, 1);
      }
      else
      {
         vi_write_mode(240);
         vi_write_blanking(240);
      }
      if (!list_run())
      {
         printf("after mode %u\n", i);
         return 1;
      }
   }
   return 0;
}

/* The DSP interface */

#define MAIN_SIZE 0x01800000u
#define ARAM_SIZE 0x01000000u

static u32 sound = 0x811c9dc5u;

static size_t dsp_audio_cb(const int16_t *samples, size_t frames)
{
   sound = hash(sound, (const unsigned char *)samples, frames * 4u);
   return frames;
}

static void aram_dma(u32 main_address, u32 aram_address, u32 size, u32 from_aram)
{
   list_add(DSP_BASE + DSP_AR_MAIN, main_address);
   list_add(DSP_BASE + DSP_AR_ADDRESS, aram_address);
   list_add(DSP_BASE + DSP_AR_COUNT, from_aram << 31 | size);
}

static void random_aram(int is_wii)
{
   /* few places, for what was written to be read */
   static const u32 places[] = { 0x000000u, 0x004000u, 0x3ff000u, 0x400000u, 0x404000u, 0x7ff000u,
      0xfff000u, 0xabc000u };
   const u32 size  = (rnd(8) ? rnd(0x80) : rnd(0x400)) * 32u;
   u32 aram        = places[rnd(8)] + rnd(0x80) * 32u;
   u32 main_memory = BUFFER + rnd((BUFFER_SIZE - 0x8000u) / 32u) * 32u;
   const u32 other = rnd(12);
   if (other == 0) /* over the end of the main memory */
      main_memory = MAIN_SIZE - rnd(0x40) * 32u;
   else if (other == 1)
      main_memory = MAIN_SIZE + rnd(0x1000) * 32u;
   else if (other == 2 && !is_wii) /* the high speed port */
   {
      aram += ARAM_SIZE;
      if (rnd(3) == 0)
         main_memory = MAIN_SIZE + rnd(0x1000) * 32u;
   }
   else if (other == 3) /* the same place again */
      aram += 0x04000000u;
   aram_dma(main_memory, aram, main_memory >= MAIN_SIZE ? size & 0x3ffu : size, rnd(2));
}

static void random_dsp(int is_wii)
{
   u32 i;
   switch (rnd(10))
   {
      case 0:
         for (i = 0; i < DSP_END; i += 4)
            if (i != 0x0cu && i != 0x1cu && i != 0x2cu && i != 0x38u)
               list_add(DSP_BASE + i + 1u, 0);
         break;
      case 1: /* the memory map of ARAM */
         list_add(DSP_BASE + DSP_AR_INFO, rnd(3) ? 3u + rnd(2) : rnd(0x10000));
         list_add(DSP_BASE + DSP_AR_REFRESH, rnd(0x10000));
         break;
      case 2:
         list_add(DSP_BASE + DSP_AUDIO_START, rnd(8) ? BUFFER + rnd(BUFFER_SIZE / 32u) * 32u
               : rnd(0));
         break;
      case 3:
         list_add(DSP_BASE + DSP_AUDIO_CONTROL, (rnd(4) ? 0x8000u : 0) | rnd(16));
         break;
      case 4:
      case 5:
         i = (rnd(0x200) & (DSP_MASKS | DSP_INTERRUPTS)) | (rnd(4) ? DSP_HALT : 0);
         if (rnd(16) == 0)
            i |= DSP_RESET;
         list_add(DSP_BASE + DSP_CONTROL, i);
         break;
      default:
         random_aram(is_wii);
         break;
   }
   list_add(DSP_BASE + DSP_CONTROL + 1u, 0);
   list_add(DSP_BASE + DSP_AR_MAIN + rnd(8) * 4u + 1u, 0);
   list_add(PI_BASE + 1u, 0);
}

static int fuzz_dsp(u32 rounds, int is_wii)
{
   saved_state_t state;
   int failed = 0;
   u32 round, i;
   memset(&state, 0, sizeof(state));
   for (i = 0; i < BUFFER_SIZE; i += 4)
      put_ram(BUFFER + i, rnd(0));
   for (round = 0; round < rounds; round++)
   {
      u32 h;
      list_length = 0;
      for (i = rnd(24) + 1u; i; i--)
         random_dsp(is_wii);
      if (!list_run())
         break;
      h = hash(0x811c9dc5u, ram + MAILBOX + LIST, list_length * 8u);
      printf("%u %08x memory %08x sound %08x", round, h, hash(0x811c9dc5u, ram + BUFFER,
               BUFFER_SIZE), sound);
      if (rnd(8) == 0)
         failed |= !state_save(&state, !is_wii);
      else if (state.is_saved && rnd(12) == 0)
         failed |= !state_load(&state);
      printf("\n");
   }
   free(state.data);
   return failed || round != rounds;
}

static int decrementer(void)
{
   /* past 2^32 cycles, of which there are 12 for each of its ticks */
   static const u32 values[] = { 0x00100000u, 0x15555556u, 0x2aaaaaacu, 0x40000000u, 0x7fffffffu };
   int failed = 0;
   u32 i, k;
   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
   {
      u32 first, last, passed;
      list_length = 0;
      list_add(DEC_SET, values[i]);
      first = list_add(DEC_GET, 0);
      if (!list_run())
         return 1;
      first = mail_get(first);
      for (k = 0; k < 30; k++)
         run();
      list_length = 0;
      last = list_add(DEC_GET, 0);
      if (!list_run())
         return 1;
      last   = mail_get(last);
      passed = first - last;
      printf("%08x: at first %08x, after half a second %08x\n", values[i], first, last);
      if (values[i] < DEC_FREQUENCY / 4u)
         failed |= !(last & 0x80000000u); /* it is past 0 */
      else
         failed |= first > values[i] || values[i] - first > DEC_FREQUENCY / 1000u
            || passed < DEC_FREQUENCY / 3u || passed > DEC_FREQUENCY;
   }
   return failed;
}

/* The frontend's own signal stack and handler, which some have on every thread: the core leaves
 * them as they were */
#ifdef _WIN32
static void signals_set(void) {}
static int signals_changed(void) { return 0; }
#else
static char signal_stack[0x10000];

static void on_segv(int signal_number)
{
   (void)signal_number;
   abort();
}

static void signals_set(void)
{
   stack_t stack;
   struct sigaction action;
   memset(&stack, 0, sizeof(stack));
   memset(&action, 0, sizeof(action));
   stack.ss_sp       = signal_stack;
   stack.ss_size     = sizeof(signal_stack);
   action.sa_handler = on_segv;
   action.sa_flags   = SA_ONSTACK;
   sigaltstack(&stack, NULL);
   sigaction(SIGSEGV, &action, NULL);
}

static int signals_changed(void)
{
   stack_t stack;
   struct sigaction action;
   memset(&stack, 0, sizeof(stack));
   memset(&action, 0, sizeof(action));
   sigaltstack(NULL, &stack);
   sigaction(SIGSEGV, NULL, &action);
   if (stack.ss_sp == signal_stack && !(stack.ss_flags & SS_DISABLE)
         && action.sa_handler == on_segv)
      return 0;
   fprintf(stderr, "the frontend's signal stack or handler is gone\n");
   return 1;
}
#endif

int main(int argc, char **argv)
{
   void *core;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   void *(*p_memory_data)(unsigned);
   struct retro_game_info game;
   const char *mode;
   u32 rounds;
   int k, failed;

   if (argc == 3)
      return write_hw_program(argv[1], !strcmp(argv[2], "wii"));
   if (argc < 6)
   {
      fprintf(stderr, "usage: hwregs <out.dol> gc|wii\n"
            "       hwregs <core> <dol> <system dir> <save dir> <mode> [seed] [rounds]\n"
            "modes: fuzz, fuzz-wii, fifo, fifo-wii, fifo-dual, vi, vi-wii,"
            " vi-dual, vi-modes, dsp, dsp-wii, decrementer\n");
      return 2;
   }
   system_dir   = argv[3];
   save_dir     = argv[4];
   sp1_option   = "255";
   mode         = argv[5];
   if (!strcmp(mode, "fifo-dual") || !strcmp(mode, "vi-dual"))
      cpu_thread_option = "enabled";
   if (!strncmp(mode, "vi", 2))
      aspect_option = "0"; /* what the registers make it */
   random_state = (argc > 6 ? (u32)atoi(argv[6]) : 1u) * 2654435761u | 1u;
   rounds       = argc > 7 ? (u32)atoi(argv[7]) : 300u;

   core = lib_open(argv[1]);
   if (!core)
   {
      fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(run, void (*)(void), "retro_run");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_av_info, void (*)(struct retro_system_av_info *), "retro_get_system_av_info");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");

   p_set_environment(env_cb);
   p_set_video_refresh(!strncmp(mode, "vi", 2) ? vi_video_cb : video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(!strncmp(mode, "dsp", 3) ? dsp_audio_cb : audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   signals_set();
   p_init();
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   if (!p_load_game(&game))
   {
      fprintf(stderr, "the core did not load %s\n", argv[2]);
      return 1;
   }
   for (k = 0; k < 20; k++)
      run();
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
   {
      fprintf(stderr, "the core has no RAM\n");
      return 1;
   }

   if (!strcmp(mode, "decrementer"))
      failed = decrementer();
   else if (!strcmp(mode, "vi-modes"))
      failed = vi_modes();
   else if (!strncmp(mode, "dsp", 3))
      failed = fuzz_dsp(rounds, !strcmp(mode, "dsp-wii"));
   else if (!strncmp(mode, "vi", 2))
      failed = fuzz_vi(rounds, !strcmp(mode, "vi-wii"), !strcmp(mode, "vi-dual"));
   else if (!strncmp(mode, "fifo", 4))
      failed = fuzz_fifo(rounds, !strcmp(mode, "fifo-wii"), !strcmp(mode, "fifo-dual"));
   else
      failed = fuzz_registers(rounds, !strcmp(mode, "fuzz-wii"));

   p_unload_game();
   p_deinit();
   failed |= signals_changed();
   return failed;
}
