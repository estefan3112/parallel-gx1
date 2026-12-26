/* discdrive: gives the disc interface made-up commands with made-up discs.
 *
 *    discdrive [rounds] [seed]
 *
 * It checks that
 *  - the registers, the memory, the interrupts, the sound and the times of all
 *    of it are as when the digests below were taken, which was from the C++
 *    this came from, with what a read does that is started during another put
 *    right there;
 *  - a state saved between two commands and loaded into another drive goes on
 *    the same, and is saved again the same;
 *  - a state cut short is loaded no further than it goes, and one with a disc
 *    where there is none does not end the reads that are under way.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows. */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Boot/BootParameters.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/DI/DiDevice.h"
#include "DiscIO/Volume.h"

#define RAM_SIZE   0x400000
#define IMAGE_SIZE 0x100000
#define SLACK      0x100000 /* the image goes on for a read that begins at its end */
#define COUNT(a)   (sizeof(a) / sizeof((a)[0]))
#define DI(reg)    (0x0C006000u + (reg))

static int s_failures;
static u32 s_digest;

static u32 mix(u32 h, u32 v)
{
   h = (h ^ v) * 0x01000193;
   return h ^ (h >> 15);
}

static void note(u32 v)
{
   s_digest = mix(s_digest, v);
}

static void note64(u64 v)
{
   note((u32)(v >> 32));
   note((u32)v);
}

