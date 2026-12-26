/* hleucode: runs the DSP HLE microcodes on made-up programs.
 *
 *    hleucode [rounds] [seed]
 *
 * It checks that
 *  - every version of each microcode makes the same samples, mails and
 *    interrupts of its programs as when the digests below were taken, which was
 *    from the C++ ones these came from, but for the four of AXWii that read
 *    voices from the wrong places there;
 *  - a state saved between two mails and loaded into another DSP goes on the
 *    same, and is saved again the same;
 *  - programs with wrong addresses, counts and mails end, and touch nothing but
 *    emulated memory (build it with CFLAGS=-fsanitize=address,undefined for the
 *    latter);
 *  - some programs that did not, each by itself.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPInterface.h"

#define RAM_SIZE  0x100000
#define ARAM_SIZE 0x100000
#define COUNT(a)  (sizeof(a) / sizeof((a)[0]))

/* Where the programs have what */
#define LIST     0x01000
#define VOICES   0x10000 /* up to 64, 0x200 bytes apart */
#define TABLES   0x08000
#define UPDATES  0x20000
#define RAMP     0x28000
#define SAMPLES  0x40000
#define NSAMPLES 0x60000 /* bytes */
#define OUTPUT   0xC0000

/* ---- What the microcodes use of the rest */

static u8 *s_ram; /* on the heap, for its ends to be guarded by sanitizers */
static u8 *s_aram;
static bool s_wii;
static bool s_coefficients; /* whether there is a file of them */
static u32 s_alerts;
static u32 s_mails; /* the digest of the mails and interrupts */
static int s_failures;
static dsp_interface_t s_dsp;
static union
{
   double align;
   u8 bytes[0x4000];
} s_system;

config_bool_t MAIN_DUMP_UCODE;
retro_atomic_64_t common_config_version;

static u32 digest(u32 h, u32 v)
{
   h = (h ^ v) * 0x01000193;
   return h ^ (h >> 15);
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
   s_alerts++;
   return true;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return false;
}

struct core_system;
struct memory_manager *core_system_memory(struct core_system *system)
{
   return (struct memory_manager*)system;
}

struct system_timers *core_system_timers(struct core_system *system)
{
   return (struct system_timers*)system;
}

struct core_timing *core_system_timing(struct core_system *system)
{
   return (struct core_timing*)system;
}

bool core_system_is_wii(void)
{
   return s_wii;
}

void core_display_message(const char *format, ...)
{
   (void)format;
}

u64 st_fake_time_base(const struct system_timers *timers)
{
   (void)timers;
   return 1000;
}

void ct_force_exception_check(struct core_timing *timing, s64 cycles)
{
   (void)timing;
   (void)cycles;
}

void dsp_dump_code(const u8 *code, size_t size, u32 crc)
{
   (void)code;
   (void)size;
   (void)crc;
}

const char *common_file_user_path(unsigned index)
{
   (void)index;
   return "";
}

const char *common_file_sys_directory(void)
{
   return "";
}

u64 common_file_size(const char *path)
{
   (void)path;
   return s_coefficients ? 0x1000 : 0;
}

/* made-up coefficients, big-endian */
bool rfile_read_first(const char *path, void *data, size_t size)
{
   size_t i;
   (void)path;
   for (i = 0; i < size; i++)
      ((u8*)data)[i] = (u8)(i & 1 ? i * 37 : ((i >> 1) * 5) & 0x3F);
   return true;
}

/* a microcode has the checksum its first word says */
u32 common_hash_ector(const u8 *data, size_t size)
{
   return size >= 4 ? common_read_be32(data) : 0;
}

u32 common_hash_adler32(const u8 *data, size_t size)
{
   u32 h = 1;
   while (size--)
      h = digest(h, *data++);
   return h;
}

void dspi_generate_interrupt_from_emu(dsp_interface_t *dspi, int type, int cycles_into_future)
{
   (void)dspi;
   s_mails = digest(s_mails, 0xEE000000 | ((u32)type << 16) | (u16)cycles_into_future);
}

u8 dspi_read_aram(const dsp_interface_t *dspi, u32 address)
{
   (void)dspi;
   return s_aram[address & (ARAM_SIZE - 1)];
}

void dspi_write_aram(dsp_interface_t *dspi, u8 value, u32 address)
{
   (void)dspi;
   s_aram[address & (ARAM_SIZE - 1)] = value;
}

void dsp_accel_do_state(dsp_accelerator_t *acc, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, acc->start_address);
   POINTER_WRAP_DO(p, acc->end_address);
   POINTER_WRAP_DO(p, acc->current_address);
   POINTER_WRAP_DO(p, acc->sample_format);
   POINTER_WRAP_DO(p, acc->yn1);
   POINTER_WRAP_DO(p, acc->yn2);
   POINTER_WRAP_DO(p, acc->pred_scale);
   pointer_wrap_do_bool(p, &acc->reads_stopped);
}

u8 *mem_get_pointer_for_range(const struct memory_manager *memory, u32 address, size_t size)
{
   (void)memory;
   address &= 0x3FFFFFFF;
   if (address >= RAM_SIZE || size > RAM_SIZE - address)
   {
      s_alerts++;
      return NULL;
   }
   return s_ram + address;
}

void mem_copy_from_emu_swapped16(
      const struct memory_manager *memory, void *data, u32 address, size_t size)
{
   const u8 *const from = mem_get_pointer_for_range(memory, address, size);
   size_t i;
   for (i = 0; from && i < size / 2; i++)
      ((u16*)data)[i] = common_read_be16(from + i * 2);
}

void mem_copy_from_emu_swapped32(
      const struct memory_manager *memory, void *data, u32 address, size_t size)
{
   const u8 *const from = mem_get_pointer_for_range(memory, address, size);
   size_t i;
   for (i = 0; from && i < size / 4; i++)
      ((u32*)data)[i] = common_read_be32(from + i * 4);
}

void mem_copy_to_emu_swapped16(
      struct memory_manager *memory, u32 address, const void *data, size_t size)
{
   u8 *const to = mem_get_pointer_for_range(memory, address, size);
   size_t i;
   for (i = 0; to && i < size / 2; i++)
      common_write_be16(to + i * 2, ((const u16*)data)[i]);
}

