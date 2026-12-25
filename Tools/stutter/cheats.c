/* cheats: a program that only counts, the codes and patches of its INI file, and the frontend that
 * turns them on and off.
 *
 *    cheats <out.dol> <out.ini>
 *    cheats <core> <dol> <system dir> <save dir> <cpu core>
 *
 * The INI file has a code for each thing codes do, and patches. The program's registers have to be
 * the same whatever runs, and the memory what the codes on at the time, and no others, make it:
 * codes turned on before the game's first frame and later, all turned off, and in a second game.
 *
 * cpu core is the option's value, or "-" for the default.
 *
 * cheats.sh runs it. Most of the frontend is exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

/* The program's stack, two frames of it, what it counts, and what it finds in its registers */
#define STACK 0x00700000u
#define SEEN 0x10u
/* Where the codes write */
#define AREA 0x00600000u
#define AREA_SIZE 0x1000u

static const u32 program[] = {
   0x3fe08050u, /*       lis   r31, MAILBOX@h */
   0x3c208070u, /*       lis   r1, STACK@h */
   0x38010040u, /*       addi  r0, r1, 0x40 */
   0x90010000u, /*       stw   r0, 0(r1) */
   0x38010080u, /*       addi  r0, r1, 0x80 */
   0x90010040u, /*       stw   r0, 0x40(r1) */
   0x3c008000u, /*       lis   r0, LOAD_ADDRESS@h */
   0x60003100u, /*       ori   r0, r0, LOAD_ADDRESS@l */
   0x90010044u, /*       stw   r0, 0x44(r1) */
   0x7c0803a6u, /*       mtlr  r0 */
   0x3c001234u, /*       lis   r0, 0x1234 */
   0x60005678u, /*       ori   r0, r0, 0x5678 */
   0x7c0ff120u, /*       mtcrf 0xff, r0 */
   0x901f0008u, /*       stw   r0, 8(r31) */
   0x901f000cu, /*       stw   r0, 12(r31) */
   0xc81f0008u, /*       lfd   f0, 8(r31) */
   0x11a00420u, /*       ps_merge00 f13, f0, f0 */
   0x38800000u, /*       li    r4, 0 */
   0x38840001u, /* loop: addi  r4, r4, 1 */
   0x909f0000u, /*       stw   r4, 0(r31) */
   0x7ca00026u, /*       mfcr  r5 */
   0x90bf0010u, /*       stw   r5, 16(r31) */
   0x7ca802a6u, /*       mflr  r5 */
   0x90bf0014u, /*       stw   r5, 20(r31) */
   0x903f0018u, /*       stw   r1, 24(r31) */
   0xd81f0020u, /*       stfd  f0, 32(r31) */
   0xd9bf0028u, /*       stfd  f13, 40(r31) */
   0x118d6ce0u, /*       ps_merge11 f12, f13, f13 */
   0xd99f0030u, /*       stfd  f12, 48(r31) */
   0x4bffffd4u  /*       b     loop */
};

/* The codes. The text is what the cheat file has, or for an encrypted code, what it is. */
typedef struct
{
   const char *name;
   const char *lines;
   const char *text;
} code_t;

enum { ON_IN_INI, FILL, POINTER, ADD, IF_EQUAL, IF_NOT, IF_UNTIL, IF_ALL, SLIDE, COPY,
   COPY_POINTERS, BAD, LAST, ENCRYPTED, NUM_AR };