static void note_bytes(const u8 *data, size_t size)
{
   size_t i;
   for (i = 0; i + 4 <= size; i += 4)
      note(data[i] | ((u32)data[i + 1] << 8) | ((u32)data[i + 2] << 16) | ((u32)data[i + 3] << 24));
   for (; i < size; i++)
      note(data[i]);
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

/* ---- The console */

static union
{
   double align;
   u8 bytes[0x4000];
} s_system;
static u8 s_ram[RAM_SIZE];
static bool s_wii;
static bool s_fast;
static core_timing_t s_timing;
static system_timers_t s_timers;
static audio_interface_t s_ai;
static core_game_t s_game;
static dvd_interface_t s_dvdi;
static dvd_thread_t s_dvdt;
static mmio_mapping_t *s_mmio;

config_bool_t MAIN_FAST_DISC_SPEED;
config_bool_t MAIN_AUTO_DISC_CHANGE;
config_bool_t SESSION_SHOULD_FAKE_ERROR_001;
retro_atomic_64_t common_config_version = 1;
u32 exi_ipl_rtc_flags;

struct memory_manager *core_system_memory(core_system_t *system)
{
   return (struct memory_manager*)system;
}

struct system_timers *core_system_timers(core_system_t *system)
{
   (void)system;
   return &s_timers;
}

struct core_timing *core_system_timing(core_system_t *system)
{
   (void)system;
   return &s_timing;
}

struct processor_interface *core_system_processor_interface(core_system_t *system)
{
   return (struct processor_interface*)system;
}

struct audio_interface *core_system_audio_interface(core_system_t *system)
{
   (void)system;
   return &s_ai;
}

struct dvd_interface *core_system_dvd_interface(core_system_t *system)
{
   (void)system;
   return &s_dvdi;
}

struct dvd_thread *core_system_dvd_thread(core_system_t *system)
{
   (void)system;
   return &s_dvdt;
}

bool core_system_is_wii(void)
{
   return s_wii;
}

bool core_system_is_triforce(void)
{
   return false;
}

bool core_is_cpu_thread(void)
{
   return true;
}

const core_game_t *core_game_enter(void)
{
   return &s_game;
}

void core_game_exit(void)
{
}

void core_display_message(const char *format, ...)
{
   note((u32)strlen(format));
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
   note(0xA1E27);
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

bool common_log_is_enabled(int type, int level)
{
   (void)type;
   (void)level;
   return false;
}

bool config_reread_bool(config_bool_t *setting)
{
   return setting == &MAIN_FAST_DISC_SPEED ? s_fast : setting == &MAIN_AUTO_DISC_CHANGE;
}

void config_set_bool(int layer, const config_bool_t *setting, bool value)
{
   (void)layer;
   (void)setting;
   note(value);
}

void pi_set_interrupt(struct processor_interface *pi, u32 cause, bool set)
{
   (void)pi;
   note(cause * 2 + set);
}

void ios_di_finish_command(dvd_interrupt_t interrupt)
{
   note(0x105000 + (u32)interrupt);
}

uint64_t ios_di_current_partition(void)
{
   return DISC_PARTITION_NONE;
}

void boot_set_running_partition(const disc_volume_t *disc, uint64_t partition)
{
   (void)disc;
   note64(partition);
}

void am_mediaboard_init(core_system_t *system)
{
   (void)system;
}

void am_mediaboard_shutdown(void)
{
}

void am_mediaboard_do_state(struct pointer_wrap *p)
{
   (void)p;
}

bool am_mediaboard_execute(u32 *command, u32 *immediate, u32 address, u32 length)
{
   (void)command;
   (void)immediate;
   (void)address;
   (void)length;
   return false;
}

/* right and left, as they come out of the mixer */
void field_audio_mix_rl(enum field_audio_mix id, const int16_t *pairs, size_t frames)
{
   size_t i;
   (void)id;
   for (i = 0; i < frames * 2; i++)
      note((u16)pairs[i]);
}

static u8 *ram_at(u32 address, size_t size)
{
   address &= 0x3FFFFFFF;
   if (address >= RAM_SIZE || size > RAM_SIZE - address)
      return NULL;
   return s_ram + address;
}

void mem_copy_to_emu(struct memory_manager *memory, u32 address, const void *data, size_t size)
{
   u8 *const to = ram_at(address, size);
   (void)memory;
   if (to && size)
      memcpy(to, data, size);
   note64(s_timing.globals.global_timer);
   note(address);
   note((u32)size);
}

void mem_memset(struct memory_manager *memory, u32 address, u8 value, size_t size)
{
   u8 *const to = ram_at(address, size);
   (void)memory;
   if (to)
      memset(to, value, size);
}

void mem_write_u8(struct memory_manager *memory, u8 value, u32 address)
{
   mem_memset(memory, address, value, 1);
}

void mem_write_u32(struct memory_manager *memory, u32 value, u32 address)
{
   mem_write_u8(memory, (u8)(value >> 24), address);
   mem_write_u8(memory, (u8)(value >> 16), address + 1);
   mem_write_u8(memory, (u8)(value >> 8), address + 2);
   mem_write_u8(memory, (u8)value, address + 3);
}

/* ---- The events */

typedef struct event
{
   s64 time;
   u64 userdata;
   u32 type;
} event_t;

static event_t s_events[512]; /* in the order they are due, then that they were made in */
static u32 s_num_events;

ct_event_type_t *ct_register_event(core_timing_t *ct, const char *name, ct_callback_t callback)
{
   ct_event_type_t *const type = &ct->event_types[ct->num_event_types++];
   type->callback              = callback;
   return name ? type : NULL;
}

void ct_schedule_event(core_timing_t *ct, s64 cycles, ct_event_type_t *type, u64 userdata,
      ct_from_t from)
{
   const s64 time = ct->globals.global_timer + cycles;
   u32 i          = s_num_events;
   (void)from;
   if (s_num_events == COUNT(s_events))
   {
      printf("more events than the test has room for\n");
      exit(2);
   }
   s_num_events++;
   for (; i > 0 && s_events[i - 1].time > time; i--)
      s_events[i] = s_events[i - 1];
   s_events[i].time     = time;
   s_events[i].userdata = userdata;
   s_events[i].type     = (u32)(type - ct->event_types);
   note64((u64)time);
   note64(userdata);
   note(s_events[i].type);
}

void ct_force_exception_check(core_timing_t *ct, s64 cycles)
{
   (void)ct;
   (void)cycles;
}

static void run_for(u64 cycles)
{
   const s64 until = s_timing.globals.global_timer + (s64)cycles;
   while (s_num_events && s_events[0].time <= until)
   {
      const event_t event = s_events[0];
      memmove(s_events, s_events + 1, --s_num_events * sizeof(event));
      /* some come late */
      s_timing.globals.global_timer = event.time + (event.time & 15);
      s_timing.event_types[event.type].callback(
            (core_system_t*)&s_system, event.userdata, event.time & 15);
   }
   if (s_timing.globals.global_timer < until)
      s_timing.globals.global_timer = until;
}

/* ---- The discs */

struct disc_volume
{
   u64 size;
   bool accurate;
   bool wii;
   bool lent;   /* it is not compressed */
   bool hashes; /* its partitions are encrypted */
   bool damaged;
   bool open;
};

static u8 s_image[IMAGE_SIZE + SLACK];
static struct disc_volume s_discs[8];
static u32 s_open_discs;

static disc_volume_t *new_disc(void)
{
   u32 i;
   for (i = 0; i < COUNT(s_discs); i++)
   {
      struct disc_volume *const disc = &s_discs[i];
      if (disc->open)
         continue;
      s_open_discs++;
      disc->open     = true;
      disc->wii      = s_wii;
      disc->size     = s_wii ? UINT64_C(4699979776) : UINT64_C(1459978240);
      disc->accurate = below(3) != 0;
      disc->lent     = below(2) != 0;
      disc->hashes   = below(3) != 0;
      disc->damaged  = below(4) == 0;
      return disc;
   }
   printf("discs are not closed\n");
   exit(2);
}

disc_volume_t *disc_volume_open_disc(const char *path)
{
   note((u32)strlen(path));
   return strcmp(path, "none") ? new_disc() : NULL;
}

void disc_volume_close(disc_volume_t *disc)
{
   if (!disc)
      return;
   s_open_discs--;
   disc->open = false;
}

disc_platform_t disc_volume_platform(const disc_volume_t *disc)
{
   return disc->wii ? DISC_PLATFORM_WII_DISC : DISC_PLATFORM_GAMECUBE_DISC;
}

void disc_volume_game_id(const disc_volume_t *disc, uint64_t partition, char *out, size_t size)
{
   (void)partition;
   (void)size;
   strcpy(out, disc->lent ? "GAMEID" : "OTHER");
}

bool disc_volume_title_id(const disc_volume_t *disc, uint64_t partition, uint64_t *title_id)
{
   (void)partition;
   *title_id = 5;
   return disc->accurate;
}

const struct es_blob *disc_volume_tmd(const disc_volume_t *disc, uint64_t partition)
{
   (void)partition;
   return (const struct es_blob*)disc;
}

const struct es_blob *disc_volume_ticket(const disc_volume_t *disc, uint64_t partition)
{
   (void)partition;
   return (const struct es_blob*)disc;
}

bool disc_volume_is_datel(const disc_volume_t *disc)
{
   (void)disc;
   return false;
}

bool disc_volume_is_directory(const disc_volume_t *disc)
{
   return disc->damaged;
}

uint64_t disc_volume_data_size(const disc_volume_t *disc, bool *accurate)
{
   *accurate = disc->accurate;
   return disc->size;
}

uint64_t disc_volume_biggest_offset(const disc_volume_t *disc)
{
   return disc->size - 0x1000000;
}

bool disc_volume_has_large_blocks(const disc_volume_t *disc)
{
   return !disc->lent && disc->damaged;
}

uint64_t disc_volume_raw_offset(const disc_volume_t *disc, uint64_t partition, uint64_t offset)
{
   if (partition == DISC_PARTITION_NONE)
      return offset;
   if (!disc->hashes)
      return partition + 0x20000 + offset;
   return partition + 0x20000 + offset / DISC_WII_BLOCK_DATA_SIZE * 0x8000 + 0x400 +
         offset % DISC_WII_BLOCK_DATA_SIZE;
}

bool disc_volume_has_wii_hashes(const disc_volume_t *disc)
{
   return disc->hashes;
}

static const u8 *image_at(const disc_volume_t *disc, u64 partition, u64 offset, u64 length)
{
   const u64 raw = disc_volume_raw_offset(disc, partition, offset);
   if (length > SLACK || (disc->damaged && (raw >> 20) % 8 == 5))
      return NULL;
   return s_image + raw % IMAGE_SIZE;
}

const uint8_t *disc_volume_view(
      const disc_volume_t *disc, uint64_t partition, uint64_t offset, uint64_t length)
{
   if (!disc->lent || (partition != DISC_PARTITION_NONE && disc->hashes))
      return NULL;
   return image_at(disc, partition, offset, length);
}

void disc_volume_prefetch(
      const disc_volume_t *disc, uint64_t partition, uint64_t offset, uint64_t length)
{
   (void)disc;
   (void)partition;
   (void)offset;
   (void)length;
}

bool disc_volume_read(const disc_volume_t *disc, uint64_t partition, uint64_t offset,
      uint64_t length, uint8_t *data)
{
   const u8 *const from = image_at(disc, partition, offset, length);
   if (!from)
      return false;
   memcpy(data, from, (size_t)length);
   return true;
}

bool disc_volume_file_at(const disc_volume_t *disc, uint64_t partition, uint64_t offset,
      uint64_t *file_offset, uint32_t *file_size, char *path, size_t path_size)
{
   (void)disc;
   (void)partition;
   (void)offset;
   (void)file_offset;
   (void)file_size;
   (void)path;
   (void)path_size;
   return false;
}

/* ---- The drive */

static u32 read_register(u32 reg)
{
   return mmio_handler_read32(
         mmio_read32_handler(s_mmio, DI(reg)), (core_system_t*)&s_system, DI(reg));
}

static void write_register(u32 reg, u32 value)
{
   mmio_handler_write32(
         mmio_write32_handler(s_mmio, DI(reg)), (core_system_t*)&s_system, DI(reg), value);
}

static void insert(disc_volume_t *disc)
{
   path_list_t paths;
   path_list_init(&paths);
   if (below(2))
   {
      path_list_add(&paths, "one");
      path_list_add(&paths, "other");
   }
   dvdi_set_disc(&s_dvdi, disc, &paths);
   path_list_free(&paths);
}

static void start(void)
{
   memset(&s_timing, 0, sizeof(s_timing));
   s_timing.is_global_timer_sane = true;
   s_num_events                  = 0;
   dvdi_construct(&s_dvdi, (core_system_t*)&s_system);
   dvdt_construct(&s_dvdt, (core_system_t*)&s_system);
   dvdi_register_mmio(&s_dvdi, s_mmio, 0x0C006000, s_wii);
   dvdi_init(&s_dvdi);
}

static void stop(void)
{
   dvdi_shutdown(&s_dvdi);
   dvdt_destroy(&s_dvdt);
   dvdi_destroy(&s_dvdi);
   if (s_open_discs)
   {
      printf("a disc is not closed\n");
      s_failures++;
      memset(s_discs, 0, sizeof(s_discs));
      s_open_discs = 0;
   }
}

static u8 s_state[2][0x800000];

static size_t save(int which)
{
   u8 *at = s_state[which];
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, sizeof(s_state[which]), POINTER_WRAP_WRITE);
   dvdi_do_state(&s_dvdi, &p);
   if (p.mode != POINTER_WRAP_WRITE)
   {
      printf("the state is larger than the test has room for\n");
      exit(2);
   }
   return (size_t)(at - s_state[which]);
}

static bool load(size_t size)
{
   u8 *at = s_state[0];
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, size, POINTER_WRAP_READ);
   dvdi_do_state(&s_dvdi, &p);
   return pointer_wrap_is_read(&p) && at == s_state[0] + size;
}

