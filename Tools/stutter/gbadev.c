/* gbadev: a GameCube program and a GBA one that talk to each other, over the
 * link cable or through the GB Player, and the frontend they run on.
 *
 *    gbadev <out.dol> <out.gba>
 *    gbadev <core> <dol> <gba> <system dir> <save dir> <mode> [seed] [rounds] [state]
 *
 * mode is
 *
 *    pad     a controller is sent every command there is, most of which it
 *            does not know: each has to end.
 *    link    GBAs on ports 2 and 3 are sent random commands. A line for each
 *            round has what they answered and a hash of the sound, and of the
 *            state where one is made.
 *    player  the GB Player, turned on and off, with random keys. A line for
 *            each round has a hash of the picture and the sound it gave. The
 *            sound's words have to have their ones first. The last state is
 *            written to the file.
 *    resume  loads that state with the GB Player off: it has to go on, with
 *            picture and sound.
 *
 * gbadev.sh runs it. The GameCube's program and most of the frontend are
 * exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

#define DEVICE_GBA ((12u << 8) | RETRO_DEVICE_JOYPAD) /* the core's */
#define SUBSYSTEM_GBPLAYER 0x101u

/* The serial interface */
#define SI_BASE 0xcc006400u
#define SI_COMMAND_START 0x34u
#define SI_BUFFER 0x80u

/* ARAM's DMA, and the GB Player's registers behind ARAM */
#define DMA_BASE 0xcc005000u
#define GBP_VIDEO 0x01100000u
#define GBP_CONTROL 0x01400000u
#define GBP_SOUND 0x01800000u
#define GBP_KEYPAD 0x01c00000u
#define GBP_IRQ 0x01d00000u
#define GBP_POWER 0x08u
#define GBP_IRQ_VIDEO 0x0100u
#define GBP_IRQ_SOUND 0x0400u
#define VIDEO_SIZE (240u * 4u * 4u)
#define SOUND_SIZE 0x1000u
#define WRITES BUFFER
#define READS (BUFFER + 0x1000u)

/* The GBA's program, at 0x080000c0 */
static const u32 gba_code[] = {
   0xe3a00301u, /*       mov  r0, #0x04000000 */
   0xe3a01b01u, /*       mov  r1, #0x400                 mode 3, a bitmap, */
   0xe3811003u, /*       orr  r1, r1, #3 */
   0xe1c010b0u, /*       strh r1, [r0]                   on the screen */
   0xe3a01080u, /*       mov  r1, #0x80 */
   0xe1c018b4u, /*       strh r1, [r0, #0x84]            sound on, */
   0xe59f1078u, /*       ldr  r1, =0xff77 */
   0xe1c018b0u, /*       strh r1, [r0, #0x80]            on both sides, */
   0xe3a01002u, /*       mov  r1, #2 */
   0xe1c018b2u, /*       strh r1, [r0, #0x82]            whole, */
   0xe59f106cu, /*       ldr  r1, =0xf080 */
   0xe1c016b8u, /*       strh r1, [r0, #0x68] */
   0xe3a01c87u, /*       mov  r1, #0x8700 */
   0xe1c016bcu, /*       strh r1, [r0, #0x6c]            of the second channel */
   0xe2802c01u, /*       add  r2, r0, #0x100 */
   0xe3a01903u, /*       mov  r1, #0xc000 */
   0xe1c213b4u, /*       strh r1, [r2, #0x34]            the link as a joybus */
   0xe3a03406u, /*       mov  r3, #0x06000000 */
   0xe3a04000u, /*       mov  r4, #0 */
   0xe2844001u, /* loop: add  r4, r4, #1 */
   0xe5925030u, /*       ldr  r5, [r2, #0x30]            the keys */
   0xe0255004u, /*       eor  r5, r5, r4 */
   0xe1a06904u, /*       mov  r6, r4, lsl #18 */
   0xe1a068a6u, /*       mov  r6, r6, lsr #17 */
   0xe18350b6u, /*       strh r5, [r3, r6]               as a pixel */
   0xe5927050u, /*       ldr  r7, [r2, #0x50]            what came last */
   0xe0277004u, /*       eor  r7, r7, r4 */
   0xe5827054u, /*       str  r7, [r2, #0x54]            goes back */
   0xe3a07007u, /*       mov  r7, #7 */
   0xe1c274b0u, /*       strh r7, [r2, #0x40] */
   0xe314003fu, /*       tst  r4, #0x3f */
   0x1afffff2u, /*       bne  loop */
   0xe1a07324u, /*       mov  r7, r4, lsr #6 */
   0xe2077003u, /*       and  r7, r7, #3 */
   0xe1a07707u, /*       mov  r7, r7, lsl #14 */
   0xe3877c02u, /*       orr  r7, r7, #0x200 */
   0xe1c078b8u, /*       strh r7, [r0, #0x88]            another sample rate */
   0xeaffffecu, /*       b    loop */
   0x0000ff77u,
   0x0000f080u
};