void mem_copy_to_emu_swapped32(
      struct memory_manager *memory, u32 address, const void *data, size_t size)
{
   u8 *const to = mem_get_pointer_for_range(memory, address, size);
   size_t i;
   for (i = 0; to && i < size / 4; i++)
      common_write_be32(to + i * 4, ((const u32*)data)[i]);
}

void mem_copy_to_emu(struct memory_manager *memory, u32 address, const void *data, size_t size)
{
   u8 *const to = mem_get_pointer_for_range(memory, address, size);
   if (to)
      memcpy(to, data, size);
}

u32 mem_read_u32(const struct memory_manager *memory, u32 address)
{
   const u8 *const from = mem_get_pointer_for_range(memory, address, 4);
   return from ? common_read_be32(from) : 0;
}

u16 mem_read_u16(const struct memory_manager *memory, u32 address)
{
   const u8 *const from = mem_get_pointer_for_range(memory, address, 2);
   return from ? common_read_be16(from) : 0;
}

u32 mem_read_u32_swap(const struct memory_manager *memory, u32 address)
{
   return common_swap32(mem_read_u32(memory, address));
}

void mem_write_u32(struct memory_manager *memory, u32 value, u32 address)
{
   u8 *const to = mem_get_pointer_for_range(memory, address, 4);
   if (to)
      common_write_be32(to, value);
}

void mem_write_u16(struct memory_manager *memory, u16 value, u32 address)
{
   u8 *const to = mem_get_pointer_for_range(memory, address, 2);
   if (to)
      common_write_be16(to, value);
}

/* ---- Made-up numbers. No expression takes more than one: their order would be the compiler's. */

static u32 s_seed;

static u32 any(void)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed;
}

static u32 below(u32 n)
{
   return (any() >> 7) % n;
}

/* mostly up to 1.0, some of them nothing, and some anything */
static u16 volume(void)
{
   switch (below(5))
   {
   case 0:
      return 0;
   case 1:
      return (u16)any();
   default:
      return (u16)below(0x8001);
   }
}

static u16 around_zero(u32 n)
{
   return (u16)(below(2 * n + 1) - n);
}

static void put16(u32 address, u32 v)
{
   common_write_be16(s_ram + address, (u16)v);
}

static void put32(u32 address, u32 v)
{
   common_write_be32(s_ram + address, v);
}

/* the words of a list or a block, one after another */
static u32 s_at;

static void word(u32 v)
{
   put16(s_at, v);
   s_at += 2;
}

static void address(u32 v)
{
   word(v >> 16);
   word(v);
}

static void words(u32 count)
{
   while (count--)
      word(any());
}

static u32 sample_address(void)
{
   return SAMPLES + below(NSAMPLES - 0x4000) / 32 * 32;
}

/* ---- The DSP */

static dsp_hle_t *s_hle;

static void fail(const char *what, u32 crc)
{
   if (s_failures++ < 20)
      printf("%08x: %s\n", (unsigned)crc, what);
}

static void start(u32 crc, bool wii)
{
   if (s_hle)
      dsp_hle_delete(s_hle);
   s_wii         = wii;
   s_dsp.aram.ptr  = s_aram;
   s_dsp.aram.size = ARAM_SIZE;
   s_dsp.aram.mask = ARAM_SIZE - 1;
   s_hle           = dsp_hle_new(&s_system, &s_dsp);
   if (!s_hle || !dsp_hle_initialize(s_hle, wii, false))
      exit(2);
   dsp_mail_set_halted(&s_hle->mail_handler, false);
   dsp_hle_set_ucode(s_hle, crc);
}

static void mail(u32 v)
{
   dsp_hle_write_mailbox_high(s_hle, true, (u16)(v >> 16));
   dsp_hle_write_mailbox_low(s_hle, true, (u16)v);
}

static u32 s_last_mail;

/* the CPU's side: takes all there are */
static void take_mails(void)
{
   int i;
   dsp_hle_update(s_hle, 0);
   for (i = 0; i < 4096 && dsp_mail_has_pending(&s_hle->mail_handler); i++)
   {
      u32 v = (u32)dsp_hle_read_mailbox_high(s_hle, false) << 16;
      v |= dsp_hle_read_mailbox_low(s_hle, false);
      s_mails     = digest(s_mails, v);
      s_last_mail = v;
   }
}

static u8 s_state[2][0x8000];

static u32 save(int which)
{
   u8 *at = s_state[which];
   pointer_wrap_t p;
   memset(s_state[which], 0, sizeof(s_state[which]));
   pointer_wrap_init(&p, &at, sizeof(s_state[which]), POINTER_WRAP_WRITE);
   dsp_hle_do_state(s_hle, &p);
   return p.mode == POINTER_WRAP_WRITE ? (u32)(at - s_state[which]) : 0;
}

/* The DSP is replaced by another with the state of this one */
static void replace(u32 crc)
{
   const u32 size = save(0);
   u8 *at         = s_state[0];
   pointer_wrap_t p;
   if (!size)
   {
      fail("the state is larger than the test has room for", crc);
      return;
   }
   start(0, s_wii);
   pointer_wrap_init(&p, &at, size, POINTER_WRAP_READ);
   dsp_hle_do_state(s_hle, &p);
   if (!pointer_wrap_is_read(&p) || at != s_state[0] + size)
      fail("a state is not read to its end", crc);
   if (save(1) != size || memcmp(s_state[0], s_state[1], size))
      fail("a state loaded is not saved the same", crc);
}

/* ---- The programs */

static bool s_hostile; /* anything may be wrong */

/* An address, a count or a flag gone wrong now and then */
static u32 spoil(u32 v)
{
   if (!s_hostile || below(12))
      return v;
   switch (below(4))
   {
   case 0:
      return any();
   case 1:
      return RAM_SIZE - below(64);
   case 2:
      return 0xFFFFFFFF;
   default:
      return v ^ (1u << below(32));
   }
}