/* Another drive with the same disc and the state of this one */
static void replace(void)
{
   const s64 now                 = s_timing.globals.global_timer;
   const u32 digest              = s_digest;
   const u32 seed                = s_seed;
   const u32 rtc                 = exi_ipl_rtc_flags;
   const size_t size             = save(0);
   const bool has_disc           = s_dvdt.disc != NULL;
   const u32 num_events          = s_num_events;
   const u64 end                 = s_dvdi.disc_end_offset;
   const unsigned next_disc      = s_dvdi.auto_disc_change_index;
   const struct disc_volume disc = has_disc ? *s_dvdt.disc : s_discs[0];
   path_list_t paths;
   static event_t events[COUNT(s_events)];
   memcpy(events, s_events, sizeof(events));
   path_list_init(&paths);
   path_list_move(&paths, &s_dvdi.auto_disc_change_paths);

   stop();
   start();
   if (has_disc)
   {
      disc_volume_t *const same = new_disc();
      *same                     = disc;
      insert(same);
   }
   path_list_move(&s_dvdi.auto_disc_change_paths, &paths);
   if (!load(size))
   {
      printf("a state is not read to its end\n");
      s_failures++;
   }
   memcpy(s_events, events, sizeof(events));
   s_num_events                  = num_events;
   s_timing.globals.global_timer = now;
   s_dvdi.disc_end_offset        = end;
   s_dvdi.auto_disc_change_index = next_disc;
   exi_ipl_rtc_flags             = rtc;
   s_digest                      = digest;
   s_seed                        = seed;
   if (save(1) != size || memcmp(s_state[0], s_state[1], size))
   {
      printf("a state loaded is not saved the same\n");
      s_failures++;
   }
}