static const code_t ar_codes[NUM_AR] = {
   { "on", "04600800 0A0A0A0A", NULL },
   { "fill", "00600001 000003AB\n02600010 00021234\n04600020 DEADBEEF", NULL },
   { "pointer", "40600100 000010CD\n42600100 0010BEEF\n44600100 01020304", NULL },
   { "add", "80600033 00000001\n82600036 00000002\n84600038 FFFFFFFF\n8660003C 00000002", NULL },
   { "one line", "0C600040 00000001\n04600044 11111111\n04600048 22222222", NULL },
   { "two lines", "50600043 00000001\n0460004C 11111111\n04600050 22222222\n04600054 33333333",
      NULL },
   { "until", "8C600040 00000001\n04600058 11111111\n00000000 40000000\n0460005C 22222222", NULL },
   { "all", "CC600040 00000001\n04600060 11111111\n00000000 40000000\n04600064 22222222", NULL },
   { "slide", "00000000 84600200\n00000010 02030002\n00000000 80600240\n00000020 FF04FFFF\n"
         "00000000 84600220\n00000010 FF020001", NULL },
   { "copy", "00000000 86600400\n00600300 0000012C", NULL },
   { "copy by pointers", "00000000 86600104\n00600108 01000010", NULL },
   { "bad", "04600070 55555555\nC4600074 00000000\n04600078 55555555", NULL },
   { "last", "0460007C 66666666", NULL },
   { "encrypted", "WRC9-09U5-30HCC\nV2MD-QHNU-XXBC7\nM773-N7K4-04G7P",
      "04600900 CAFE0001+04600904 CAFE0002" }
};

enum { GECKO_ON_IN_INI, GECKO_WRITES, GECKO_SPACES, GECKO_OTHER_LINES, GECKO_LARGE, NUM_GECKO };

static char large_code[230 * 18 + 1];
static code_t gecko_codes[NUM_GECKO] = {
   { "gecko on", "04600A00 0A0A0A0A", NULL },
   { "gecko writes", "04600500 12345678\n02600504 0001ABCD\n06600510 00000008\n01020304 05060708",
      NULL },
   { "gecko spaces", "04600520  87654321 a comment", NULL },
   { "gecko other lines", "*a note\nnot a line\n04600528 00000001\n04600530 XXXXXXXX\n"
         "04600534 00000002", "04600528 00000001+04600534 00000002" },
   { "gecko large", large_code, NULL }
};

static const char ini_patches[] =
   "[OnFrame]\n"
   "$patch\n"
   "0x80600600:dword:0x11223344\n"
   "0x80600604:word:0x5566\n"
   "0x80600607:byte:0x77\n"
   "0x80600609:dword:0x8899AABB # over two words\n"
   "0x80600610:dword:0x1:0x0\n"
   "0x80600614:dword:0x1:0x2\n"
   "0x80600618:word:0x1:0x0\n"
   "0x8060061A:byte:0x1:0x2\n"
   "0x4:dword:0x5:0x6\n"
   "not:a:patch\n"
   "0x80600620:dword\n"
   "$empty\n"
   "$off\n"
   "0x80600624:dword:0x1\n"
   "[OnFrame_Enabled]\n"
   "$patch\n"
   "$empty\n";

static u32 read32(u32 at)
{
   return (u32)ram[at] << 24 | (u32)ram[at + 1] << 16 | (u32)ram[at + 2] << 8 | ram[at + 3];
}

static void put(u32 at, u32 v)
{
   ram[at]     = (unsigned char)(v >> 24);
   ram[at + 1] = (unsigned char)(v >> 16);
   ram[at + 2] = (unsigned char)(v >> 8);
   ram[at + 3] = (unsigned char)v;
}

/* More lines than there is room for behind the code handler with others, but not alone */
static void make_large_code(void)
{
   int i;
   char *out = large_code;
   for (i = 0; i < 230; i++)
      out += sprintf(out, "%s04600%03X %08X", i ? "\n" : "", 0xb00 + i * 4 % 0x400, i + 1);
}

