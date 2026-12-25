/* hlefunc: a program that calls the functions the core emulates, and the frontend it runs on.
 *
 *    hlefunc <out.elf>
 *    hlefunc <core> <elf> <system dir> <save dir> print|fixed|fuzz <cpu core> [seed]
 *
 * The program has functions with the names of those a game prints with, and calls whatever it is
 * given, with registers it is given.
 *
 *    print  what they are given to print has to be logged as printf would print it: by each
 *           function, with the arguments in registers, on the stack and in a va_list.
 *    fixed  the functions at fixed addresses: the cheat code handler's start, which has the
 *           instructions compiled again in its first frames, the way back from it, and the exit
 *           to the loader. They are there with every CPU core; what prints is not.
 *    fuzz   prints random formats and arguments, for the lines to be compared.
 *
 * cpu core is the option's value, or "-" for the default.
 *
 * hlefunc.sh runs it. Most of the frontend is exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on Windows. */
#include <stdarg.h>
#define main exidev_main
#include "exidev.c"
#undef main

typedef unsigned char u8_t;

/* What the program calls: the function, r1, cr, r3 to r10 and f1 to f8 */
#define CALLS (MAILBOX + 0x100u)
#define CALL_SIZE 112u
#define CALL_STACK 4u
#define CALL_CR 8u
#define CALL_GPR 16u
#define CALL_FPR 48u
/* What it has after a call */
#define AFTER_R1 0x10u
#define AFTER_CR 0x14u
#define AFTER_F0 0x18u
#define AFTER_F13 0x20u

static const u32 program[] = {
   0x3fe08050u, /*       lis   r31, MAILBOX@h */
   0x801f0000u, /* wait: lwz   r0, 0(r31) */
   0x2c000000u, /*       cmpwi r0, 0 */
   0x4182fff8u, /*       beq   wait */
   0x38000000u, /*       li    r0, 0 */
   0x901f0000u, /*       stw   r0, 0(r31) */
   0x3bdf0100u, /*       addi  r30, r31, 0x100 */
   0x801e0000u, /* next: lwz   r0, 0(r30) */
   0x2c000000u, /*       cmpwi r0, 0 */
   0x41820078u, /*       beq   done */
   0x7c0903a6u, /*       mtctr r0 */
   0xc83e0030u, /*       lfd   f1, 48(r30) */
   0xc85e0038u,
   0xc87e0040u,
   0xc89e0048u,
   0xc8be0050u,
   0xc8de0058u,
   0xc8fe0060u,
   0xc91e0068u, /*       lfd   f8, 104(r30) */
   0x801e0008u, /*       lwz   r0, 8(r30) */
   0x7c0ff120u, /*       mtcrf 0xff, r0 */
   0x803e0004u, /*       lwz   r1, 4(r30) */
   0x807e0010u, /*       lwz   r3, 16(r30) */
   0x809e0014u,
   0x80be0018u,
   0x80de001cu,
   0x80fe0020u,
   0x811e0024u,
   0x813e0028u,
   0x815e002cu, /*       lwz   r10, 44(r30) */
   0x4e800421u, /*       bctrl */
   0x903f0010u, /*       stw   r1, 16(r31) */
   0x7c000026u, /*       mfcr  r0 */
   0x901f0014u, /*       stw   r0, 20(r31) */
   0xd81f0018u, /*       stfd  f0, 24(r31) */
   0xd9bf0020u, /*       stfd  f13, 32(r31) */
   0x3bde0070u, /*       addi  r30, r30, 112 */
   0x4bffff88u, /*       b     next */
   0x4e800020u, /*       (not run) */
   0x807f0004u, /* done: lwz   r3, 4(r31) */
   0x38630001u, /*       addi  r3, r3, 1 */
   0x907f0004u, /*       stw   r3, 4(r31) */
   0x4bffff5cu  /*       b     wait */
};
#define RETURN_ADDRESS (LOAD_ADDRESS + 31u * 4u)
#define BLR 0x4e800020u