static u32 sound_hash = 0x811c9dc5u;
static size_t gba_audio_cb(const int16_t *samples, size_t count)
{
   sound_hash = hash(sound_hash, (const unsigned char *)samples, count * 4u);
   return count;
}

static int write_gba(const char *path)
{
   unsigned char rom[0x400];
   size_t i;
   FILE *f;
   memset(rom, 0, sizeof(rom));
   rom[0]    = 0x2e; /* b 0x080000c0 */
   rom[3]    = 0xea;
   memcpy(rom + 0xa0, "GBADEV", 6);
   rom[0xb2] = 0x96;
   for (i = 0; i < sizeof(gba_code) / sizeof(gba_code[0]) * 4u; i++)
      rom[0xc0 + i] = (unsigned char)(gba_code[i / 4] >> (i % 4 * 8));
   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   fwrite(rom, 1, sizeof(rom), f);
   fclose(f);
   return 0;
}

/* The serial interface: a command and its response, of 8 bytes, at the place returned */
static u32 si_transfer(u32 port, u32 first, u32 second, u32 out, u32 in)
{
   u32 at;
   list_length = 0;
   list_add(SI_BASE + SI_BUFFER, first);
   list_add(SI_BASE + SI_BUFFER + 4u, second);
   list_add(SI_BASE + SI_COMMAND_START, 0x80000001u | port << 1 | in << 8 | out << 16);
   if (!list_run())
      return 0;
   run();
   list_length = 0;
   list_add(SI_BASE + SI_COMMAND_START + 1u, 0);
   at = list_add(SI_BASE + SI_BUFFER + 1u, 0);
   list_add(SI_BASE + SI_BUFFER + 5u, 0);
   return list_run() ? at : 0;
}

static int pad(void)
{
   u32 command;
   for (command = 0; command < 0x100u; command++)
      if (!si_transfer(0, command << 24, 0, 1, 8))
         return 1;
   printf("the pad was sent all commands\n");
   return 0;
}

static unsigned char *state;
static size_t state_size;
static int has_state;

/* The size is another with a GBA running. */
static int save_state(void)
{
   free(state);
   state_size = p_serialize_size();
   state      = (unsigned char *)calloc(1, state_size);
   return state && p_serialize(state, state_size);
}

static void maybe_state(void)
{
   if (rnd(8) == 0)
   {
      has_state = save_state();
      printf(" state %08x", has_state ? hash(0x811c9dc5u, state, state_size) : 0u);
   }
   else if (has_state && rnd(12) == 0)
      printf(" load %d", (int)p_unserialize(state, state_size));
   printf("\n");
}