static void spoil_memory(u32 at, u32 size, u32 count)
{
   u32 i;
   for (i = 0; s_hostile && i < count; i++)
   {
      const u32 where = at + below(size / 2) * 2;
      const u32 kind  = below(3);
      put16(where, kind == 0 ? 0xFFFF : kind == 1 ? below(8) : any());
   }
}

static void fill_samples(void)
{
   const u32 shift = below(20);
   u32 i;
   for (i = 0; i < NSAMPLES; i += 4)
      put32(SAMPLES + i, (u32)((s32)any() >> shift));
}

/* The parameters of the accelerator, and those of the sample rate after them */
static void ax_sample_words(void)
{
   const u32 format = below(3); /* ADPCM, PCM8, PCM16 */
   u32 first, last, at, i;
   first = below(0x60000);
   if (!format)
      first = first / 16 * 16 + 2 + first % 14;
   last  = first + below(400);
   at    = first + below(300);
   word(below(2));
   word(format == 0 ? 0 : format == 1 ? 0x19 : 0x0A);
   address(spoil(first));
   address(spoil(last));
   address(spoil(at));
   for (i = 0; i < 16; i++)
      word(around_zero(2048));
   word(format == 1 ? 0x100 : 0x800);
   word(below(128));
   word(around_zero(10000));
   word(around_zero(10000));
   /* the rate and the last samples */
   word(spoil(below(3) ? 0 : below(3)));
   words(6);
   /* the loop */
   word(below(128));
   word(below(9999));
   word(below(9999));
   /* the low-pass filter */
}

static void ax_low_pass_words(void)
{
   word(below(2));
   word(around_zero(10000));
   word(below(0x7FFF));
   word(around_zero(0x3FFF));
}

static void ax_volume_words(u32 count)
{
   while (count--)
   {
      word(volume());
      word(below(3) ? around_zero(20) : 0);
   }
}

static void ax_update_words(const u8 *safe, u32 count, u32 rate)
{
   u32 i;
   for (i = 0; i < 64 * 32; i++)
   {
      const u32 what = safe[below(count)];
      put16(UPDATES + 4 * i, spoil(what));
      put16(UPDATES + 4 * i + 2, what == rate || !below(3) ? below(3) : any());
   }
}

static void ax_voices(u32 crc, u32 count)
{
   static const u8 safe[] = {6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 50, 51, 83, 84, 85};
   u32 i, k;
   for (i = 0; i < count; i++)
   {
      s_at = VOICES + i * 0x200;
      address(spoil(i + 1 < count ? s_at + 0x200 : 0));
      address(0);
      word(spoil(below(3)));
      word(spoil(below(4)));
      word(any());
      word(below(4) ? 1 : below(3));
      word(below(2));
      ax_volume_words(9);
      for (k = 0; k < 7; k++)
         word(0);
      for (k = 0; k < 5; k++)
         word(spoil(below(3) ? 0 : below(8)));
      address(spoil(UPDATES + below(64) * 128));
      words(9);
      ax_volume_words(1);
      word(0);
      word(0);
      word(0);
      s_at -= 6;
      ax_sample_words();
      if (crc != 0x4e8a8b21)
         ax_low_pass_words();
      word(any());
      spoil_memory(VOICES + i * 0x200, 0x100, below(3) ? 0 : below(4));
   }
   ax_update_words(safe, sizeof(safe), 83);
}

static void axwii_voices(u32 crc, u32 count)
{
   static const u8 safe[] = {6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 58, 59, 88, 89, 90, 106, 108, 109};
   const bool updates     = crc == 0xfa450138 || crc == 0x7699af32;
   const bool biquad      = crc == 0x347112ba || crc == 0x4cc52064;
   u32 i, k;
   for (i = 0; i < count; i++)
   {
      u32 filter;
      s_at = VOICES + i * 0x200;
      address(spoil(i + 1 < count ? s_at + 0x200 : 0));
      address(0);
      word(spoil(below(3)));
      word(spoil(below(4)));
      words(2);
      word(below(4) ? 1 : below(3));
      word(below(2));
      ax_volume_words(12);
      for (k = 0; k < 7; k++)
         word(0);
      if (updates)
      {
         for (k = 0; k < 3; k++)
            word(spoil(below(3) ? 0 : below(8)));
         address(spoil(UPDATES + below(64) * 128));
      }
      words(12);
      ax_volume_words(1);
      ax_sample_words();
      ax_low_pass_words();
      word(below(2));
      words(biquad ? 9 : 3);
      word(below(2));
      words(1);
      ax_volume_words(8);
      words(13);
      /* only the later ones have a filter for the remote */
      filter = biquad ? below(4) : 0;
      if (biquad)
         word(filter);
      if (filter == 2)
         words(9);
      else if (biquad)
      {
         word(around_zero(10000));
         word(below(0x7FFF));
         word(around_zero(0x3FFF));
      }
      spoil_memory(VOICES + i * 0x200, 0x140, below(3) ? 0 : below(4));
   }
   ax_update_words(safe, sizeof(safe), 88);
}

static void ax_tables(void)
{
   u32 i;
   for (i = 0; i < 20; i++)
   {
      put32(TABLES + i * 6, below(2) ? 0 : (u32)(s32)(s16)around_zero(10000));
      put16(TABLES + i * 6 + 4, around_zero(100));
   }
   for (i = 0; i < 0x4000; i++)
      put16(RAMP + i * 2, below(0x8001));
}