static int write_files(const char *dol, const char *ini)
{
   u32 header[64];
   u32 i;
   FILE *f = fopen(dol, "wb");
   if (!f)
      return 2;
   memset(header, 0, sizeof(header));
   header[0]  = 0x100;
   header[18] = LOAD_ADDRESS;
   header[36] = (sizeof(program) + 31) & ~31u;
   header[56] = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < header[36] / 4; i++)
      put32(f, i < sizeof(program) / 4 ? program[i] : 0);
   if (fclose(f) || !(f = fopen(ini, "wb")))
      return 2;
   fprintf(f, "%s[ActionReplay]\n", ini_patches);
   for (i = 0; i < NUM_AR; i++)
      fprintf(f, "$%s\n%s\n", ar_codes[i].name, ar_codes[i].lines);
   fprintf(f, "[ActionReplay_Enabled]\n$on\n[Gecko]\n");
   for (i = 0; i < NUM_GECKO; i++)
      fprintf(f, "$%s [someone]\n%s\n", gecko_codes[i].name, gecko_codes[i].lines);
   fprintf(f, "[Gecko_Enabled]\n$gecko on\n");
   return fclose(f) ? 2 : 0;
}

static const char *cpu_core;
static int failed;

static bool cheats_env_cb(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_GET_VARIABLE)
   {
      struct retro_variable *const v = (struct retro_variable *)data;
      if (!strcmp(v->key, "dolphin_cpu_core") && cpu_core[0] != '-')
         v->value = cpu_core;
      else if (!strcmp(v->key, "dolphin_cpu_clock_rate"))
         v->value = "0.05"; /* the program waits most of the time */
      else if (!strcmp(v->key, "dolphin_cheats_enabled")
            || !strcmp(v->key, "dolphin_cheats_import"))
         v->value = "enabled";
      else
         return env_cb(cmd, data);
      return true;
   }
   return env_cb(cmd, data);
}

static void (*p_cheat_set)(unsigned, bool, const char *);
static void (*p_cheat_reset)(void);

static void turn_on(const code_t *code)
{
   static char text[sizeof(large_code)];
   char *c;
   strcpy(text, code->text ? code->text : code->lines);
   for (c = text; *c; c++)
   {
      if (*c == '\n')
         *c = '+';
   }
   p_cheat_set(0, true, text);
}

static void expect(const char *what, u32 at, u32 value)
{
   if (read32(at) == value)
      return;
   printf("FAIL %s: %08x at %08x, not %08x\n", what, read32(at), at, value);
   failed = 1;
}

static void run_frames(int count)
{
   const u32 before = read32(MAILBOX);
   while (count--)
      run();
   if (read32(MAILBOX) == before)
   {
      printf("FAIL the program stopped\n");
      failed = 1;
   }
   expect("cr", MAILBOX + SEEN, 0x12345678u);
   expect("lr", MAILBOX + SEEN + 4, LOAD_ADDRESS);
   expect("r1", MAILBOX + SEEN + 8, STACK | 0x80000000u);
   expect("f0", MAILBOX + SEEN + 16, 0x12345678u);
   expect("f13", MAILBOX + SEEN + 28, 0x12345678u);
   expect("f13's second half", MAILBOX + SEEN + 32, 0x12345678u);
}

/* From memory that is empty, with only these on */
static void start(const code_t *a, const code_t *b, const code_t *c)
{
   p_cheat_reset();
   run_frames(2);
   memset(ram + AREA, 0, AREA_SIZE);
   put(AREA + 0x100, 0x80600180u);
   put(AREA + 0x104, 0x80600380u);
   put(AREA + 0x108, 0x80600310u);
   if (a)
      turn_on(a);
   if (b)
      turn_on(b);
   if (c)
      turn_on(c);
}

#define AR(n) (&ar_codes[n])
#define GECKO(n) (&gecko_codes[n])

static void check_patches(const char *when)
{
   expect(when, AREA + 0x600, 0x11223344u);
   expect(when, AREA + 0x604, 0x55660077u);
   expect(when, AREA + 0x608, 0x008899aau);
   expect(when, AREA + 0x60c, 0xbb000000u);
   expect(when, AREA + 0x610, 1);
   expect(when, AREA + 0x614, 0);
   expect(when, AREA + 0x618, 0x00010000u);
   expect(when, AREA + 0x624, 0);
}