/* Its functions, each a blr */
#define FUNCTIONS (LOAD_ADDRESS + 0x200u)
enum
{
   F_OSPANIC, F_OSREPORT, F_VPRINTF, F_PRINTF, F_VDPRINTF, F_DPRINTF, F_VFPRINTF, F_FPRINTF,
   F_BLANK, F_WRITE_CONSOLE, F_NOT_HOOKED, F_COUNT
};
static const char *const function_names[F_COUNT] = {
   "OSPanic", "OSReport", "vprintf", "printf", "vdprintf", "dprintf", "vfprintf", "fprintf",
   "___blank", "__write_console", "main"
};
#define FUNCTION(f) (FUNCTIONS + 16u * (u32)(f))

/* ---- The program's file: one segment, and sections for the symbols */

static u8_t elf[0x2000];

static void elf16(u32 at, u32 v)
{
   elf[at]     = (u8_t)(v >> 8);
   elf[at + 1] = (u8_t)v;
}

static void elf32(u32 at, u32 v)
{
   elf16(at, v >> 16);
   elf16(at + 2, v & 0xffffu);
}

static int write_elf(const char *path)
{
   const u32 sections = 0x34 + 0x20, code = 0x200, symbols = 0x800, names = 0xa00;
   u32 name = 1, i;
   FILE *f;

   memcpy(elf, "\177ELF\1\2\1", 7);
   elf16(0x10, 2);
   elf16(0x12, 20);
   elf32(0x14, 1);
   elf32(0x18, LOAD_ADDRESS);
   elf32(0x1c, 0x34);
   elf32(0x20, sections);
   elf16(0x28, 0x34);
   elf16(0x2a, 0x20);
   elf16(0x2c, 1);
   elf16(0x2e, 0x28);
   elf16(0x30, 4);
   elf16(0x32, 3);

   elf32(0x34, 1); /* loaded */
   elf32(0x38, code);
   elf32(0x3c, LOAD_ADDRESS);
   elf32(0x40, LOAD_ADDRESS);
   elf32(0x44, 0x400);
   elf32(0x48, 0x400);
   elf32(0x4c, 5);
   for (i = 0; i < sizeof(program) / sizeof(program[0]); i++)
      elf32(code + i * 4, program[i]);
   for (i = 0; i < F_COUNT; i++)
      elf32(code + 0x200 + i * 16, BLR);

   /* Section 1 the code, 2 the symbols, 3 all names */
   memcpy(elf + names + 0x180, ".text\0.symtab\0.strtab", 22);
   for (i = 1; i < 4; i++)
   {
      static const u32 fields[3][4] = {
         { 0x180, 1, 0x200, 0x400 },
         { 0x186, 2, 0x800, 16 * (F_COUNT + 1) },
         { 0x18e, 3, 0xa00, 0x200 }
      };
      const u32 at = sections + i * 0x28;
      elf32(at, fields[i - 1][0]);
      elf32(at + 0x04, fields[i - 1][1]);
      elf32(at + 0x0c, i == 1 ? LOAD_ADDRESS : 0);
      elf32(at + 0x10, fields[i - 1][2]);
      elf32(at + 0x14, fields[i - 1][3]);
      elf32(at + 0x18, i == 2 ? 3 : 0);
      elf32(at + 0x24, i == 2 ? 16 : 0);
   }
   for (i = 0; i < F_COUNT; i++)
   {
      const u32 at = symbols + (i + 1) * 16;
      elf32(at, name);
      elf32(at + 4, FUNCTION(i));
      elf32(at + 8, 4);
      elf[at + 12] = 0x12; /* a global function */
      elf16(at + 14, 1);
      memcpy(elf + names + name, function_names[i], strlen(function_names[i]) + 1);
      name += (u32)strlen(function_names[i]) + 1;
   }

   f = fopen(path, "wb");
   if (!f || fwrite(elf, 1, sizeof(elf), f) != sizeof(elf) || fclose(f))
   {
      fprintf(stderr, "cannot write %s\n", path);
      return 2;
   }
   return 0;
}