static int link_cable(u32 rounds)
{
   static const u32 commands[] = { 0x00, 0xff, 0x14, 0x15 };
   u32 answers = 0;
   u32 round;
   for (round = 0; round < rounds; round++)
   {
      const u32 port    = 1u + rnd(2);
      const u32 command = rnd(12) ? commands[rnd(4)] : rnd(0x100);
      const u32 at      = si_transfer(port, command << 24 | rnd(0x1000000), rnd(0),
            command == 0x15u ? 5 : 1, command == 0x15u ? 1 : command == 0x14u ? 5 : 3);
      if (!at)
         return 1;
      /* its first two bytes are the kind of device */
      if (command == 0 && mail_get(at) >> 16 == 0x0004u)
         answers++;
      printf("%u port %u command %02x: %08x %08x %08x sound %08x", round, port + 1u, command,
            mail_get(at - 8u), mail_get(at), mail_get(at + 8u), sound_hash);
      maybe_state();
   }
   if (!answers)
      printf("no GBA answered\n");
   return !answers;
}

/* The GB Player */

static void gbp_dma(u32 to_ram, u32 address, u32 buffer, u32 size)
{
   list_add(DMA_BASE + 0x20u, buffer);
   list_add(DMA_BASE + 0x24u, address);
   list_add(DMA_BASE + 0x28u, to_ram << 31 | size);
}

static int gbp_write(u32 address, u32 value)
{
   unsigned char *const data = ram + WRITES;
   u32 i;
   for (i = 0; i < 32; i++)
      data[i] = (unsigned char)(value >> ((3u - i % 4u) * 8u));
   list_length = 0;
   gbp_dma(0, address, WRITES, 32);
   return list_run();
}

static int gbp_read(u32 address, u32 size)
{
   list_length = 0;
   gbp_dma(1, address, READS, size);
   return list_run();
}

/* Each of the 32 bits of a side are ones and then zeros. */
static int sound_is_good(void)
{
   u32 i;
   for (i = 0; i < SOUND_SIZE / 4u; i += 8)
   {
      u32 side;
      for (side = 0; side < 2; side++)
      {
         const unsigned char *const p = ram + READS + (i + side) * 4u;
         const u32 word = (u32)p[0] << 24 | (u32)p[8] << 16 | (u32)p[16] << 8 | p[24];
         if (~word & (~word + 1u))
            return 0;
      }
   }
   return 1;
}

static u32 num_videos, num_sounds, num_colors;

/* What there is for the IRQs that are set, which are cleared */
static int gbp_round(void)
{
   u32 irq, i;
   if (!gbp_read(GBP_IRQ, 32))
      return 0;
   irq = (u32)(ram[READS + 1] << 8 | ram[READS + 3]);
   printf(" irq %04x", irq);
   if (irq & GBP_IRQ_VIDEO)
   {
      if (!gbp_read(GBP_VIDEO, VIDEO_SIZE))
         return 0;
      for (i = 0; i < VIDEO_SIZE; i++)
         num_colors += ram[READS + i] != 0;
      num_videos++;
      printf(" video %08x", hash(0x811c9dc5u, ram + READS, VIDEO_SIZE));
   }
   if (irq & GBP_IRQ_SOUND)
   {
      if (!gbp_read(GBP_SOUND, SOUND_SIZE))
         return 0;
      num_sounds++;
      printf(" sound %08x", hash(0x811c9dc5u, ram + READS, SOUND_SIZE));
      if (!sound_is_good())
      {
         printf(" is not PWM\n");
         return 0;
      }
   }
   return gbp_write(GBP_IRQ, irq);
}

static int gbp_ends(void)
{
   printf("%u pictures, %u of their bytes not black, %u sounds\n", num_videos, num_colors,
         num_sounds);
   return !num_videos || !num_colors || !num_sounds;
}