/* ---- What it is given */

static u32 s_last_read; /* a quarter of its offset */

/* Near the last read, anywhere, or around the end of the disc */
static u32 read_position(void)
{
   switch (below(8))
   {
   case 0:
      s_last_read = below(1459978240 / 4);
      break;
   case 1:
      s_last_read = (s_wii ? 4699979776u / 4 : 1459978240u / 4) - below(0x4000);
      break;
   case 2:
      break;
   case 3:
      s_last_read = s_last_read > 0x10000 ? s_last_read - below(0x10000) : 0;
      break;
   default:
      s_last_read += below(0x40000);
      break;
   }
   return s_last_read & ~7u;
}

static u32 read_length(void)
{
   switch (below(8))
   {
   case 0:
      return 0x20;
   case 1:
      return below(4) ? 0x20 * below(0x4000) : 0;
   default:
      return 0x20 * below(0x1000);
   }
}

static void command(void)
{
   static const u8 commands[] = {0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xA8, 0xE1, 0xE1, 0xE1,
         0xE2, 0xE2, 0xE4, 0xE0, 0xE0, 0xE3, 0x12, 0xAB, 0xDA, 0xA4, 0xAD, 0xD0, 0xD1, 0xD2, 0xD9,
         0xDB, 0xDC, 0xDD, 0xDF, 0x55, 0xEE, 0xFE, 0xFF, 0x33};
   const u32 what   = commands[below(sizeof(commands))];
   const u32 length = read_length();
   const bool last  = what == 0xE1 && !below(3); /* the stream is to end with its track */
   u32 word         = what << 24;
   switch (what)
   {
   case 0xA8:
      word |= below(5) ? 0 : below(3) ? 0x40 : 1;
      break;
   case 0xE1:
   case 0xE2:
      word |= last ? 0 : below(5) << 16;
      break;
   case 0xE4:
      word |= (below(4) != 0) << 16;
      word |= 10;
      break;
   case 0xE3:
      if (below(4))
         return;
      word |= below(32) << 16;
      break;
   }
   write_register(0x08, word);
   write_register(0x0C, read_position());
   write_register(0x10, last ? 0 : length);
   if (last)
      write_register(0x0C, 0);
   write_register(0x14, below(RAM_SIZE - 0x100000));
   write_register(0x18, below(6) ? length : 0x20 * below(0x800));
   write_register(0x1C, 3);
}

