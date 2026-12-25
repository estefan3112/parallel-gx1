/* hwregs: a GameCube or Wii program that does what it is given in RAM with
 * the hardware's registers, its decrementer and its gather pipe, and the
 * frontend that gives it.
 *
 *    hwregs <out.dol> gc|wii
 *    hwregs <core> <dol> <system dir> <save dir> fuzz|fuzz-wii|decrementer [seed] [rounds]
 *
 *    fuzz         random accesses of the processor interface, the audio
 *                 interface and the gather pipe, with states saved and
 *                 loaded in between; fuzz-wii has the IPC with IOS as well.
 *                 A line for each round has a hash of all that was read, of
 *                 the FIFO and of the state: the same for two cores.
 *    decrementer  is given values, and has to count each down to 0 in the
 *                 time that takes, however large it is.
 *
 * hwregs.sh runs it. Most of the frontend is exidev.c's, and so is the
 * program but for two addresses in the list: a value for DEC_SET goes to the
 * decrementer, and one for DEC_GET comes from there.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

#define DEC_SET 0x4u
#define DEC_GET 0x8u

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

/* As the time base, a quarter of the bus clock */
#define DEC_FREQUENCY 40500000u

/* D-form ones and mtspr 0x7c0003a6 or mfspr 0x7c0002a6, with DEC, 22 */
#define SPR_DEC (22u << 16)

static int write_hw_program(const char *path, int is_wii)
{
   u32 header[64];
   u32 idle, next, advance, i, text_size;
   u32 to_done, to_load, to_set, to_get;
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

static int fuzz_registers(u32 rounds, int is_wii)
{
   const size_t size    = p_serialize_size();
   unsigned char *state = (unsigned char *)calloc(1, size);
   int has_state        = 0;
   u32 round, i;
   if (!state)
      return 1;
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
      {
         has_state = p_serialize(state, size);
         printf(" state %08x", has_state ? hash(0x811c9dc5u, state, size) : 0u);
      }
      else if (has_state && rnd(12) == 0)
         printf(" load %d", (int)p_unserialize(state, size));
      printf("\n");
   }
   free(state);
   return round != rounds;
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
            "       hwregs <core> <dol> <system dir> <save dir> fuzz|fuzz-wii|decrementer"
            " [seed] [rounds]\n");
      return 2;
   }
   system_dir   = argv[3];
   save_dir     = argv[4];
   sp1_option   = "255";
   mode         = argv[5];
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
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");

   p_set_environment(env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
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
   else
      failed = fuzz_registers(rounds, !strcmp(mode, "fuzz-wii"));

   p_unload_game();
   p_deinit();
   return failed;
}
