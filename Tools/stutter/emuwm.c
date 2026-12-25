/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The emulated Wii Remote (Core/HW/WiimoteEmu) on its own, sent reports as a title does: what it
 * answers of its EEPROM, its bus, its camera, its speaker and what is attached to it, and that it
 * goes on from a savestate as it did after it was made.
 *
 *    emuwm [seed]        checks, and exits 1 with a FAIL line for each that does not hold
 *    emuwm [seed] log    says what it answered to random reports, for comparing two versions */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <streams/file_stream.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/PointerWrap.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#define STATE_SIZE 0x4000

struct wiimote_device
{
   int unused;
};

static struct wiimote_device s_device;
static uint8_t s_report[24]; /* the last one, with its size first */
static int s_reports;
static uint32_t s_hash; /* of all of them, and what was played */
static bool s_logs;
static int s_failures;
static uint8_t s_file[0x1700]; /* the EEPROM's */
static bool s_has_file;
static int s_played;

/* ---- The core around it */

retro_atomic_64_t common_config_version = { 1 };
config_bool_t MAIN_WIIMOTE_ENABLE_SPEAKER;
config_uint_t SYSCONF_SENSOR_BAR_POSITION;

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return true;
}

uint32_t config_reread_uint(config_uint_t *setting)
{
   (void)setting;
   return 0;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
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
   return true;
}

const char *common_file_user_path(unsigned int dir_index)
{
   (void)dir_index;
   return "user";
}

bool common_file_exists(const char *path)
{
   return s_has_file && !strcmp(path, "user/Wiimote1.bin");
}

bool rfile_read_first(const char *path, void *data, size_t len)
{
   (void)path;
   if (len > sizeof(s_file))
      return false;
   memcpy(data, s_file, len);
   return true;
}

bool filestream_write_file(const char *path, const void *data, int64_t size)
{
   s_has_file = !strcmp(path, "user/Wiimote1.bin") && size == (int64_t)sizeof(s_file);
   if (s_has_file)
      memcpy(s_file, data, sizeof(s_file));
   return s_has_file;
}

/* The config's files, of which there are none */

int64_t filestream_read_file(const char *path, void **data, int64_t *size)
{
   (void)path;
   (void)data;
   (void)size;
   return 0;
}

bool filestream_write_file_atomic(const char *path, const void *data, int64_t size)
{
   (void)path;
   (void)data;
   (void)size;
   return false;
}

bool filestream_matches_buf(const char *path, const void *data, size_t len)
{
   (void)path;
   (void)data;
   (void)len;
   return false;
}

uint32_t common_crc32_start(void)
{
   return 0;
}

uint32_t common_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
   size_t i;
   int bit;
   crc = ~crc;
   for (i = 0; i < len; i++)
   {
      crc ^= data[i];
      for (bit = 0; bit < 8; bit++)
         crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
   }
   return ~crc;
}

/* No device, so every control is at rest */

ciface_device_t *ciface_find_device(const ciface_device_qualifier_t *qualifier)
{
   (void)qualifier;
   return NULL;
}

bool ciface_has_connected_device(const ciface_device_qualifier_t *qualifier)
{
   (void)qualifier;
   return false;
}

bool ciface_get_default_device(ciface_device_qualifier_t *qualifier)
{
   (void)qualifier;
   return false;
}

static void hash(const void *data, size_t size)
{
   const uint8_t *const bytes = (const uint8_t*)data;
   size_t i;
   for (i = 0; i < size; i++)
      s_hash = (s_hash ^ bytes[i]) * 16777619u;
}

void field_audio_mix_frame(enum field_audio_mix mix, int16_t left, int16_t right)
{
   (void)mix;
   s_played++;
   hash(&left, sizeof(left));
   hash(&right, sizeof(right));
}

void field_audio_mix_set_gain_q8(enum field_audio_mix mix, unsigned left, unsigned right)
{
   (void)mix;
   hash(&left, sizeof(left));
   hash(&right, sizeof(right));
}