static void act(void)
{
   switch (below(24))
   {
   case 0:
   {
      const u32 reg = below(10);
      write_register(4 * reg, any());
      break;
   }
   case 1:
      write_register(0x00, 0x2A | (any() & 0x54));
      break;
   case 2:
      dvdi_set_interrupt_enabled(&s_dvdi, (dvd_interrupt_t)below(4), true);
      break;
   case 3:
      dvdi_set_interrupt_enabled(&s_dvdi, (dvd_interrupt_t)below(4), false);
      break;
   case 4:
      dvdi_clear_interrupt(&s_dvdi, (dvd_interrupt_t)below(4));
      break;
   case 5:
      if (!below(6))
         dvdi_reset_drive(&s_dvdi, true);
      break;
   case 6:
      if (!below(6))
         dvdi_change_disc(&s_dvdi, below(2) ? "one" : below(4) ? "another" : "none");
      break;
   case 7:
      if (!below(10))
         dvdi_eject_disc(&s_dvdi, below(2) ? DVD_EJECT_USER : DVD_EJECT_SOFTWARE);
      break;
   case 8:
   case 9:
   case 10:
   {
      const u32 position  = below(0x1000000) & ~7u;
      const u32 length    = read_length();
      const u32 to        = below(RAM_SIZE - 0x100000) & ~31u;
      const u64 partition = (u64)(1 + below(4)) * 0x8000000;
      dvdi_perform_decrypting_read(&s_dvdi, position, length, to, partition, DVD_REPLY_IOS);
      break;
   }
   case 11:
      if (!below(4))
         dvdi_force_out_of_bounds_read(&s_dvdi, DVD_REPLY_IOS);
      break;
   case 12:
   {
      static u8 data[0x4000];
      const u32 length = below(sizeof(data));
      const u64 offset = below(0x40000000);
      const bool done  = dvdt_read_now(&s_dvdt, data, offset, length);
      note(done);
      if (done)
         note_bytes(data, length);
      break;
   }
   case 13:
      s_ai.control ^= AI_CR_PSTAT;
      break;
   case 14:
      s_ai.control ^= AI_CR_AISFR;
      s_ai.ais_sample_rate_divisor = s_ai.control & AI_CR_AISFR ? 1124 * 2 : 1124 * 3;
      break;
   case 15:
   {
      const u64 title = 4 + below(2);
      note(dvdi_update_running_game_metadata(&s_dvdi, below(2) ? &title : NULL));
      break;
   }
   case 16:
      dvdi_set_drive_state(&s_dvdi, DVD_DRIVE_READY_NO_READS_MADE);
      dvdi_audio_buffer_config(&s_dvdi, true, 10);
      break;
   default:
      command();
      break;
   }
}