static void ax_list(u32 crc)
{
   static const u8 commands[] = {1, 2, 3, 3, 4, 5, 6, 7, 8, 9, 0x0D, 0x0E, 0x10, 0x11, 0x12, 0x13};
   u32 count = 1 + below(12);
   u32 k;
   ax_voices(crc, 1 + below(6));
   s_at = LIST;
   word(0);
   address(spoil(TABLES));
   while (count--)
   {
      const u32 command = commands[below(sizeof(commands))];
      if (command == 0x12 && crc == 0x4e8a8b21)
         continue; /* it has none */
      if (command == 3)
      {
         word(2);
         address(spoil(VOICES));
      }
      word(spoil(command));
      switch (command)
      {
      case 1:
         address(spoil(sample_address()));
         word(volume());
         word(volume());
         word(volume());
         break;
      case 2:
         address(spoil(VOICES));
         break;
      case 4:
      case 5:
         address(below(3) ? spoil(sample_address()) : 0);
         address(spoil(sample_address()));
         break;
      case 6:
      case 7:
      case 9:
      case 0x11:
         address(spoil(sample_address()));
         break;
      case 8:
         words(10);
         break;
      case 0x0D:
      {
         const u32 next = (s_at + 6 + 31) & ~31u;
         address(spoil(next));
         word(spoil(300));
         s_at = next;
         break;
      }
      case 0x0E:
      case 0x10:
         address(spoil(sample_address()));
         address(spoil(sample_address()));
         break;
      case 0x12:
         word(below(20000));
         word(below(20));
         address(spoil(RAMP));
         break;
      case 0x13:
         for (k = 0; k < 6; k++)
            address(spoil(sample_address()));
         break;
      }
   }
   word(0x0E);
   address(OUTPUT);
   address(OUTPUT + 0x1000);
   word(0x0F);
}

static void axwii_list(u32 crc)
{
   const bool old      = crc == 0xfa450138 || crc == 0x7699af32;
   const bool no_wm    = old || crc == 0xd9c4bf34;
   u32 count           = 1 + below(12);
   u32 k;
   axwii_voices(crc, 1 + below(6));
   s_at = LIST;
   word(0);
   address(spoil(TABLES));
   while (count--)
   {
      const u32 command = below(14);
      /* the older ones have the voices' command first and then the one that runs them */
      word(spoil(old && command > 4 ? command + 1 : command));
      switch (command)
      {
      case 0:
         address(spoil(TABLES));
         break;
      case 1:
      case 2:
      case 3:
         address(spoil(sample_address()));
         break;
      case 4:
         address(spoil(VOICES));
         if (old)
            word(5);
         break;
      case 5:
      case 6:
      case 7:
         word(volume());
         address(below(3) ? spoil(sample_address()) : 0);
         address(spoil(sample_address()));
         break;
      case 8:
      case 9:
         word(volume());
         for (k = 0; k < 6; k++)
            address(spoil(sample_address()));
         break;
      case 10:
         word(below(20000));
         word(below(20));
         address(spoil(RAMP));
         break;
      case 11:
      case 12:
         if (!no_wm)
            word(volume());
         address(spoil(sample_address()));
         address(spoil(sample_address()));
         break;
      case 13:
         for (k = 0; k < 4; k++)
            address(spoil(sample_address()));
         break;
      }
   }
   word(old ? 0x0F : 0x0E);
}

static void run_ax(u32 crc)
{
   ax_tables();
   fill_samples();
   if (s_wii)
      axwii_list(crc);
   else
      ax_list(crc);
   mail(0xBABE0000 | 300);
   mail(spoil(LIST));
   take_mails();
   mail(0xCDD10003);
}

static void run_asnd(u32 crc)
{
   const bool newer = crc != 0x8d69a19b && crc != 0xcc2fd441;
   const u32 voice  = 0x2000;
   const u32 at     = SAMPLES + below(0x2000) * 2;
   const u32 at2    = below(3) ? SAMPLES + below(0x1000) * 32 : 0;
   u32 flags;

   fill_samples();
   flags = below(newer ? 8 : 4);
   if (below(6))
      flags |= newer ? 0x200 : 0x20;
   if (below(2))
      flags |= newer ? 0x100 : 0x04;
   s_at = voice;
   address(spoil(OUTPUT));
   address(below(3) ? 0 : below(3000));
   word(below(8) ? 1 + below(40) : 1 + below(4));
   word(spoil(flags));
   address(spoil(below(5) ? at : 0));
   address(spoil(at + below(3000)));
   address(below(4) ? below(96000) : below(300000));
   words(2);
   address(below(48000));
   word(below(256));
   word(below(256));
   address(spoil(at2));
   address(spoil(at2 + below(3000)));
   word(below(256));
   word(below(256));
   words(8);

   mail(0x0123);
   mail(spoil(voice));
   mail(below(3) ? 0x111 : 0x112);
   mail(0x222);
   mail(0x222);
   if (!below(3))
      mail(0x999);
   mail(0x666);
   if (!below(4))
      mail(0x777);
   take_mails();
}

static void run_aesnd(u32 crc)
{
   const bool newer = crc != 0x008366af && crc != 0x078066ab;
   const u32 voice  = 0x2000;
   const u32 at     = SAMPLES + 32 + below(0x7000) * 8;
   u32 flags        = below(newer ? 8 : 4);

   fill_samples();
   if (below(8))
      flags |= 0x40000000;
   if (!below(6))
      flags |= newer ? 8 : 4;
   s_at = voice;
   words(32);
   put32(voice, spoil(OUTPUT));
   put32(voice + 4, spoil(below(8) ? at : 0));
   put32(voice + 8, spoil(at + below(500)));
   put32(voice + 12, spoil(at + below(300)));
   put32(voice + 22, spoil(below(0x20000)));
   put32(voice + 36, below(3) ? 0 : below(200));
   put32(voice + 40, spoil(flags));

   mail(0xFACE0080);
   mail(spoil(voice));
   mail(0xFACE0010);
   mail(0xFACE0020);
   mail(0xFACE0020);
   mail(0xFACE0100);
   if (!below(3))
      mail(0xFACEDEAD);
   take_mails();
}

/* What a version of the Zelda microcode does of its own */
static bool zelda_light(u32 crc)
{
   return crc == 0x24b22038 || crc == 0x6ba3b3ea || crc == 0xdf059f68 || crc == 0x4be6a5cb ||
         crc == 0x42f64ac4;
}

static bool zelda_per_frame(u32 crc)
{
   return crc == 0x267fd05a || crc == 0x56d36052;
}

static bool zelda_combined(u32 crc)
{
   return s_wii || crc == 0x6ca33a6d;
}

static u32 zelda_voice_size(u32 crc)
{
   return crc == 0x24b22038 ? 0x100 : 0x180;
}