static int player(u32 rounds, const char *path)
{
   int is_on = 0;
   u32 round;
   FILE *f;
   for (round = 0; round < rounds; round++)
   {
      printf("%u", round);
      if (!is_on || rnd(40) == 0)
      {
         is_on = !is_on;
         if (!gbp_write(GBP_CONTROL, is_on ? GBP_POWER : 0))
            return 1;
      }
      if (rnd(3) == 0 && !gbp_write(GBP_KEYPAD, rnd(0x400)))
         return 1;
      if (!gbp_read(GBP_CONTROL, 32))
         return 1;
      printf(" control %02x", (unsigned)ram[READS]);
      if (!gbp_round())
         return 1;
      maybe_state();
   }
   if (!is_on && !gbp_write(GBP_CONTROL, GBP_POWER))
      return 1;
   for (round = 0; round < 10; round++)
      run();
   if (!save_state() || !(f = fopen(path, "wb")))
      return 1;
   fwrite(state, 1, state_size, f);
   fclose(f);
   return gbp_ends();
}

static int resume(const char *path)
{
   FILE *const f = fopen(path, "rb");
   u32 round;
   if (!f)
      return 1;
   fseek(f, 0, SEEK_END);
   state_size = (size_t)ftell(f);
   fseek(f, 0, SEEK_SET);
   state = (unsigned char *)calloc(1, state_size);
   if (!state)
      return 1;
   state_size = fread(state, 1, state_size, f);
   fclose(f);
   if (!p_unserialize(state, state_size))
   {
      printf("the state did not load\n");
      return 1;
   }
   /* what the state itself still has */
   if (!gbp_write(GBP_IRQ, 0xffff))
      return 1;
   for (round = 0; round < 40; round++)
   {
      printf("%u", round);
      if (!gbp_round())
         return 1;
      printf("\n");
   }
   return gbp_ends();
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
   void (*p_set_port)(unsigned, unsigned);
   void (*p_init)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   bool (*p_load_game_special)(unsigned, const struct retro_game_info *, size_t);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   void *(*p_memory_data)(unsigned);
   struct retro_game_info games[2];
   const char *mode, *path;
   u32 rounds;
   int k, failed, is_player, loaded;

   if (argc == 3)
      return write_program(argv[1]) || write_gba(argv[2]);
   if (argc < 7)
   {
      fprintf(stderr, "usage: gbadev <out.dol> <out.gba>\n"
            "       gbadev <core> <dol> <gba> <system dir> <save dir> <mode>"
            " [seed] [rounds] [state]\n");
      return 2;
   }
   system_dir   = argv[4];
   save_dir     = argv[5];
   sp1_option   = "255";
   mode         = argv[6];
   random_state = (argc > 7 ? (u32)atoi(argv[7]) : 1u) * 2654435761u | 1u;
   rounds       = argc > 8 ? (u32)atoi(argv[8]) : 200u;
   path         = argc > 9 ? argv[9] : "gbadev.state";
   is_player    = !strcmp(mode, "player") || !strcmp(mode, "resume");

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
   SYM(p_set_port, void (*)(unsigned, unsigned), "retro_set_controller_port_device");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_load_game_special, bool (*)(unsigned, const struct retro_game_info *, size_t),
         "retro_load_game_special");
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
   p_set_audio_sample_batch(gba_audio_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();
   memset(games, 0, sizeof(games));
   games[0].path = argv[3];
   games[1].path = argv[2];
   loaded        = is_player ? p_load_game_special(SUBSYSTEM_GBPLAYER, games, 2)
      : p_load_game(&games[1]);
   if (!loaded)
   {
      fprintf(stderr, "the core did not load %s\n", argv[2]);
      return 1;
   }
   p_set_port(0, RETRO_DEVICE_JOYPAD);
   if (!strcmp(mode, "link"))
   {
      p_set_port(1, DEVICE_GBA);
      p_set_port(2, DEVICE_GBA);
   }
   for (k = 0; k < 40; k++)
      run();
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
   {
      fprintf(stderr, "the core has no RAM\n");
      return 1;
   }

   if (!strcmp(mode, "pad"))
      failed = pad();
   else if (!strcmp(mode, "link"))
      failed = link_cable(rounds);
   else if (!strcmp(mode, "player"))
      failed = player(rounds, path);
   else
      failed = resume(path);

   p_unload_game();
   p_deinit();
   free(state);
   return failed;
}