static u32 run(u32 seed, int replace_at)
{
   u32 i;
   s_seed   = seed * 2654435761u | 1;
   s_digest = 1;
   memset(s_ram, 0, sizeof(s_ram));
   s_wii                        = (seed & 1) != 0;
   s_fast                       = (seed & 7) == 6;
   s_timers.cpu_core_clock      = s_wii ? 729000000 : 486000000;
   s_ai.control                 = AI_CR_PSTAT | AI_CR_AISFR;
   s_ai.ais_sample_rate_divisor = 1124 * 2;
   s_last_read                  = 0;
   exi_ipl_rtc_flags            = 0;
   strcpy(s_game.id, "GAMEID");
   start();
   insert(new_disc());
   dvdi_reset_drive(&s_dvdi, true);
   dvdi_set_drive_state(&s_dvdi, DVD_DRIVE_READY_NO_READS_MADE);
   for (i = 0; i < 120; i++)
   {
      u32 reg;
      if ((int)i == replace_at)
         replace();
      act();
      for (reg = 0; reg < 0x28; reg += 4)
         note(read_register(reg));
      switch (below(4))
      {
      case 0:
         run_for(below(20000000));
         break;
      case 1:
         run_for((u64)below(400) * 1000000);
         break;
      default:
         run_for(below(2000000));
         break;
      }
   }
   run_for((u64)30 * s_timers.cpu_core_clock);
   note(exi_ipl_rtc_flags);
   note_bytes(s_ram, sizeof(s_ram));
   stop();
   return s_digest;
}

/* A state cut anywhere: what is after that is not there to be read */
static void cut_states(u32 seed)
{
   size_t size;
   u32 i;
   s_seed = seed * 2654435761u | 1;
   s_wii  = true;
   start();
   insert(new_disc());
   dvdi_set_drive_state(&s_dvdi, DVD_DRIVE_READY);
   for (i = 0; i < 4; i++)
      dvdi_perform_decrypting_read(
            &s_dvdi, below(0x100000), 0x20000, 0x1000, 0x8000000, DVD_REPLY_IOS);
   size = save(0);
   for (i = 0; i < 200; i++)
   {
      /* at the size of a buffer, sanitizers see what is past it */
      const size_t cut = i < 100 ? i * 4 : below((u32)size);
      u8 *const copy   = (u8*)malloc(cut + 1);
      u8 *at           = copy;
      pointer_wrap_t p;
      if (!copy)
         exit(2);
      memcpy(copy, s_state[0], cut);
      pointer_wrap_init(&p, &at, cut, POINTER_WRAP_READ);
      dvdi_do_state(&s_dvdi, &p);
      if (pointer_wrap_is_read(&p))
      {
         printf("a state cut short is loaded as if it were whole\n");
         s_failures++;
      }
      free(copy);
      if (!s_dvdt.disc)
         dvdi_set_disc(&s_dvdi, new_disc(), NULL);
   }
   stop();
}

/* A state with a disc, loaded where there is none: its streamed sound goes on asking for more */
static void no_disc(void)
{
   size_t size;
   s_seed       = 77;
   s_wii        = false;
   s_ai.control = AI_CR_PSTAT | AI_CR_AISFR;
   start();
   insert(new_disc());
   dvdi_set_drive_state(&s_dvdi, DVD_DRIVE_READY);
   dvdi_audio_buffer_config(&s_dvdi, true, 10);
   write_register(0x08, 0xE1000000);
   write_register(0x0C, 0x1000);
   write_register(0x10, 0x100000);
   write_register(0x1C, 1);
   run_for(20000000);
   size = save(0);
   stop();
   start();
   load(size);
   run_for(20000000);
   stop();
}