void field_audio_mix_set_rate(enum field_audio_mix mix, uint32_t divisor)
{
   (void)mix;
   hash(&divisor, sizeof(divisor));
}

uint8_t *wiimote_device_new_report(struct wiimote_device *device, uint8_t header, uint32_t size)
{
   (void)device;
   (void)header;
   s_report[0] = (uint8_t)size;
   /* what the title's memory had */
   memset(s_report + 1, 0xcc, sizeof(s_report) - 1);
   return s_report + 1;
}

void wiimote_device_send_report(struct wiimote_device *device)
{
   int i;
   (void)device;
   s_reports++;
   hash(s_report, 1u + s_report[0]);
   if (!s_logs)
      return;
   printf("in");
   for (i = 0; i < s_report[0]; i++)
      printf(" %02x", s_report[1 + i]);
   printf("\n");
}

void wiimote_device_report(struct wiimote_device *device, uint8_t header, const uint8_t *data,
      uint32_t size)
{
   memcpy(wiimote_device_new_report(device, header, size), data, size);
   wiimote_device_send_report(device);
}

/* ---- The tests */

static cemu_container_t *s_remote;
static hid_source_t *s_source;

static void check(const char *what, bool ok)
{
   if (ok)
      return;
   printf("FAIL %s\n", what);
   s_failures++;
}

static void output(const uint8_t *data, uint32_t size)
{
   uint32_t i;
   if (s_logs)
   {
      printf("out");
      for (i = 0; i < size; i++)
         printf(" %02x", data[i]);
      printf("\n");
   }
   s_source->ops->output(s_source, data, size);
}

static void update(void)
{
   s_source->ops->prepare(s_source, true);
   s_source->ops->update(s_source);
}

static void output2(uint8_t id, uint8_t first)
{
   uint8_t data[2];
   data[0] = id;
   data[1] = first;
   output(data, 2);
}

static void set_mode(uint8_t mode)
{
   uint8_t data[3];
   data[0] = 0x12;
   data[1] = 0x06;
   data[2] = mode;
   output(data, 3);
}

/* slave 0 for the EEPROM */
static void write_data(uint8_t slave, unsigned address, const void *bytes, unsigned size)
{
   uint8_t data[22];
   memset(data, 0, sizeof(data));
   data[0] = 0x16;
   data[1] = slave ? 0x04 : 0x00;
   data[2] = (uint8_t)(slave << 1);
   data[3] = (uint8_t)(address >> 8);
   data[4] = (uint8_t)address;
   data[5] = (uint8_t)size;
   memcpy(data + 6, bytes, size);
   output(data, sizeof(data));
}

static void read_data(uint8_t slave, unsigned address, unsigned size)
{
   uint8_t data[7];
   data[0] = 0x17;
   data[1] = slave ? 0x04 : 0x00;
   data[2] = (uint8_t)(slave << 1);
   data[3] = (uint8_t)(address >> 8);
   data[4] = (uint8_t)address;
   data[5] = (uint8_t)(size >> 8);
   data[6] = (uint8_t)size;
   output(data, sizeof(data));
}

/* Of the last report */

static bool is_ack(uint8_t id, uint8_t error)
{
   return s_report[0] == 5 && s_report[1] == 0x22 && s_report[4] == id && s_report[5] == error;
}

static bool is_reply(uint8_t error, unsigned size, unsigned address)
{
   return s_report[0] == 22 && s_report[1] == 0x21 && s_report[4] == ((size - 1) << 4 | error)
      && s_report[5] == (uint8_t)(address >> 8) && s_report[6] == (uint8_t)address;
}

static void make_remote(void)
{
   s_remote         = wiimote_emu_new(0);
   s_source         = wiimote_emu_hid_source(s_remote);
   s_source->target = &s_device;
}

static void free_remote(void)
{
   s_remote->ops->destroy(s_remote);
}