/* ---- The frontend */

static const char *cpu_core;
static bool wants_shutdown;
static char printed[4096]; /* the last line of the game's, and how many */
static int num_printed;
static bool shows_lines;

static void game_log_cb(enum retro_log_level level, const char *format, ...)
{
   char line[4096];
   const char *text;
   va_list args;
   (void)level;
   va_start(args, format);
   vsprintf(line, format, args);
   va_end(args);
   fputs(line, stderr);
   /* <time> <file>:<line> <level>[<type>]: <lr>-><pc>| <text> */
   text = strstr(line, "->");
   if (!text || strlen(text) < 12 || text[10] != '|' || !strstr(line, "HLE_OS"))
      return;
   strcpy(printed, text + 12);
   if (printed[0] && printed[strlen(printed) - 1] == '\n')
      printed[strlen(printed) - 1] = '\0';
   num_printed++;
   if (shows_lines)
      printf("%s\n", printed);
}

static bool game_env_cb(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_GET_LOG_INTERFACE)
   {
      ((struct retro_log_callback *)data)->log = game_log_cb;
      return true;
   }
   if (cmd == RETRO_ENVIRONMENT_SHUTDOWN)
   {
      wants_shutdown = true;
      return true;
   }
   if (cmd == RETRO_ENVIRONMENT_GET_VARIABLE)
   {
      struct retro_variable *const v = (struct retro_variable *)data;
      if (!strcmp(v->key, "dolphin_cpu_core") && cpu_core[0] != '-')
      {
         v->value = cpu_core;
         return true;
      }
      /* The program waits most of the time */
      if (!strcmp(v->key, "dolphin_cpu_clock_rate"))
      {
         v->value = "0.05";
         return true;
      }
      /* The exit to the loader is there without cheats */
      if (!strcmp(v->key, "dolphin_cheats_enabled"))
      {
         v->value = "disabled";
         return true;
      }
   }
   return env_cb(cmd, data);
}

/* ---- Calls: arguments go where the PowerPC's ABI has them */

#define HEAP 0x00600000u
#define STACK 0x00700000u
#define FILES 0x00710000u
#define VA_LIST 0x00720000u
#define VIRTUAL 0x80000000u

static u32 heap;
static u32 gprs[8], num_gprs;
static double fprs[8];
static u32 num_fprs;
static u32 stack_at;

static void ram32(u32 at, u32 v)
{
   ram[at]     = (u8_t)(v >> 24);
   ram[at + 1] = (u8_t)(v >> 16);
   ram[at + 2] = (u8_t)(v >> 8);
   ram[at + 3] = (u8_t)v;
}

static u32 read32(u32 at)
{
   return (u32)ram[at] << 24 | (u32)ram[at + 1] << 16 | (u32)ram[at + 2] << 8 | ram[at + 3];
}

static void ram_double(u32 at, double v)
{
   u32 words[2];
   const u32 one = 1;
   const int low = *(const u8_t *)&one; /* the host's low word is first */
   memcpy(words, &v, sizeof(words));
   ram32(at, words[low]);
   ram32(at + 4, words[!low]);
}

static u32 guest_bytes(const void *data, size_t size)
{
   const u32 at = heap;
   memcpy(ram + at, data, size);
   heap += (u32)(size + 7) & ~7u;
   return at | VIRTUAL;
}

static u32 guest_string(const char *s) { return guest_bytes(s, strlen(s) + 1); }

static void arg_u32(u32 v)
{
   if (num_gprs < 8)
      gprs[num_gprs++] = v;
   else
   {
      ram32(stack_at, v);
      stack_at += 4;
   }
}

static void arg_u64(u32 high, u32 low)
{
   if (num_gprs & 1)
      num_gprs++;
   if (num_gprs < 8)
   {
      gprs[num_gprs++] = high;
      gprs[num_gprs++] = low;
      return;
   }
   stack_at = (stack_at + 7) & ~7u;
   ram32(stack_at, high);
   ram32(stack_at + 4, low);
   stack_at += 8;
}