/* A track that is to be the last, which the stream stops after */
static void track_end(void)
{
   u32 playing[2];
   u32 i;
   s_seed       = 78;
   s_wii        = false;
   s_ai.control = AI_CR_PSTAT | AI_CR_AISFR;
   start();
   insert(new_disc());
   dvdi_set_drive_state(&s_dvdi, DVD_DRIVE_READY);
   dvdi_audio_buffer_config(&s_dvdi, true, 10);
   for (i = 0; i < 2; i++)
   {
      write_register(0x08, 0xE1000000);
      write_register(0x0C, i ? 0 : 0x1000);
      write_register(0x10, i ? 0 : 0x2000);
      write_register(0x1C, 1);
      run_for(1000000);
   }
   for (i = 0; i < 2; i++)
   {
      write_register(0x08, 0xE2000000);
      write_register(0x1C, 1);
      playing[i] = read_register(0x20);
      run_for(486000000);
   }
   if (playing[0] != 1 || playing[1] != 0)
   {
      printf("a stream does not stop with its track\n");
      s_failures++;
   }
   stop();
}

static const u32 s_digests[] = {
      0x110c9043, 0x07ff6d7b, 0xde6cfbaf, 0x40925404, 0x025a3802, 0x4d0c4476,
      0x8fabe960, 0x2d51dc37, 0x139ec38f, 0x2dd96f27, 0x5231c731, 0xbe80138b,
      0x503fc574, 0x544f82d1, 0xfd781a28, 0x2f0f29a6, 0x25171e0e, 0x18fdbc7b,
      0x791da8c0, 0x72bdd156, 0xd4e02808, 0x39b98bef, 0x7274b9ea, 0x8d9b6fa3,
      0x8a89611c, 0x9ecf96ea, 0xb9cfa93d, 0xc9d43bee, 0x4329a89b, 0x8e9ddacb,
      0xdb1f4037, 0xc2fead63, 0x636cf086, 0x366c6114, 0x6cf057a7, 0x0e64eed9,
      0x7b6ef984, 0x87a55038, 0x199e134f, 0x43fe7608, 0x55f74013, 0x5a59a72c,
      0x54bdecdd, 0x4a7b8f14, 0x9af86866, 0xde5a8d8e, 0x054ac205, 0x31a2c064,
      0x423c0526, 0xfdac2c21, 0xe4cf05bd, 0x4b76d010, 0x6c2a0ef0, 0xd4412ea5,
      0x6b3f44bc, 0x8b391e70, 0xc7c94d9f, 0xea07c1b8, 0xe3410ca3, 0x7096116a};

int main(int argc, char **argv)
{
   const u32 rounds = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200;
   const u32 seed   = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 1;
   u32 i;

   s_seed = 1;
   for (i = 0; i < sizeof(s_image); i++)
      s_image[i] = i < IMAGE_SIZE ? (u8)any() : s_image[i - IMAGE_SIZE];
   if (!(s_mmio = mmio_mapping_new()))
      return 2;

   if (argc > 3)
   {
      for (i = 0; i < rounds; i++)
         printf("%s0x%08x,", i % 6 ? " " : "\n      ", (unsigned)run(i, -1));
      printf("\n");
      return 0;
   }
   for (i = 0; i < COUNT(s_digests); i++)
   {
      if (run(i, -1) == s_digests[i])
         continue;
      printf("program %u does not do what it did\n", (unsigned)i);
      s_failures++;
   }
   for (i = 0; i < rounds; i++)
   {
      const u32 which = seed * 7919 + i;
      if (run(which, -1) != run(which, 1 + (int)(i % 110)))
      {
         printf("program %u does not go on the same with its state\n", (unsigned)which);
         s_failures++;
      }
   }
   cut_states(seed);
   no_disc();
   track_end();
   mmio_mapping_free(s_mmio);

   if (s_failures)
   {
      printf("FAIL: %d\n", s_failures);
      return 1;
   }
   printf("PASS: %u programs\n", (unsigned)rounds);
   return 0;
}