static void zelda_voice(u32 crc, u32 to, bool reset)
{
   static const u8 kinds[]     = {0, 1, 3, 7, 10, 4, 11, 12, 5, 8, 9, 16, 33, 5, 9, 8, 16};
   static const u16 channels[] = {0x0D00, 0x0D60, 0x0F40, 0x0CA0, 0x0E80, 0x0EE0, 0x0C00, 0x0C50,
         0x0DC0, 0x0E20, 0x09A0, 0x0FA0, 0x0B00, 0, 0x1234};
   u16 v[0xC0];
   u32 i, length, x;
   memset(v, 0, sizeof(v));
   v[0x00] = below(8) != 0;
   v[0x01] = below(8) == 0;
   v[0x02] = (u16)(below(3) ? below(0x2000) : below(0x5000));
   v[0x04] = reset;
   v[0x06] = below(8) == 0;
   for (i = 0; i < 6; i++)
   {
      v[8 + 4 * i]  = channels[below(COUNT(channels))];
      v[9 + 4 * i]  = volume() >> 1;
      v[10 + 4 * i] = volume() >> 1;
   }
   v[0x28] = (u16)any();
   v[0x29] = (u16)below(0x8000);
   v[0x2A] = (u16)below(0x8000);
   v[0x2B] = (u16)below(0x8000);
   v[0x2C] = (u16)below(2);
   v[0x30] = (u16)below(0x1000);
   v[0x33] = (u16)any();
   for (i = 0; i < 4; i++)
      v[0x3C + i] = (u16)any();
   for (i = 0; i < 22; i++)
      v[0x54 + i] = (u16)below(9999);
   v[0x80] = kinds[below(sizeof(kinds))];
   v[0x81] = (u16)below(2);
   v[0x82] = (u16)below(9999);
   v[0x83] = (u16)below(9999);
   v[0x84] = (u16)below(64);
   v[0x85] = below(8) == 0;

   length  = 50 + below(2000);
   x       = v[0x80] == 33 ? SAMPLES + below(9999) * 2 : below(length - 20);
   v[0x88] = (u16)(x >> 16);
   v[0x89] = (u16)x;
   v[0x8A] = (u16)(v[0x80] == 33 ? length : 0);
   v[0x8B] = (u16)length;
   x       = v[0x80] == 33 ? SAMPLES + below(9999) * 2 : below(0x80000);
   v[0x8C] = (u16)(x >> 16);
   v[0x8D] = (u16)x;
   if (v[0x80] == 33)
      v[0x34] = (u16)below(length);
   else
   {
      v[0x35] = (u16)below(40);
      v[0x3B] = (u16)length;
   }
   x       = below(0x80000);
   v[0x38] = (u16)(x >> 16);
   v[0x39] = (u16)x;
   for (i = 0; i < 4; i++)
      v[0xA4 + i] = (u16)(below(2) ? any() : 0);
   if (!below(3))
      v[0xA4] = 0x7FFF;
   v[0xA8] = (u16)(below(2) ? below(0x80) : 0);

   s_at = to;
   for (i = 0; i < 0xC0; i++)
   {
      /* the smaller ones do without some parts */
      if (crc == 0x24b22038 && ((i >= 0x18 && i < 0x30) || (i >= 0x48 && i < 0x58) ||
                                     (i >= 0x68 && i < 0x80)))
         continue;
      word(v[i]);
   }
   spoil_memory(to, zelda_voice_size(crc), below(3) ? 0 : below(4));
}

static u32 s_zelda_voices;

static void zelda_setup(u32 crc)
{
   static const u16 channels[] = {0x0D00, 0x0D60, 0x0F40, 0x0CA0, 0x0C00, 0};
   u32 i, k;
   s_zelda_voices = 1 + below(32);
   for (i = 0; i < 0x100; i++)
      put16(TABLES + i * 2, around_zero(9000));
   for (i = 0; i < 0x100; i++)
      put16(TABLES + 0x200 + i * 2, any());
   for (i = 0; i < 0x80; i++)
      put16(TABLES + 0x400 + i * 2, 0x7FFF * i / 127);
   for (i = 0; i < 0x20; i++)
      put16(TABLES + 0x800 + i * 2, around_zero(2048));
   for (i = 0; i < 4; i++)
   {
      s_at = TABLES + 0x900 + i * 32;
      word(below(4));
      word(spoil(below(5)));
      address(spoil(OUTPUT + 0x8000 + i * 0x2000));
      for (k = 0; k < 2; k++)
      {
         word(channels[below(COUNT(channels))]);
         word(any());
      }
      for (k = 0; k < 8; k++)
         word(around_zero(4000));
   }
   fill_samples();
   for (i = 0; i < s_zelda_voices; i++)
      zelda_voice(crc, VOICES + i * zelda_voice_size(crc), true);

   take_mails();
   if (!zelda_light(crc))
      mail(5);
   mail(0x81000000 | s_zelda_voices);
   mail(spoil(VOICES));
   mail(spoil(TABLES));
   mail(spoil(TABLES + 0x800));
   mail(spoil(TABLES + 0x900));
   if (s_wii)
   {
      mail(2);
      mail(0x8E000000);
      mail(spoil(SAMPLES));
   }
   take_mails();
}

static void run_zelda(u32 crc)
{
   const u32 frames = 1 + below(3);
   const bool light = zelda_light(crc);
   u32 frame, group;
   if (!light)
      mail(zelda_combined(crc) ? 5 : 3);
   mail(0x82000000 | (frames << 16) | (below(2) ? 0x1000 : below(0x8000)));
   mail(spoil(OUTPUT));
   mail(spoil(OUTPUT + 0x1000));
   if (zelda_combined(crc))
   {
      mail(0);
      mail(0);
   }
   for (frame = 0; frame < frames; frame++)
   {
      mail(0);
      if (light)
         continue;
      if (zelda_per_frame(crc))
      {
         mail(any() | 0xF0F0);
         mail(any());
      }
      else
      {
         for (group = 0; group * 16 < s_zelda_voices; group++)
         {
            if (group)
               mail(0);
            mail((group << 16) | (any() & 0xFFFF) | 0x8080);
         }
      }
   }
   take_mails();
   mail(light ? 0x80000000 : 0xCDD10003);
   take_mails();
   if (below(3))
   {
      const u32 voice = below(s_zelda_voices);
      zelda_voice(crc, VOICES + voice * zelda_voice_size(crc), below(2) != 0);
   }
}