static void arg_double(double v)
{
   if (num_fprs < 8)
   {
      fprs[num_fprs++] = v;
      return;
   }
   stack_at = (stack_at + 7) & ~7u;
   ram_double(stack_at, v);
   stack_at += 8;
}

/* i a word, l two of them, f a double, s a string, w a UTF-16 one (as bytes) */
static void put_args(const char *types, va_list args)
{
   for (; *types; types++)
   {
      if (*types == 'i')
         arg_u32(va_arg(args, u32));
      else if (*types == 'l')
      {
         const u32 high = va_arg(args, u32);
         arg_u64(high, va_arg(args, u32));
      }
      else if (*types == 'f')
         arg_double(va_arg(args, double));
      else if (*types == 's')
         arg_u32(guest_string(va_arg(args, const char *)));
      else
         arg_u32(guest_bytes(va_arg(args, const char *), 16));
   }
}

/* Runs the program until it made the call; r1 is the stack's */
static bool make_call(u32 function, u32 r1)
{
   const u32 done = read32(MAILBOX + 4);
   int i;
   ram32(CALLS, function);
   ram32(CALLS + CALL_STACK, r1);
   ram32(CALLS + CALL_CR, num_fprs ? 0x02000000u : 0);
   for (i = 0; i < 8; i++)
   {
      ram32(CALLS + CALL_GPR + (u32)i * 4, gprs[i]);
      ram_double(CALLS + CALL_FPR + (u32)i * 8, fprs[i]);
   }
   ram32(CALLS + CALL_SIZE, 0);
   ram32(MAILBOX, 1);
   for (i = 0; i < 20 && read32(MAILBOX + 4) == done; i++)
      run();
   return read32(MAILBOX + 4) != done;
}

static void begin_args(void)
{
   heap     = HEAP;
   num_gprs = num_fprs = 0;
   stack_at = STACK + 8;
   memset(gprs, 0, sizeof(gprs));
   memset(fprs, 0, sizeof(fprs));
}

/* The arguments after the format as a va_list, in the next register */
static void make_va_list(u32 used)
{
   const u32 area = VA_LIST + 0x100;
   u32 i;
   for (i = 0; i < 8; i++)
   {
      ram32(area + i * 4, gprs[i]);
      ram_double(area + 32 + i * 8, fprs[i]);
   }
   ram[VA_LIST]     = (u8_t)used;
   ram[VA_LIST + 1] = 0;
   ram32(VA_LIST + 4, (STACK + 8) | VIRTUAL);
   ram32(VA_LIST + 8, area | VIRTUAL);
   for (i = used; i < 8; i++)
      gprs[i] = 0xdeadbeefu;
   gprs[used] = VA_LIST | VIRTUAL;
}

/* The ways to print a format */
enum
{
   WAY_FORMAT, WAY_TYPE, WAY_THIS, WAY_THIS_TYPE, WAY_VPRINTF, WAY_DPRINTF, WAY_VDPRINTF,
   WAY_FPRINTF, WAY_FPRINTF_WII, WAY_VFPRINTF, WAY_COUNT
};