static void check_codes(void)
{
   u32 i, first;

   start(AR(FILL), NULL, NULL);
   run_frames(3);
   check_patches("patches with cheats");
   expect("an INI file's code that was turned off", AREA + 0x800, 0);
   expect("an INI file's Gecko code that was turned off", AREA + 0xa00, 0);
   expect("8-bit fill", AREA, 0x00abababu);
   expect("8-bit fill", AREA + 4, 0xab000000u);
   expect("16-bit fill", AREA + 0x10, 0x12341234u);
   expect("16-bit fill", AREA + 0x14, 0x12340000u);
   expect("32-bit write", AREA + 0x20, 0xdeadbeefu);

   start(AR(POINTER), NULL, NULL);
   run_frames(3);
   expect("8-bit write to pointer", AREA + 0x190, 0xcd000000u);
   expect("16-bit write to pointer", AREA + 0x1a0, 0xbeef0000u);
   expect("32-bit write to pointer", AREA + 0x180, 0x01020304u);

   start(AR(ADD), NULL, NULL);
   run_frames(3);
   first = read32(AREA + 0x30);
   run_frames(4);
   expect("8-bit add", AREA + 0x30, first + 4);
   expect("16-bit add", AREA + 0x34, read32(AREA + 0x30) * 2);
   expect("32-bit add", AREA + 0x38, 0u - read32(AREA + 0x30));
   {
      const float total = (float)(read32(AREA + 0x30) * 2);
      u32 bits;
      memcpy(&bits, &total, sizeof(bits));
      expect("floating point add", AREA + 0x3c, bits);
   }

   for (i = 0; i < 2; i++)
   {
      start(AR(IF_EQUAL), AR(IF_NOT), AR(IF_UNTIL));
      turn_on(AR(IF_ALL));
      put(AREA + 0x40, i);
      run_frames(3);
      expect("one line", AREA + 0x44, i ? 0x11111111u : 0);
      expect("one line", AREA + 0x48, 0x22222222u);
      /* byte 0x43 is the value's: not equal to 1 */
      expect("two lines", AREA + 0x4c, i ? 0 : 0x11111111u);
      expect("two lines", AREA + 0x50, i ? 0 : 0x22222222u);
      expect("two lines", AREA + 0x54, 0x33333333u);
      expect("until", AREA + 0x58, i ? 0x11111111u : 0);
      expect("until", AREA + 0x5c, 0x22222222u);
      expect("all", AREA + 0x60, i ? 0x11111111u : 0);
      expect("all", AREA + 0x64, i ? 0x22222222u : 0);
   }

   start(AR(SLIDE), NULL, NULL);
   run_frames(3);
   expect("slide", AREA + 0x200, 0x10u);
   expect("slide", AREA + 0x208, 0x12u);
   expect("slide", AREA + 0x210, 0x14u);
   expect("slide", AREA + 0x218, 0);
   expect("slide down", AREA + 0x224, 0x0fu);
   expect("slide back", AREA + 0x23c, 0x001d1e1fu);
   expect("slide back", AREA + 0x240, 0x20000000u);

   start(AR(COPY), AR(COPY_POINTERS), NULL);
   for (i = 0; i < 0x100; i += 4)
      put(AREA + 0x300 + i, i * 0x01010101u + 0x00010203u);
   put(AREA + 0x380, 0);
   run_frames(3);
   expect("copy", AREA + 0x410, 0x10111213u);
   expect("copy by pointers", AREA + 0x380, 0x10111213u);
   expect("copy's end", AREA + 0x4fc, 0xfcfdfeffu);

   start(AR(BAD), AR(LAST), NULL);
   run_frames(3);
   expect("before a line that fails", AREA + 0x70, 0x55555555u);
   expect("after a line that fails", AREA + 0x78, 0);
   expect("the code after one that fails", AREA + 0x7c, 0x66666666u);
   put(AREA + 0x70, 0);
   put(AREA + 0x7c, 0);
   run_frames(3);
   expect("a code that failed", AREA + 0x70, 0);
   expect("the code after it", AREA + 0x7c, 0x66666666u);

   start(AR(ENCRYPTED), NULL, NULL);
   run_frames(3);
   expect("encrypted", AREA + 0x900, 0xcafe0001u);
   expect("encrypted", AREA + 0x904, 0xcafe0002u);

   start(GECKO(GECKO_WRITES), GECKO(GECKO_SPACES), GECKO(GECKO_OTHER_LINES));
   put(0, 0x47414d45u);
   run_frames(4);
   expect("Gecko write", AREA + 0x500, 0x12345678u);
   expect("Gecko 16-bit fill", AREA + 0x504, 0xabcdabcdu);
   expect("Gecko string", AREA + 0x510, 0x01020304u);
   expect("Gecko string", AREA + 0x514, 0x05060708u);
   expect("Gecko line with two spaces", AREA + 0x520, 0x87654321u);
   expect("Gecko after another line", AREA + 0x528, 1);
   expect("Gecko after another line", AREA + 0x534, 2);
   expect("a line that is no code", AREA + 0x530, 0);
   expect("the game's ID", 0, 0x47414d45u);
   /* The code handler's stack frame, on 16 bytes, and the one it is below */
   expect("the stack", STACK - 0x200, (STACK - 0x1f8) | 0x80000000u);
   expect("the stack", STACK - 0x1f8, STACK | 0x80000000u);

   start(GECKO(GECKO_LARGE), NULL, NULL);
   run_frames(4);
   expect("a large Gecko code", AREA + 0xb00 + 228 * 4 % 0x400, 229);

   start(NULL, NULL, NULL);
   run_frames(4);
   check_patches("patches without cheats");
   for (i = 0; i < AREA_SIZE; i += 4)
   {
      if ((i < 0x100 || i >= 0x10c) && (i < 0x600 || i >= 0x620))
         expect("nothing on", AREA + i, 0);
   }
}