static void run_gba(u32 crc)
{
   (void)crc;
   s_at = LIST;
   words(16);
   put32(LIST, spoil(0x3000));
   put32(LIST + 16, spoil(0x3020));
   take_mails();
   mail(0xABBA0000);
   mail(spoil(LIST));
   take_mails();
   /* then the memory card one, then the ROM */
   put32(0x4000, 0x65D6CC6F);
   mail(0xCDD10001);
   mail(0);
   mail(0);
   mail(0);
   mail(spoil(0x4000));
   mail(spoil(0x1000));
   mail(0);
   mail(0x10);
   mail(0);
   mail(0);
   mail(0);
   take_mails();
   mail(0xFF000000);
   take_mails();
   mail(0x1234);
   take_mails();
   put32(0x4000, 0xDD7E72D5);
   mail(0x80F3A001);
   mail(spoil(0x4000));
   mail(0x80F3C002);
   mail(0);
   mail(0x80F3A002);
   mail(spoil(0x1000));
   mail(0x80F3B002);
   mail(0);
   mail(0x80F3D001);
   mail(0x10);
}

typedef struct program
{
   const char *name;
   u32 crc;
   void (*run)(u32 crc);
   void (*setup)(u32 crc);
   bool wii;
   u32 digest;
} program_t;

static const program_t s_programs[] = {
      {"ax", 0x3ad3b7ac, run_ax, NULL, false, 0x4e9e9f0f},
      {"ax", 0x3daf59b9, run_ax, NULL, false, 0x4e9e9f0f},
      {"ax", 0x4e8a8b21, run_ax, NULL, false, 0x6d941da8},
      {"ax", 0x07f88145, run_ax, NULL, false, 0x4e9e9f0f},
      {"ax", 0xe2136399, run_ax, NULL, false, 0x4e9e9f0f},
      {"ax", 0x347112ba, run_ax, NULL, true, 0x9bba28df},
      {"ax", 0xfa450138, run_ax, NULL, true, 0xc11c632f},
      {"ax", 0xadbc06bd, run_ax, NULL, true, 0x1506a40f},
      {"ax", 0x4cc52064, run_ax, NULL, true, 0x9bba28df},
      {"ax", 0xd9c4bf34, run_ax, NULL, true, 0x6c93f3ce},
      {"ax", 0x7699af32, run_ax, NULL, true, 0xc11c632f},
      {"zelda", 0x86840740, run_zelda, zelda_setup, false, 0x6c5fd665},
      {"zelda", 0x6ca33a6d, run_zelda, zelda_setup, false, 0x92d7487f},
      {"zelda", 0xd643001f, run_zelda, zelda_setup, true, 0x92c0b145},
      {"zelda", 0x6ba3b3ea, run_zelda, zelda_setup, false, 0xbc345f17},
      {"zelda", 0x24b22038, run_zelda, zelda_setup, false, 0xc7d236c0},
      {"zelda", 0x2fcdf1ec, run_zelda, zelda_setup, false, 0x92d7487f},
      {"zelda", 0xdf059f68, run_zelda, zelda_setup, false, 0x304bf1ab},
      {"zelda", 0x4be6a5cb, run_zelda, zelda_setup, false, 0x304bf1ab},
      {"zelda", 0x267fd05a, run_zelda, zelda_setup, false, 0x5d9ebd7a},
      {"zelda", 0x42f64ac4, run_zelda, zelda_setup, false, 0x304bf1ab},
      {"zelda", 0x56d36052, run_zelda, zelda_setup, false, 0x8621222b},
      {"zelda", 0x6c3f6f94, run_zelda, zelda_setup, true, 0x92c0b145},
      {"zelda", 0xb7eb9a9c, run_zelda, zelda_setup, true, 0x92c0b145},
      {"zelda", 0xeaeb38cc, run_zelda, zelda_setup, true, 0x92c0b145},
      {"asnd", 0x8d69a19b, run_asnd, NULL, false, 0x3b1c81c2},
      {"asnd", 0xcc2fd441, run_asnd, NULL, false, 0x95b32ebb},
      {"asnd", 0xa81582e2, run_asnd, NULL, false, 0xc1b79d7f},
      {"asnd", 0xdbbeeb61, run_asnd, NULL, false, 0xc1b79d7f},
      {"asnd", 0xbad876ef, run_asnd, NULL, false, 0xc1b79d7f},
      {"asnd", 0xfa9c576f, run_asnd, NULL, false, 0x3ef23a53},
      {"asnd", 0x614dd145, run_asnd, NULL, false, 0x3ef23a53},
      {"asnd", 0x5dbf8bf1, run_asnd, NULL, false, 0x3ef23a53},
      {"asnd", 0x373a950e, run_asnd, NULL, false, 0x3ef23a53},
      {"aesnd", 0x008366af, run_aesnd, NULL, false, 0xd79e7708},
      {"aesnd", 0x078066ab, run_aesnd, NULL, false, 0xbf561396},
      {"aesnd", 0x5ad4d933, run_aesnd, NULL, false, 0xd7119ff4},
      {"aesnd", 0x84c680a9, run_aesnd, NULL, false, 0xd7119ff4},
      {"aesnd", 0xa02a6131, run_aesnd, NULL, false, 0xd7119ff4},
      {"aesnd", 0x2e5e4100, run_aesnd, NULL, false, 0xd7119ff4},
      {"aesnd", 0x002e5e41, run_aesnd, NULL, false, 0xd7119ff4},
      {"gba", 0xdd7e72d5, run_gba, NULL, false, 0xab53581b},
};

static u32 memory_digest(void)
{
   u32 h = 1;
   u32 i;
   for (i = 0; i < RAM_SIZE; i += 4)
      h = digest(h, common_read_be32(s_ram + i));
   return h;
}