static bool print_v(int way, const char *format, const char *types, va_list args)
{
   static const int functions[WAY_COUNT] = {
      F_OSREPORT, F_PRINTF, F_BLANK, F_BLANK, F_VPRINTF, F_DPRINTF, F_VDPRINTF, F_FPRINTF,
      F_FPRINTF, F_VFPRINTF
   };
   bool is_v = false;

   begin_args();
   memset(ram + FILES, 0, 32);
   switch (way)
   {
      case WAY_TYPE:
         arg_u32(2);
         break;
      case WAY_THIS_TYPE:
         arg_u32(FILES | VIRTUAL);
         arg_u32(3);
         break;
      case WAY_THIS:
         arg_u32(FILES | VIRTUAL);
         break;
      case WAY_VDPRINTF:
         is_v = true;
         arg_u32(2);
         break;
      case WAY_DPRINTF:
         arg_u32(1);
         break;
      case WAY_FPRINTF_WII:
         ram[FILES + 3] = 2;
         arg_u32(FILES | VIRTUAL);
         break;
      case WAY_FPRINTF:
      case WAY_VFPRINTF:
         is_v            = way == WAY_VFPRINTF;
         ram[FILES + 15] = 1;
         arg_u32(FILES | VIRTUAL);
         break;
      case WAY_VPRINTF:
         is_v = true;
         break;
      default:
         break;
   }
   arg_u32(guest_string(format));
   {
      const u32 used = num_gprs;
      put_args(types, args);
      if (is_v)
         make_va_list(used);
   }
   printed[0]  = '\0';
   num_printed = 0;
   return make_call(FUNCTION(functions[way]), STACK | VIRTUAL);
}

static bool print(int way, const char *format, const char *types, ...)
{
   bool ok;
   va_list args;
   va_start(args, types);
   ok = print_v(way, format, types, args);
   va_end(args);
   return ok;
}

static int fail(const char *what, const char *expected)
{
   printf("FAIL %s: %d lines, \"%.200s\", not \"%.200s\"\n", what, num_printed, printed, expected);
   return 1;
}

static int check(const char *expected, const char *format, const char *types, ...)
{
   int failed = 0, way;
   for (way = 0; way < WAY_COUNT; way++)
   {
      va_list args;
      bool ok;
      va_start(args, types);
      ok = print_v(way, format, types, args);
      va_end(args);
      if (!ok || num_printed != 1 || strcmp(printed, expected))
      {
         printf("way %d ", way);
         failed |= fail(format, expected);
      }
   }
   return failed;
}

#define U(v) ((u32)(v))