int main(int argc, char **argv)
{
   void *core;
   struct retro_game_info game;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   void (*p_deinit)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   void (*p_unload_game)(void);
   void *(*p_memory_data)(unsigned);
   int round;

   make_large_code();
   if (argc == 3)
      return write_files(argv[1], argv[2]);
   if (argc < 6 || !(core = lib_open(argv[1])))
   {
      fprintf(stderr, "usage: cheats <out.dol> <out.ini>\n"
            "       cheats <core> <dol> <system dir> <save dir> <cpu core>\n");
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
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");
   SYM(p_cheat_set, void (*)(unsigned, bool, const char *), "retro_cheat_set");
   SYM(p_cheat_reset, void (*)(void), "retro_cheat_reset");
   SYM(run, void (*)(void), "retro_run");

   system_dir        = argv[3];
   save_dir          = argv[4];
   cpu_core          = argv[5];
   cpu_thread_option = "disabled";
   setvbuf(stdout, NULL, _IONBF, 0);
   p_set_environment(cheats_env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();

   for (round = 0; round < 2; round++)
   {
      int i;
      memset(&game, 0, sizeof(game));
      game.path = argv[2];
      if (!p_load_game(&game))
      {
         fprintf(stderr, "the core did not load %s\n", argv[2]);
         return 1;
      }
      /* As the INI file says, or as the frontend does before the first frame */
      if (round)
      {
         p_cheat_reset();
         turn_on(AR(LAST));
         turn_on(GECKO(GECKO_SPACES));
      }
      for (i = 0; i < 10; i++)
         run();
      ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
      if (!ram)
      {
         fprintf(stderr, "the core has no RAM\n");
         return 1;
      }
      run_frames(3);
      check_patches("patches from the start");
      expect("on in the INI file", AREA + 0x800, round ? 0 : 0x0a0a0a0au);
      expect("Gecko, on in the INI file", AREA + 0xa00, round ? 0 : 0x0a0a0a0au);
      expect("on before the first frame", AREA + 0x7c, round ? 0x66666666u : 0);
      expect("Gecko, on before the first frame", AREA + 0x520, round ? 0x87654321u : 0);
      if (!round)
         check_codes();
      p_unload_game();
   }
   p_deinit();
   printf("%s\n", failed ? "failed" : "done");
   return failed;
}