/* A program of some frames; its digest */
static u32 run(const program_t *program, u32 seed, int replace_at, u32 frames)
{
   u32 h = 1;
   u32 i;
   s_seed         = seed * 2654435761u | 1;
   s_coefficients = (seed & 3) != 0;
   s_mails        = 1;
   memset(s_ram, 0, RAM_SIZE);
   for (i = 0; i < ARAM_SIZE; i += 4)
      common_write_be32(s_aram + i, any());
   start(program->crc, program->wii);
   if (program->setup)
      program->setup(program->crc);
   for (i = 0; i < frames; i++)
   {
      if ((int)i == replace_at)
         replace(program->crc);
      /* the other half of the last mail can be read again */
      s_mails = digest(s_mails, dsp_hle_read_mailbox_low(s_hle, false));
      program->run(program->crc);
      h = digest(h, memory_digest());
      h = digest(h, s_mails);
      if (s_hostile && !below(4))
         mail(spoil(any()));
      if (s_hostile && !below(8))
         replace(program->crc);
   }
   return h;
}

/* ---- Programs that hung or went out of bounds, each by itself */

static void boundary_case(const char *name, u32 crc, bool ok)
{
   if (!ok)
      fail(name, crc);
}

static void begin(u32 crc, bool wii)
{
   s_seed         = 12345;
   s_coefficients = true;
   memset(s_ram, 0, RAM_SIZE);
   start(crc, wii);
   take_mails();
}

static void ax_voice_on(u32 to, u32 next, u32 rate)
{
   s_at = to;
   address(next);
   put16(to + 14, 1);
   put16(to + 8, 0);
   put16(to + (55 + 1) * 2, 0x19); /* PCM8 */
   put16(to + (55 + 5) * 2, 0x1000);
   put16(to + (55 + 24) * 2, 0x100);
   put16(to + 83 * 2, rate);
}

static void boundary_cases(void)
{
   u32 i;

   s_hostile = false;

   /* a list that goes on with itself */
   begin(0x3ad3b7ac, false);
   s_at = LIST;
   word(0x0E);
   address(OUTPUT);
   address(OUTPUT + 0x1000);
   word(0x0D);
   address(LIST);
   word(16);
   mail(0xBABE0010);
   mail(LIST);
   take_mails();

   /* one that goes on where there is no memory: the end is reported, the list not begun again */
   begin(0x3ad3b7ac, false);
   put32(TABLES, 7);
   s_at = LIST;
   word(0);
   address(TABLES);
   word(0x0E);
   address(OUTPUT);
   address(OUTPUT + 0x1000);
   word(0x0D);
   address(0x3F000000);
   word(16);
   mail(0xBABE0020);
   mail(LIST);
   take_mails();
   boundary_case("a list that goes on nowhere does not end", 0x3ad3b7ac, s_last_mail == 0xDCD10002);

   /* voices in a circle */
   for (i = 0; i < 2; i++)
   {
      const u32 crc = i ? 0xd9c4bf34 : 0x3ad3b7ac;
      begin(crc, i != 0);
      if (i)
      {
         put32(VOICES, VOICES + 0x200);
         put32(VOICES + 0x200, VOICES);
         put16(VOICES + 16, 1);
         put16(VOICES + 0x200 + 16, 1);
      }
      else
      {
         ax_voice_on(VOICES, VOICES + 0x200, 1);
         ax_voice_on(VOICES + 0x200, VOICES, 1);
      }
      s_at = LIST;
      word(i ? 4 : 2);
      address(VOICES);
      word(i ? 0 : 3);
      word(i ? 0x0E : 0x0F);
      mail(0xBABE0010);
      mail(LIST);
      take_mails();
      boundary_case("voices in a circle do not end", crc, s_last_mail == 0xDCD10002);
   }

   /* a command that is not one leaves the rest of the words alone */
   begin(0xd9c4bf34, true);
   for (i = 0; i < 0x400; i++)
      put16(LIST + i * 2, 0x7F);
   mail(0xBABE0400);
   mail(LIST);
   take_mails();
   boundary_case("unknown commands do not end", 0xd9c4bf34, s_last_mail == 0xDCD10002);

   /* coefficients past the table */
   begin(0x3ad3b7ac, false);
   ax_voice_on(VOICES, 0, 1);
   put16(VOICES + 10, 0xFFFF);
   s_at = LIST;
   word(2);
   address(VOICES);
   word(3);
   word(0x0F);
   mail(0xBABE0010);
   mail(LIST);
   take_mails();

   /* a voice with a layout that is not known plays */
   begin(0x2ea36ce6, true);
   put16(VOICES + 16, 1);
   put16(VOICES + 20, 0x8000);
   put16(VOICES + 14, 0x0001);
   put16(VOICES + (60 - 5) * 2 + 2, 0x0A);
   put16(VOICES + (60 - 5) * 2 + 10, 0x7000);
   put16(VOICES + (60 - 5) * 2 + 12, 0);
   put16(VOICES + (60 - 5) * 2 + 24 * 2, 0x800);
   put16(VOICES + (88 - 5) * 2, 1);
   put16(VOICES + (58 - 5) * 2, 0x8000);
   s_at = LIST;
   word(4);
   address(VOICES);
   word(0x0E);
   mail(0xBABE0010);
   mail(LIST);
   take_mails();
   boundary_case("a voice of a version not known does not play", 0x2ea36ce6,
         common_read_be16(s_ram + VOICES + (60 - 5) * 2 + 14) == 96);

   /* where the blocks have what: the fields that follow the parts not all of them have. An update
    * lets the voice through to the remote's speaker in the last millisecond, by the word it has in
    * emulated memory; and with none of the updates, the remote's fields come 5 words earlier. */
   for (i = 0; i < 3; i++)
   {
      static const u32 crcs[]    = {0xfa450138, 0xd9c4bf34, 0x347112ba};
      static const u8 remotes[]  = {106, 101, 107};
      const u32 base             = i ? 55 : 60; /* the sample's address */
      const u32 remote           = VOICES + remotes[i] * 2;
      u32 k;
      bool ok = true;
      begin(crcs[i], true);
      put16(VOICES + 16, 1);
      put16(VOICES + base * 2 - 4, 0x7FFF);
      put16(VOICES + base * 2 + 2, 0x0A);
      put16(VOICES + base * 2 + 10, 0x7000);
      put16(VOICES + base * 2 + 48, 0x800);
      put16(VOICES + (base + 28) * 2, 1);
      put16(VOICES + 8, 1);
      put16(remote + 2, 0x0001);
      put16(remote + 4, 0x7FFF);
      for (k = 0; k < 0x10000; k++)
         s_aram[k] = 0x40;
      if (i)
         put16(remote, 1);
      else
      {
         put16(VOICES + 41 * 2 + 4, 1);
         put32(VOICES + 44 * 2, UPDATES);
         put16(UPDATES, 106);
         put16(UPDATES + 2, 1);
      }
      s_at = LIST;
      word(4);
      address(VOICES);
      if (!i)
         word(5);
      word(i ? 0x0D : 0x0E);
      for (k = 0; k < 4; k++)
         address(OUTPUT + k * 0x100);
      word(i ? 0x0E : 0x0F);
      mail(0xBABE0020);
      mail(LIST);
      take_mails();
      for (k = 0; k < 18; k++)
      {
         const bool loud = common_read_be16(s_ram + OUTPUT + k * 2) != 0;
         if (k == (i ? 0u : 12u) || k == 17 || (!i && k < 12))
            ok = ok && loud == (i || k >= 12);
      }
      boundary_case("a voice's fields for the remote are elsewhere", crcs[i], ok);
   }

   /* a program with more commands counted than sent */
   begin(0x86840740, false);
   mail(2);
   mail(0x00000001);
   mail(0x00000002);
   mail(1);
   mail(0x8E000000);
   take_mails();

   /* samples that are repeated from past their last one */
   begin(0x2fcdf1ec, false);
   zelda_setup(0x2fcdf1ec);
   zelda_voice(0x2fcdf1ec, VOICES, true);
   put16(VOICES, 1);
   put16(VOICES + 2, 0);
   put16(VOICES + 4, 0x1000);
   put16(VOICES + 12, 0);
   put16(VOICES + 0x80 * 2, 16);
   put16(VOICES + 0x81 * 2, 1);
   put16(VOICES + 0x88 * 2, 0);
   put16(VOICES + 0x89 * 2, 64);
   put16(VOICES + 0x8A * 2, 0);
   put16(VOICES + 0x8B * 2, 64);
   run_zelda(0x2fcdf1ec);

   /* the most samples a frame can take, decoded 16 at a time from the middle of 16 */
   for (i = 0; i < 16; i++)
   {
      u32 k;
      begin(0x2fcdf1ec, false);
      zelda_setup(0x2fcdf1ec);
      for (k = 0; k < s_zelda_voices; k++)
      {
         const u32 to = VOICES + k * 0x180;
         zelda_voice(0x2fcdf1ec, to, true);
         put16(to, 1);
         put16(to + 2, 0);
         put16(to + 4, 0xFFFF);
         put16(to + 12, 0);
         put16(to + 0x30 * 2, 0xFFFF);
         put16(to + 0x80 * 2, i & 1 ? 5 : 9);
         put16(to + 0x81 * 2, 1);
         put32(to + 0x88 * 2, 0);
         put32(to + 0x8A * 2, 100 + k);
      }
      run_zelda(0x2fcdf1ec);
      run_zelda(0x2fcdf1ec);
   }

   /* the ROM: where a microcode is not booted, the next mail is no other boot */
   begin(0, false);
   put32(0x4000, 0xDD7E72D5);
   mail(0x80F3A001);
   mail(0x3F000000);
   mail(0x80F3A002);
   mail(0x1000);
   mail(0x80F3D001);
   mail(0x10);
   take_mails();
   mail(0x80F3A001);
   mail(0x4000);
   mail(0x80F3D001);
   mail(0x10);
   take_mails();
   boundary_case("the ROM does not boot after a boot that failed", 0,
         dsp_ucode_crc(s_hle->ucode) == 0xDD7E72D5);
}