static int check_print(void)
{
   static char large[3000];
   int failed = 0;
   size_t i;

   failed |= check("hello", "hello\n", "");
   failed |= check("one\n", "one\n\n", "");
   failed |= check("-5 7 4000000000", "%d %i %u", "iii", U(-5), 7u, 4000000000u);
   failed |= check("[   -5][-5   ][-0005][+5][ 5]", "[%5d][%-5d][%05d][%+d][% d]", "iiiii", U(-5),
         U(-5), U(-5), 5u, 5u);
   failed |= check("0xff FF 0377 000000ff", "%#x %X %#o %08x", "iiii", 255u, 255u, 255u, 255u);
   failed |= check("-1 -2 65535 254", "%hd %hhd %hu %hhu", "iiii", 0x1ffffu, 0x1feu, 0x1ffffu,
         0x1feu);
   failed |= check("1 -2 123456789abcdef0", "%d %lld %llx", "ill", 1u, U(-1), U(-2), 0x12345678u,
         0x9abcdef0u);
   failed |= check("abc|     abc|abc     |ab|      ab", "%s|%8s|%-8s|%.2s|%8.2s", "sssss", "abc",
         "abc", "abc", "abc", "abc");
   failed |= check("|b 1", "%.0s|%s %d", "ssi", "a", "b", 1u);
   failed |= check("[    7][7    ][7    ][2.50]", "[%*d][%-*d][%*d][%.*f]", "iiiiiiif", 5u, 7u, 5u,
         7u, U(-5), 7u, 2u, 2.5);
   failed |= check("[2.500000][abc] 3", "[%.*f][%.*s] %d", "ifisi", U(-1), 2.5, U(-1), "abc", 3u);
   failed |= check("xy    z|z    |", "%c%c%5c|%-5c|", "iiii", U('x'), U('y'), U('z'), U('z'));
   failed |= check("1.500000 2.25 0.5 -3", "%f %.2f %g %.0f", "ffff", 1.5, 2.25, 0.5, -3.0);
   failed |= check("1 2 3 4 5 6 7 8 9 10 11", "%d %d %d %d %d %d %d %d %d %d %d", "iiiiiiiiiii", 1u,
         2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u);
   failed |= check("1 2 3 4 5 6 7 8 9 10 11", "%g %g %g %g %g %g %g %g %g %d %g", "fffffffffif",
         1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10u, 11.0);
   failed |= check("1 2 3 4 5 6 7 8 9 4294967301 10 4294967302",
         "%d %d %d %d %d %d %d %d %d %lld %d %lld", "iiiiiiiiilil", 1u, 2u, 3u, 4u, 5u, 6u,
         7u, 8u, 9u, 1u, 5u, 10u, 1u, 6u);
   failed |= check("%|50%", "%%|50%", "");
   failed |= check("%y|5", "%y|%d", "i", 5u);
   failed |= check("%-5.2y|5", "%-5.2y|%d", "i", 5u);
   failed |= check("5|%-5", "%d|%-5", "i", 5u);
   failed |= check("1234 5", "%p%n %d", "iii", 0x1234u, 0u, 5u);
   failed |= check("ab\343\201\202|a|  ab", "%ls|%.1ls|%4.2ls", "www",
         "\0a\0b\060\102\0\0\0\0\0\0\0\0\0", "\0a\0b\060\102\0\0\0\0\0\0\0\0\0",
         "\0a\0b\060\102\0\0\0\0\0\0\0\0\0");
   failed |= check("\343\201\202 x", "%lc %lc", "ii", 0x3042u, U('x'));
   failed |= check("\343\201\202", "\202\240", "");
   failed |= check("0.0", "%.1f", "f", 0.0);

   /* Longer than the log's: cut, whether it is text or a field that is */
   memset(large, 'x', sizeof(large) - 1);
   for (i = 0; i < 4; i++)
   {
      static const char *const formats[4] = { "%s", "%2500s", "%-2500s|", "%2000000000d" };
      const char fill = i == 3 ? ' ' : 'x';
      size_t length;
      if (!(i == 3 ? print(WAY_FORMAT, formats[i], "i", 1u << 31)
                  : print(WAY_FORMAT, formats[i], "s", large)))
         failed |= fail(formats[i], "a long line");
      length = strspn(printed, i == 3 ? " " : "x");
      if (num_printed != 1 || printed[length] || length < 900 || printed[0] != fill)
         failed |= fail(formats[i], "a long line");
   }

   /* To a file that is not stdout or stderr, and to none */
   print(WAY_FPRINTF, "no", "");
   for (i = 0; i < 3; i++)
   {
      begin_args();
      memset(ram + FILES, 0, 32);
      arg_u32(i == 0 ? 7 : i == 1 ? FILES | VIRTUAL : 0x12345678u);
      arg_u32(guest_string("no"));
      num_printed = 0;
      if (!make_call(FUNCTION(i == 0 ? F_DPRINTF : F_FPRINTF), STACK | VIRTUAL) || num_printed)
         failed |= fail("not a console", "");
   }

   /* The size is the third argument's */
   for (i = 0; i < 3; i++)
   {
      static const u32 sizes[3]             = { 3, 6, 100 };
      static const char *const expected[3] = { "abc", "abcdef", "abcdef" };
      begin_args();
      arg_u32(1);
      arg_u32(guest_string("abcdef"));
      ram32(FILES, sizes[i]);
      arg_u32(FILES | VIRTUAL);
      num_printed = 0;
      if (!make_call(FUNCTION(F_WRITE_CONSOLE), STACK | VIRTUAL) || strcmp(printed, expected[i]))
         failed |= fail("__write_console", expected[i]);
   }

   begin_args();
   arg_u32(guest_string("file.c"));
   arg_u32(12);
   arg_u32(guest_string("%s: %d\n"));
   arg_u32(guest_string("bad"));
   arg_u32(5);
   if (!make_call(FUNCTION(F_OSPANIC), STACK | VIRTUAL)
         || strcmp(printed, "OSPanic: file.c: bad: 5"))
      failed |= fail("OSPanic", "OSPanic: file.c: bad: 5");
   num_printed = 0;
   if (!make_call(FUNCTION(F_NOT_HOOKED), STACK | VIRTUAL) || num_printed)
      failed |= fail("a function that is not hooked", "");
   return failed;
}