/* The settings that are not the title's */
static void attach(wm_extension_number_t extension, bool motion_plus)
{
   cemu_group_t *const group = wiimote_emu_get_group(s_remote, WIIMOTE_EMU_GROUP_ATTACHMENTS);
   cemu_attachments_set_selected(group, extension);
   cemu_numeric_setting_set_value(group->numeric_settings[0], motion_plus);
}

static size_t save(uint8_t *data)
{
   uint8_t *end = data;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &end, STATE_SIZE, POINTER_WRAP_WRITE);
   wiimote_emu_do_state(s_remote, &p);
   return (size_t)(end - data);
}

static bool load(uint8_t *data, size_t size)
{
   uint8_t *end = data;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &end, size, POINTER_WRAP_READ);
   wiimote_emu_do_state(s_remote, &p);
   return pointer_wrap_is_read(&p) && end == data + size;
}

static void test_eeprom(void)
{
   static const uint8_t bytes[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
   unsigned sum = 0x55;
   int i;

   make_remote();
   s_source->ops->linked(s_source);
   read_data(0, 0x16, 10);
   check("the accelerometer's calibration is read", is_reply(0, 10, 0x16) && s_report[7] == 0x80
         && s_report[11] == 0x9a);
   for (i = 0; i < 9; i++)
      sum += s_report[7 + i];
   check("its checksum is right", s_report[16] == (uint8_t)sum);

   write_data(0, 0x100, bytes, 16);
   check("the EEPROM is written", is_ack(0x16, 0));
   read_data(0, 0x100, 20);
   check("16 bytes are read right away", is_reply(0, 16, 0x100)
         && !memcmp(s_report + 7, bytes, 16));
   read_data(0, 0, 1);
   check("a read during a read is told that it is busy", is_ack(0x17, 4));
   update();
   check("the others come with an update", is_reply(0, 4, 0x110) && !s_report[7]);
   read_data(0, 0x16f8, 9);
   check("a read past its end is an error", is_reply(8, 16, 0x16f8));
   write_data(0, 0x16f8, bytes, 9);
   check("and so is a write", is_ack(0x16, 8));
   i = s_reports;
   write_data(0, 0x100, bytes, 0);
   check("nothing is said to a write of nothing", s_reports == i);

   /* Kept in its file */
   s_source->ops->linked(s_source);
   check("the EEPROM goes to its file", s_has_file && s_file[0x100] == 1 && s_file[0x10f] == 16);
   memset(s_file, 0x33, 16);
   s_source->ops->linked(s_source);
   read_data(0, 0, 1);
   check("and comes from there", is_reply(0, 1, 0) && s_report[7] == 0x33);
   s_has_file = false;
   free_remote();
}

static void test_bus(void)
{
   static const uint8_t byte = 0x5a;

   make_remote();
   attach(WM_EXTENSION_NONE, false);
   s_source->ops->linked(s_source);
   read_data(0x50, 0, 1);
   check("the EEPROM is not read over the bus", is_reply(8, 16, 0));
   /* what was read last has nothing to do with it */
   write_data(0x51, 0x09, &byte, 1);
   check("another is written after that", is_ack(0x16, 0));
   read_data(0x51, 0x09, 1);
   check("and has what was written", is_reply(0, 1, 9) && s_report[7] == 0x5a);
   write_data(0x50, 0, &byte, 1);
   check("nor is the EEPROM written over the bus", is_ack(0x16, 8));
   write_data(0x52, 0xf0, &byte, 1);
   check("nobody answers where nothing is attached", is_ack(0x16, 7));
   write_data(0x58, 0x33, &byte, 1);
   check("nor does the camera while it is off", is_ack(0x16, 7));
   output2(0x13, 0x06);
   check("it is turned on", is_ack(0x13, 0));
   write_data(0x58, 0x33, &byte, 1);
   check("then the camera answers", is_ack(0x16, 0));
   free_remote();
}

static void test_reports(void)
{
   static const uint8_t tracking = 0x08;
   static const uint8_t mode     = 3;
   unsigned x[2];
   int i;

   make_remote();
   attach(WM_EXTENSION_NONE, false);
   s_source->ops->linked(s_source);
   update();
   check("buttons only at first", s_report[0] == 3 && s_report[1] == 0x30);
   check("and none is held", !s_report[2] && !s_report[3]);
   set_mode(0x38);
   check("a mode that is none is not taken", s_report[1] == 0x30);
   set_mode(0x33);
   check("a mode is", is_ack(0x12, 0));
   update();
   check("the camera's part is 0xff while it is off", s_report[0] == 18 && s_report[1] == 0x33
         && s_report[7] == 0xff && s_report[18] == 0xff);
   check("gravity is 1 g", s_report[4] == 0x80 && s_report[5] == 0x80 && s_report[6] == 0x9a);
   output2(0x13, 0x04);
   write_data(0x58, 0x30, &tracking, 1);
   write_data(0x58, 0x33, &mode, 1);
   update();
   for (i = 0; i < 2; i++)
      x[i] = s_report[7 + i * 3] | (s_report[9 + i * 3] & 0x30u) << 4;
   check("it sees both ends of the sensor bar", x[0] > x[1] && x[0] < 1024 && x[0] + x[1] > 1000
         && x[0] + x[1] < 1048);
   check("and nothing else", s_report[13] == 0xff && s_report[18] == 0xff);
   s_source->ops->prepare(s_source, false);
   s_source->ops->update(s_source);
   check("and not while that is off", s_report[7] == 0xff);
   set_mode(0x3e);
   update();
   check("one half", s_report[0] == 22 && s_report[1] == 0x3e);
   update();
   check("the other", s_report[1] == 0x3f);
   update();
   check("and the first again", s_report[1] == 0x3e);
   free_remote();
}

static void test_speaker(void)
{
   static const uint8_t settings[5] = { 0x00, 0xd0, 0x07, 0x40, 0x00 }; /* ADPCM, 2000, volume */
   uint8_t data[22];

   memset(data, 0x17, sizeof(data));
   data[0] = 0x18;
   data[1] = 20 << 3;
   make_remote();
   s_source->ops->linked(s_source);
   s_played = 0;
   output(data, sizeof(data));
   check("nothing is played without a rate", !s_played);
   write_data(0x51, 0x02, settings, 5);
   output(data, sizeof(data));
   check("two samples a byte are played", s_played == 40);
   output2(0x19, 0x04);
   output(data, sizeof(data));
   check("and none while it is muted", s_played == 40);
   free_remote();
}

static void test_extensions(void)
{
   static uint8_t state[STATE_SIZE];
   static uint8_t broken[STATE_SIZE];
   size_t size, at;
   int i;

   make_remote();
   attach(WM_EXTENSION_NUNCHUK, false);
   s_source->ops->linked(s_source);
   update();
   check("a status tells of the extension", s_report[0] == 7 && s_report[1] == 0x20
         && (s_report[4] & 2));
   i = s_reports;
   update();
   check("and there is no report until a mode is set", s_reports == i);
   set_mode(0x32);
   update();
   check("then its stick is there", s_report[0] == 11 && s_report[4] == 0x80
         && s_report[5] == 0x80);
   attach(WM_EXTENSION_CLASSIC, false);
   update();
   check("it is detached first", s_report[1] == 0x20 && !(s_report[4] & 2));
   update();
   check("and the other attached", s_report[1] == 0x20 && (s_report[4] & 2));
   read_data(0x52, 0xfa, 6);
   check("with its id", is_reply(0, 6, 0xfa) && s_report[11] == 1 && s_report[12] == 1);

   attach(WM_EXTENSION_CLASSIC, true);
   for (i = 0; i < 60; i++)
      update();
   read_data(0x53, 0xfa, 6);
   check("a MotionPlus comes in between", is_reply(0, 6, 0xfa) && s_report[9] == 0xa6);
   attach(WM_EXTENSION_CLASSIC, false);
   for (i = 0; i < 3; i++)
      update();
   read_data(0x53, 0xfa, 6);
   check("and goes", is_reply(7, 16, 0xfa));

   /* A state that has an extension there is none of. Its number is after the EEPROM, the read and
    * the registers. */
   size = save(state);
   memcpy(broken, state, size);
   at = 3 + 6 + 0x1700 + 6 + 8 + 256 + 256 + 1;
   check("the state has the extension's number", broken[at] == WM_EXTENSION_CLASSIC);
   broken[at] = 0xee;
   load(broken, size);
   update();
   check("a state is loaded", load(state, size));
   update();
   read_data(0x52, 0xfa, 6);
   check("and has the extension", is_reply(0, 6, 0xfa) && s_report[11] == 1);
   free_remote();
}

static unsigned s_random;

static unsigned next_random(unsigned range)
{
   s_random = s_random * 1103515245 + 12345;
   return (s_random >> 16 & 0x7fff) % range;
}

/* Whatever a title sends, and what is attached changing */
static void play(int rounds, bool swaps)
{
   static const uint8_t slaves[] = { 0x51, 0x52, 0x53, 0x58, 0x50, 0x01 };
   int i, j;

   for (i = 0; i < rounds; i++)
   {
      uint8_t data[22];
      const unsigned id = next_random(12);
      for (j = 0; j < 22; j++)
         data[j] = (uint8_t)next_random(256);
      data[0] = (uint8_t)(0x10 + id);
      if (id == 2)
         data[2] = (uint8_t)(0x30 + next_random(16));
      else if (id == 3)
         data[1] |= 4;
      else if (id == 6 || id == 7)
      {
         data[1] = next_random(3) ? 4 : 0;
         if (data[1])
            data[2] = (uint8_t)(slaves[next_random(sizeof(slaves))] << 1);
         else
            data[3] = (uint8_t)next_random(0x18);
         if (data[1] && next_random(2))
            data[4] = (uint8_t)(0xf0 + next_random(16));
         data[5] = (uint8_t)next_random(id == 6 ? 18 : 1);
         data[6] = id == 6 ? data[6] : (uint8_t)next_random(48);
      }
      output(data, next_random(16) ? 22 : 1 + next_random(22));
      if (swaps && !next_random(60))
         attach((wm_extension_number_t)next_random(WM_EXTENSION_MAX), next_random(2) != 0);
      update();
      if (!next_random(4))
         update();
   }
}

static void test_random(unsigned seed)
{
   static uint8_t state[STATE_SIZE];
   static uint8_t ends[2][STATE_SIZE];
   uint32_t hashes[2];
   size_t size, end_sizes[2];
   int i, j;

   s_random = seed;
   make_remote();
   s_source->ops->linked(s_source);
   for (i = 0; i < 40; i++)
   {
      unsigned at;
      play(100, true);
      size = save(state);
      at   = s_random;
      for (j = 0; j < 2; j++)
      {
         s_random = at;
         if (j)
            check("a state is read whole", load(state, size));
         s_hash = 2166136261u;
         play(20, false);
         hashes[j]    = s_hash;
         end_sizes[j] = save(ends[j]);
      }
      check("it goes on from a state as it did", hashes[0] == hashes[1]);
      check("and comes to the same", end_sizes[0] == end_sizes[1]
            && !memcmp(ends[0], ends[1], end_sizes[0]));
   }
   free_remote();
   s_has_file = false;
}

int main(int argc, char **argv)
{
   const unsigned seed = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 1;

   s_logs = argc > 2;
   if (!s_logs)
   {
      check("a slot without a remote has none", !wiimote_emu_hid_source(NULL));
      test_eeprom();
      test_bus();
      test_reports();
      test_speaker();
      test_extensions();
   }
   test_random(seed);
   return s_failures ? 1 : 0;
}