int main(int argc, char **argv)
{
   const u32 rounds = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 10;
   const u32 seed   = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 1;
   u32 i, k;

   s_ram  = (u8*)malloc(RAM_SIZE);
   s_aram = (u8*)malloc(ARAM_SIZE);
   if (!s_ram || !s_aram)
      return 2;

   for (i = 0; i < COUNT(s_programs); i++)
   {
      const program_t *const program = &s_programs[i];
      u32 h                          = 1;
      s_hostile                      = false;
      for (k = 0; k < 12; k++)
         h = digest(h, run(program, k + 1, -1, 4));
      if (argc > 3)
         printf("      {\"%s\", 0x%08x, run_%s, %s, %s, 0x%08x},\n", program->name,
               (unsigned)program->crc, program->name, program->setup ? "zelda_setup" : "NULL",
               program->wii ? "true" : "false", (unsigned)h);
      else if (h != program->digest)
      {
         if (s_failures++ < 20)
            printf("%s %08x: it does not make what it did (%08x, not %08x)\n", program->name,
                  (unsigned)program->crc, (unsigned)h, (unsigned)program->digest);
      }
   }
   if (argc > 3)
      return 0;

   for (k = 0; k < rounds; k++)
   {
      for (i = 0; i < COUNT(s_programs); i++)
      {
         const program_t *const program = &s_programs[i];
         const u32 which                = (seed * 7919 + k) * 64 + i;
         s_hostile                      = false;
         if (run(program, which, -1, 4) != run(program, which, 1 + (int)(k % 3), 4))
            fail("another DSP with its state does not go on the same", program->crc);
         s_hostile = true;
         run(program, which, -1, 4);
      }
   }
   boundary_cases();

   dsp_hle_delete(s_hle);
   free(s_ram);
   free(s_aram);
   if (s_failures)
   {
      printf("FAIL: %d\n", s_failures);
      return 1;
   }
   printf("PASS: %u programs of %u microcodes\n", (unsigned)(rounds * COUNT(s_programs)),
         (unsigned)COUNT(s_programs));
   return 0;
}