#define HANDLER 0x00001800u
#define HANDLER_START 0x000018a8u
#define HANDLER_RETURN 0x00002ffcu
#define HANDLER_MAGIC 0xd01f1badu

static int check_fixed(void)
{
   const u32 frame = STACK;
   int failed = 0;
   u32 i;

   /* The handler: its first instruction is run too */
   ram32(HANDLER_START, BLR);
   ram32(HANDLER, 0x12345678u);
   for (i = 1; i <= 7; i++)
   {
      const u32 expected = HANDLER_MAGIC + (i < 5 ? i : 5);
      begin_args();
      if (!make_call(HANDLER_START | VIRTUAL, STACK | VIRTUAL) || read32(HANDLER) != expected)
      {
         printf("FAIL the code handler's call %u: %08x\n", i, read32(HANDLER));
         failed = 1;
      }
   }

   /* The way back takes everything from the stack */
   for (i = 0; i < 256; i += 4)
      ram32(frame + i, 0x40000000u + i);
   ram32(frame + 8, (STACK + 0x400) | VIRTUAL);
   ram32(frame + 12, FUNCTION(F_NOT_HOOKED));
   ram32(frame + 16, RETURN_ADDRESS);
   ram32(frame + 20, 0x12345678u);
   ram_double(frame + 24, 1.25);
   ram_double(frame + 24 + 13 * 16, -7.5);
   begin_args();
   stack_at = 0;
   if (!make_call(HANDLER_RETURN | VIRTUAL, frame | VIRTUAL)
         || read32(MAILBOX + AFTER_R1) != ((STACK + 0x400) | VIRTUAL)
         || read32(MAILBOX + AFTER_CR) != 0x12345678u
         || memcmp(ram + MAILBOX + AFTER_F0, ram + frame + 24, 8)
         || memcmp(ram + MAILBOX + AFTER_F13, ram + frame + 24 + 13 * 16, 8))
   {
      printf("FAIL the way back: r1 %08x cr %08x\n", read32(MAILBOX + AFTER_R1),
            read32(MAILBOX + AFTER_CR));
      failed = 1;
   }

   /* What prints is only taken by the interpreter */
   print(WAY_FORMAT, "text", "");
   if (num_printed != (cpu_core[0] == '0' ? 1 : 0))
      failed |= fail("printing", "");

   begin_args();
   if (wants_shutdown)
      failed |= fail("shut down too early", "");
   make_call(0x80001800u, STACK | VIRTUAL);
   for (i = 0; i < 5 && !wants_shutdown; i++)
      run();
   if (!wants_shutdown)
   {
      printf("FAIL the loader's exit did not shut down\n");
      failed = 1;
   }
   return failed;
}

static u32 fuzz_state;
static u32 fuzz_random(u32 range)
{
   fuzz_state ^= fuzz_state << 13;
   fuzz_state ^= fuzz_state >> 17;
   fuzz_state ^= fuzz_state << 5;
   return (fuzz_state >> 8) % range;
}

static void fuzz_print(void)
{
   static const char *const texts[] = { "", "a", "word", "some more words", "\202\240\203A" };
   int round;
   shows_lines = true;
   for (round = 0; round < 1500; round++)
   {
      char format[256];
      char *out = format;
      const int way        = (int)fuzz_random(WAY_COUNT);
      const u32 directives = 1 + fuzz_random(6);
      const bool is_v = way == WAY_VPRINTF || way == WAY_VDPRINTF || way == WAY_VFPRINTF;
      u32 i, used;

      begin_args();
      memset(ram + FILES, 0, 32);
      ram[FILES + 15] = 1;
      if (way == WAY_THIS_TYPE)
         arg_u32(FILES | VIRTUAL);
      if (way == WAY_THIS || way >= WAY_FPRINTF)
         arg_u32(FILES | VIRTUAL);
      else if (way != WAY_FORMAT && way != WAY_VPRINTF)
         arg_u32(1);
      used = num_gprs;
      arg_u32(0);
      for (i = 0; i < directives; i++)
      {
         static const char flags[]       = "-+ #0";
         static const char conversions[] = "diouxXcsfgGp";
         const char c                    = conversions[fuzz_random(sizeof(conversions) - 1)];
         *out++                          = '%';
         while (fuzz_random(2))
            *out++ = flags[fuzz_random(5)];
         if (fuzz_random(6) == 0)
         {
            *out++ = '*';
            arg_u32(fuzz_random(40) - 20);
         }
         else if (fuzz_random(2))
            out += sprintf(out, "%u", 1 + fuzz_random(30));
         if (fuzz_random(2))
            out += sprintf(out, ".%u", 1 + fuzz_random(12));
         if (strchr("fgG", c))
            arg_double(((double)fuzz_random(1000000) - 500000.0) / (double)(1 + fuzz_random(900)));
         else if (c == 's')
            arg_u32(guest_string(texts[fuzz_random(5)]));
         else if (c == 'c')
            arg_u32('a' + fuzz_random(26));
         else if (c != 'p' && fuzz_random(3) == 0)
         {
            const u32 high = fuzz_random(0x1000000);
            *out++         = 'l';
            *out++         = 'l';
            arg_u64(high << 8, fuzz_random(0x1000000));
         }
         else
         {
            if (c != 'p' && fuzz_random(3) == 0)
               *out++ = 'h';
            if (out[-1] == 'h' && fuzz_random(2))
               *out++ = 'h';
            arg_u32(fuzz_random(0x1000000) * (fuzz_random(2) ? 1u : 0x101u));
         }
         *out++ = c;
         *out++ = '|';
      }
      *out       = '\0';
      gprs[used] = guest_string(format);
      if (is_v)
         make_va_list(used + 1);
      num_printed = 0;
      if (!make_call(FUNCTION(way == WAY_FORMAT ? F_OSREPORT : way == WAY_TYPE ? F_PRINTF
                        : way == WAY_THIS || way == WAY_THIS_TYPE ? F_BLANK
                        : way == WAY_VPRINTF ? F_VPRINTF : way == WAY_DPRINTF ? F_DPRINTF
                        : way == WAY_VDPRINTF ? F_VDPRINTF : way == WAY_VFPRINTF ? F_VFPRINTF
                        : F_FPRINTF),
               STACK | VIRTUAL) || num_printed != 1)
         printf("round %d: %d lines\n", round, num_printed);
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
   int i, failed = 0;

   if (argc == 2)
      return write_elf(argv[1]);
   if (argc < 7 || !(core = lib_open(argv[1])))
   {
      fprintf(stderr, "usage: hlefunc <out.elf>\n"
            "       hlefunc <core> <elf> <system dir> <save dir> print|fixed|fuzz <cpu core>"
            " [seed]\n");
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
   SYM(run, void (*)(void), "retro_run");

   system_dir        = argv[3];
   save_dir          = argv[4];
   cpu_core          = argv[6];
   cpu_thread_option = "disabled";
   fuzz_state        = (argc > 7 ? (u32)atoi(argv[7]) : 1u) * 2654435761u | 1u;
   setvbuf(stdout, NULL, _IONBF, 0);
   p_set_environment(game_env_cb);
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
   for (i = 0; i < 10; i++)
      run();
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
   {
      fprintf(stderr, "the core has no RAM\n");
      return 1;
   }

   if (!strcmp(argv[5], "print"))
      failed = check_print();
   else if (!strcmp(argv[5], "fixed"))
      failed = check_fixed();
   else
      fuzz_print();
   p_unload_game();
   p_deinit();
   printf("%s\n", failed ? "failed" : "done");
   return failed;
}
