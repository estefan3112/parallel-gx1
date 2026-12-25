/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The real Wii Remotes (Core/HW/WiimoteReal) with a host whose HID devices are made up here: what
 * goes to and comes from a remote, the slots and the pool, and remotes that do not answer or do
 * not open. The core around them is made up too: this thread is the frontend's and the CPU's.
 *
 *    realwm [seed]        checks, and exits 1 with a FAIL line for each that does not hold
 *    realwm [seed] log    says what went through a remote, for comparing two versions */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <boolean.h>
#include <hidapi.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>

#include "Common/Config/Config.h"
#include "Common/FrameClock.h"
#include "Common/StringUtil.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/SystemC.h"

#define DEVICES 3
#define QUEUED  64
#define LOGGED  4096

/* The devices */

typedef struct device
{
   wchar_t *name;
   bool present;
   bool silent;       /* never answers */
   bool is_board;     /* by its extension */
   int opens_allowed; /* -1 for any number */
   int opens, closes, queued, written, is_open;
   uint8_t queue[QUEUED][23]; /* what it sends, each with its size first */
   uint8_t log[LOGGED][24];   /* what it was sent, the same */
} device_t;

struct hid_device_
{
   device_t *device;
};

static slock_t *s_lock;
static device_t s_devices[DEVICES];
static struct hid_device_ s_handles[DEVICES];
static retro_atomic_int_t s_inits;
static int s_failures;

static void check(const char *what, bool ok)
{
   if (ok)
      return;
   printf("FAIL %s\n", what);
   s_failures++;
}

static void send_to_core(device_t *device, const uint8_t *data, int size)
{
   if (device->queued == QUEUED)
      return;
   device->queue[device->queued][0] = (uint8_t)size;
   memcpy(device->queue[device->queued++] + 1, data, (size_t)size);
}

int hid_init(void)
{
   retro_atomic_fetch_add_int(&s_inits, 1);
   return 0;
}

int hid_exit(void)
{
   retro_atomic_fetch_add_int(&s_inits, -1);
   return 0;
}

struct hid_device_info *hid_enumerate(unsigned short vid, unsigned short pid)
{
   static char paths[DEVICES][8];
   struct hid_device_info *first = NULL;
   int i;
   (void)vid;
   (void)pid;
   slock_lock(s_lock);
   for (i = DEVICES - 1; i >= 0; i--)
   {
      struct hid_device_info *info;
      if (!s_devices[i].present)
         continue;
      info = (struct hid_device_info*)calloc(1, sizeof(*info));
      sprintf(paths[i], "dev%d", i);
      info->path           = paths[i];
      info->vendor_id      = 0x057e;
      info->product_id     = 0x0306;
      info->product_string = s_devices[i].name;
      info->next           = first;
      first                = info;
   }
   slock_unlock(s_lock);
   return first;
}

void hid_free_enumeration(struct hid_device_info *devices)
{
   while (devices)
   {
      struct hid_device_info *const next = devices->next;
      free(devices);
      devices = next;
   }
}

hid_device *hid_open_path(const char *path)
{
   const int index        = path[3] - '0';
   device_t *const device = &s_devices[index];
   hid_device *handle     = NULL;
   slock_lock(s_lock);
   if (device->present && device->opens_allowed)
   {
      if (device->opens_allowed > 0)
         device->opens_allowed--;
      device->opens++;
      device->is_open++;
      s_handles[index].device = device;
      handle                  = &s_handles[index];
   }
   slock_unlock(s_lock);
   return handle;
}

void hid_close(hid_device *handle)
{
   if (!handle)
      return;
   slock_lock(s_lock);
   handle->device->closes++;
   handle->device->is_open--;
   slock_unlock(s_lock);
}

int hid_write(hid_device *handle, const unsigned char *data, size_t size)
{
   device_t *const device = handle->device;
   int written            = -1;
   slock_lock(s_lock);
   if (size && device->present)
   {
      written = (int)size;
      if (device->written < LOGGED)
      {
         device->log[device->written][0] = (uint8_t)size;
         memcpy(device->log[device->written++] + 1, data, size);
      }
      if (!device->silent && data[0] == 0x15)
      {
         uint8_t status[7] = { 0x20, 0, 0, 0, 0, 0, 0x80 };
         status[3]         = device->is_board ? 0x02 : 0x00;
         send_to_core(device, status, sizeof(status));
      }
      else if (!device->silent && data[0] == 0x17 && data[4] == 0xfe)
      {
         uint8_t reply[22] = { 0x21, 0, 0, 0x10, 0x00, 0xfe, 0x04, 0x02 };
         send_to_core(device, reply, sizeof(reply));
      }
   }
   slock_unlock(s_lock);
   return written;
}

int hid_read_timeout(hid_device *handle, unsigned char *data, size_t size, int milliseconds)
{
   device_t *const device = handle->device;
   int read               = 0;
   (void)size;
   (void)milliseconds;
   slock_lock(s_lock);
   if (!device->present)
      read = -1;
   else if (device->queued)
   {
      read = device->queue[0][0];
      memcpy(data, device->queue[0] + 1, (size_t)read);
      memmove(device->queue[0], device->queue[1],
            (size_t)--device->queued * sizeof(device->queue[0]));
   }
   slock_unlock(s_lock);
   if (!read)
      retro_sleep(1);
   return read;
}

/* The core's settings */

retro_atomic_64_t common_config_version = { 1 };
config_int_t WIIMOTE_SOURCES[WIIMOTE_SOURCE_COUNT];
config_int_t MAIN_BB_DUMP_PORT;
config_bool_t MAIN_BLUETOOTH_PASSTHROUGH_ENABLED;
config_bool_t MAIN_REAL_WII_REMOTE_REPEAT_REPORTS;
config_bool_t MAIN_WIIMOTE_CONTINUOUS_SCANNING;
config_bool_t MAIN_WIIMOTE_ENABLE_SPEAKER;

static retro_atomic_int_t s_sources[WIIMOTE_SOURCE_COUNT];
static retro_atomic_int_t s_repeat;
static retro_atomic_int_t s_speaker;
static struct
{
   void (*func)(void *user);
   void *user;
} s_callbacks[64];

bool config_reread_bool(config_bool_t *setting)
{
   if (setting == &MAIN_REAL_WII_REMOTE_REPEAT_REPORTS)
      return retro_atomic_load_acquire_int(&s_repeat) != 0;
   if (setting == &MAIN_WIIMOTE_ENABLE_SPEAKER)
      return retro_atomic_load_acquire_int(&s_speaker) != 0;
   return false;
}

int32_t config_reread_int(config_int_t *setting)
{
   if (setting >= WIIMOTE_SOURCES && setting < WIIMOTE_SOURCES + WIIMOTE_SOURCE_COUNT)
      return retro_atomic_load_acquire_int(&s_sources[setting - WIIMOTE_SOURCES]);
   return -1;
}

size_t common_config_add_callback(void (*func)(void *user), void *user)
{
   size_t i = 0;
   slock_lock(s_lock);
   while (s_callbacks[i].func)
      i++;
   s_callbacks[i].func = func;
   s_callbacks[i].user = user;
   slock_unlock(s_lock);
   return i;
}

void common_config_remove_callback(size_t id)
{
   slock_lock(s_lock);
   s_callbacks[id].func = NULL;
   slock_unlock(s_lock);
}

static void settings_changed(void)
{
   size_t i;
   slock_lock(s_lock);
   for (i = 0; i < sizeof(s_callbacks) / sizeof(s_callbacks[0]); i++)
   {
      if (s_callbacks[i].func)
         s_callbacks[i].func(s_callbacks[i].user);
   }
   slock_unlock(s_lock);
}

/* The rest of the core */

struct wiimote_device
{
   int reports;
};

typedef struct job
{
   void (*run)(void *context);
   void *context;
   retro_atomic_int_t done;
} job_t;

static bool s_logs;
static bool s_cpu_runs; /* with s_lock */
static job_t *s_job;
static uint8_t s_last_report[24];
static struct wiimote_device s_target;

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

common_log_text_t common_wchar_to_utf8_text(const wchar_t *text)
{
   common_log_text_t result;
   size_t i;
   for (i = 0; text[i] && i + 1 < sizeof(result.str); i++)
      result.str[i] = (char)text[i];
   result.str[i] = '\0';
   return result;
}

int net_udp_open(uint16_t port)
{
   (void)port;
   return -1;
}

int net_udp_sendto(int fd, const void *data, size_t len, uint32_t addr, uint16_t port)
{
   (void)fd;
   (void)data;
   (void)len;
   (void)addr;
   (void)port;
   return -1;
}

void net_close(int fd)
{
   (void)fd;
}

uint32_t net_loopback_ipv4(void)
{
   return 0;
}

core_system_t *core_system_instance(void)
{
   return NULL;
}

bool core_system_is_wii(void)
{
   return true;
}

bool core_is_uninitialized(core_system_t *system)
{
   (void)system;
   return false;
}

/* From the manager, which waits; or here, once the CPU does not run */
void core_run_on_cpu_thread(core_system_t *system, void (*run)(void *context), void *context)
{
   job_t job;
   (void)system;
   job.run     = run;
   job.context = context;
   retro_atomic_int_init(&job.done, 0);
   slock_lock(s_lock);
   if (!s_cpu_runs)
   {
      slock_unlock(s_lock);
      run(context);
      return;
   }
   s_job = &job;
   slock_unlock(s_lock);
   while (!retro_atomic_load_acquire_int(&job.done))
      retro_sleep(1);
}

static void run_jobs(void)
{
   void (*run)(void *context) = NULL;
   void *context              = NULL;
   retro_atomic_int_t *done   = NULL;
   slock_lock(s_lock);
   if (s_job)
   {
      run     = s_job->run;
      context = s_job->context;
      done    = &s_job->done;
      s_job   = NULL;
   }
   slock_unlock(s_lock);
   if (!run)
      return;
   run(context);
   retro_atomic_store_release_int(done, 1);
}

void ciface_platform_populate_devices(void (*populate)(void))
{
   populate();
}

void wiimote_update_source(unsigned index)
{
   hid_source_t *const source = wiimote_real_hid_source(index);
   if (source)
      source->target = &s_target;
}

void wiimote_device_report(struct wiimote_device *device, uint8_t header, const uint8_t *data,
      uint32_t size)
{
   uint32_t i;
   device->reports++;
   s_last_report[0] = (uint8_t)size;
   memcpy(s_last_report + 1, data, size);
   if (!s_logs)
      return;
   printf("in %02x", header);
   for (i = 0; i < size; i++)
      printf(" %02x", data[i]);
   printf("\n");
}

#ifdef _WIN32
/* The remotes over Windows' own calls: none here */
void wiimote_win_start(void)
{
}

void wiimote_win_stop(void)
{
}

void wiimote_win_find(bool inquire)
{
   (void)inquire;
}
#endif

/* The tests */

static void frame(void)
{
   run_jobs();
   frame_clock_advance(16667);
   retro_sleep(1);
   run_jobs();
}

/* Runs frames until the slot has a remote, or has none; whether that came */
static bool wait_for_slot(unsigned index, bool filled)
{
   int i;
   for (i = 0; i < 1500; i++)
   {
      if ((wiimote_real_hid_source(index) != NULL) == filled)
         return true;
      frame();
   }
   return false;
}

static int device_value(const int *value)
{
   int result;
   slock_lock(s_lock);
   result = *value;
   slock_unlock(s_lock);
   return result;
}

static void set_source(unsigned index, int source)
{
   retro_atomic_store_release_int(&s_sources[index], source);
   wiimote_real_source_changed(index);
}

static void plug(int index, const wchar_t *name, bool silent, bool is_board, int opens_allowed)
{
   device_t *const device = &s_devices[index];
   slock_lock(s_lock);
   memset(device, 0, sizeof(*device));
   device->name          = (wchar_t*)name;
   device->silent        = silent;
   device->is_board      = is_board;
   device->opens_allowed = opens_allowed;
   device->present       = true;
   slock_unlock(s_lock);
}

static void start(void)
{
   s_cpu_runs = true;
   wiimote_real_init();
}

/* As the core goes: no more frames, and the CPU thread gone */
static void stop(const char *what)
{
   int i;
   slock_lock(s_lock);
   s_cpu_runs = false;
   slock_unlock(s_lock);
   run_jobs();
   wiimote_real_shutdown();
   for (i = 0; i < DEVICES; i++)
   {
      if (s_devices[i].is_open)
      {
         printf("FAIL %s: device %d left open\n", what, i);
         s_failures++;
      }
      s_devices[i].present = false;
   }
   check("the host's library is shut down", retro_atomic_load_acquire_int(&s_inits) == 0);
   memset(s_sources, 0, sizeof(s_sources));
}

/* Until what was queued on either side is through */
static void settle(device_t *device, int written)
{
   int i;
   for (i = 0; i < 2000 && (device_value(&device->queued) || device_value(&device->written)
            < written); i++)
      retro_sleep(1);
   /* the report read last is in the ring */
   retro_sleep(4);
}

/* Frames until the last of what a remote in a slot is greeted with, some 200 ms later */
static void wait_for_greeting(device_t *device)
{
   int i;
   for (i = 0; i < 40; i++)
      frame();
   settle(device, 0);
}

static void print_written(device_t *device, int from)
{
   int i, j;
   slock_lock(s_lock);
   for (i = from; s_logs && i < device->written; i++)
   {
      printf("out");
      for (j = 0; j < device->log[i][0]; j++)
         printf(" %02x", device->log[i][1 + j]);
      printf("\n");
   }
   slock_unlock(s_lock);
}

static unsigned s_random;

static unsigned next_random(void)
{
   s_random = s_random * 1103515245 + 12345;
   return (s_random >> 16) & 0x7fff;
}

/* A remote in a slot, reports at random both ways. The last output of each round is one that is
 * always sent, which says that all are through. */
static void test_reports(unsigned seed)
{
   static const uint8_t inputs[] = { 0x20, 0x21, 0x22, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36,
      0x37, 0x3d, 0x3e, 0x3f };
   device_t *const device = &s_devices[0];
   hid_source_t *source;
   int round;

   s_random = seed;
   plug(0, L"Nintendo RVL-CNT-01", false, false, -1);
   retro_atomic_store_release_int(&s_sources[0], WIIMOTE_SOURCE_REAL);
   start();
   check("a remote comes to its slot", wait_for_slot(0, true));
   source = wiimote_real_hid_source(0);
   if (source)
   {
      wait_for_greeting(device);
      source->ops->set_index(source, 0);
      source->ops->linked(source);
      for (round = 0; round < 200; round++)
      {
         const int from  = device_value(&device->written);
         const int sends = (int)(next_random() % 4);
         uint8_t data[22];
         int i, j;

         if (next_random() % 16 == 0)
         {
            retro_atomic_store_release_int(&s_speaker, (int)(next_random() & 1));
            retro_atomic_store_release_int(&s_repeat, (int)(next_random() & 1));
            settings_changed();
         }
         for (i = 0; i < sends; i++)
         {
            const int size = 1 + (int)(next_random() % 22);
            for (j = 0; j < size; j++)
               data[j] = (uint8_t)next_random();
            data[0] = (uint8_t)(0x10 + next_random() % 11);
            if (data[0] == 0x15 || data[0] == 0x17)
               data[0] = 0x18; /* no answers */
            source->ops->output(source, data, (uint32_t)size);
         }
         data[0] = 0x13;
         data[1] = (uint8_t)round;
         source->ops->output(source, data, 2);
         for (i = 0; i < 2000; i++)
         {
            bool through;
            slock_lock(s_lock);
            through = device->written > from && device->log[device->written - 1][1] == 0x13
               && device->log[device->written - 1][2] == (uint8_t)round;
            slock_unlock(s_lock);
            if (through)
               break;
            retro_sleep(1);
         }
         check("what is sent comes to the remote", i < 2000);
         if (round)
            print_written(device, from);

         slock_lock(s_lock);
         for (i = (int)(next_random() % 5); i; i--)
         {
            for (j = 0; j < 22; j++)
               data[j] = (uint8_t)next_random();
            data[0] = inputs[next_random() % sizeof(inputs)];
            send_to_core(device, data, 22);
         }
         slock_unlock(s_lock);
         settle(device, 0);
         for (i = 0; i < 3; i++)
         {
            source->ops->prepare(source, true);
            source->ops->update(source);
            if (s_logs)
               printf("held %d\n", source->ops->is_button_held(source));
         }
      }
      source->ops->unlinked(source);
   }
   retro_atomic_store_release_int(&s_repeat, 0);
   retro_atomic_store_release_int(&s_speaker, 0);
   stop("reports");
}

/* What is sent and dropped, with known reports */
static void test_known(void)
{
   static const uint8_t leds_off[]  = { 0x11, 0x00 };
   static const uint8_t rumble[]    = { 0x10, 0x01 };
   static const uint8_t speaker[21] = { 0x18, 0xa1, 1, 2, 3 };
   static const uint8_t held[]      = { 0x30, 0x00, 0x08 };
   static const uint8_t ack[]       = { 0x22, 0, 0, 0x11, 0 };
   static const uint8_t loose[]     = { 0x30, 0x00, 0x60 };
   device_t *const device           = &s_devices[0];
   hid_source_t *source;
   int from;

   plug(0, L"Nintendo RVL-CNT-01", false, false, -1);
   retro_atomic_store_release_int(&s_sources[1], WIIMOTE_SOURCE_REAL);
   start();
   check("a remote comes to the slot that wants one", wait_for_slot(1, true));
   check("and to no other", !wiimote_real_hid_source(0));
   source = wiimote_real_hid_source(1);
   if (source)
   {
      wait_for_greeting(device);
      source->ops->linked(source);
      retro_sleep(20);
      from = device_value(&device->written);
      source->ops->output(source, leds_off, 2);
      source->ops->output(source, rumble, 2);
      source->ops->output(source, rumble, 2);
      source->ops->output(source, speaker, 21);
      source->ops->output(source, leds_off, 0);
      source->ops->output(source, leds_off, 2);
      settle(device, from + 3);
      retro_sleep(20);
      slock_lock(s_lock);
      check("reports that change nothing are not sent", device->written == from + 3);
      check("no lights are all lights", device->log[from][1] == 0x11
            && device->log[from][2] == 0xf0);
      check("the rumble is sent once", device->log[from + 1][1] == 0x10
            && device->log[from + 1][2] == 0x01);
      send_to_core(device, loose, 3);
      send_to_core(device, held, 3);
      slock_unlock(s_lock);
      settle(device, 0);
      s_target.reports = 0;
      source->ops->update(source);
      check("the latest data report comes", s_target.reports == 1 && s_last_report[0] == 3
            && s_last_report[3] == 0x08);
      check("a button is held", source->ops->is_button_held(source));
      source->ops->update(source);
      check("and comes once", s_target.reports == 1);

      slock_lock(s_lock);
      send_to_core(device, held, 3);
      send_to_core(device, ack, 5);
      send_to_core(device, loose, 3);
      slock_unlock(s_lock);
      settle(device, 0);
      source->ops->update(source);
      check("another report is not passed over", s_target.reports == 2 && s_last_report[1] == 0x22);
      source->ops->update(source);
      check("and what follows comes next", s_target.reports == 3 && s_last_report[1] == 0x30);
      check("the accelerometer's bits are no button", !source->ops->is_button_held(source));

      /* A game ends: nothing comes any more, until the next */
      wiimote_real_stop();
      for (from = 0; from < 20; from++)
         frame();
      slock_lock(s_lock);
      send_to_core(device, held, 3);
      slock_unlock(s_lock);
      settle(device, 0);
      s_target.reports = 0;
      source->ops->update(source);
      check("no report comes after a game's end", s_target.reports == 0);

      /* Out of the slot, into the pool, and back */
      set_source(1, WIIMOTE_SOURCE_EMULATED);
      check("a slot is emptied", wait_for_slot(1, false));
      set_source(2, WIIMOTE_SOURCE_REAL);
      check("the pool's remote comes to another", wait_for_slot(2, true));
      /* and it goes */
      slock_lock(s_lock);
      device->present = false;
      slock_unlock(s_lock);
      check("a remote that is gone leaves its slot", wait_for_slot(2, false));
      check("and is closed", device_value(&device->is_open) == 0);
      plug(0, L"Nintendo RVL-CNT-01-TR", false, false, -1);
      check("and comes back", wait_for_slot(2, true));
      set_source(2, WIIMOTE_SOURCE_NONE);
      check("a slot is emptied again", wait_for_slot(2, false));
      for (from = 0; from < 400; from++)
         frame();
      check("the pool lets a remote go", device_value(&device->is_open) == 0);
   }
   stop("known reports");
}

static void test_boards(void)
{
   plug(0, L"Nintendo RVL-WBC-01", false, true, -1);
   retro_atomic_store_release_int(&s_sources[WIIMOTE_BALANCE_BOARD], WIIMOTE_SOURCE_REAL);
   retro_atomic_store_release_int(&s_sources[0], WIIMOTE_SOURCE_REAL);
   start();
   check("a Balance Board comes by its name", wait_for_slot(WIIMOTE_BALANCE_BOARD, true));
   check("and to no remote's slot", !wiimote_real_hid_source(0));
   stop("a Balance Board");

   /* Its name says it is a remote, or it has none */
   plug(0, NULL, false, true, -1);
   retro_atomic_store_release_int(&s_sources[WIIMOTE_BALANCE_BOARD], WIIMOTE_SOURCE_REAL);
   start();
   check("a Balance Board comes by what it answers",
         wait_for_slot(WIIMOTE_BALANCE_BOARD, true));
   stop("a Balance Board without a name");
}

/* Hosts and remotes that do not do what they should; each of them could keep the core from going */
static void test_trouble(void)
{
   int i;

   plug(0, L"Nintendo RVL-CNT-01", true, false, -1);
   retro_atomic_store_release_int(&s_sources[0], WIIMOTE_SOURCE_REAL);
   start();
   check("a remote that does not answer is a remote", wait_for_slot(0, true));
   stop("a silent remote");

   /* It opens once, to be looked at, and then not: the core goes while it is tried again */
   plug(0, L"Nintendo RVL-WBC-01", false, true, 1);
   retro_atomic_store_release_int(&s_sources[WIIMOTE_BALANCE_BOARD], WIIMOTE_SOURCE_REAL);
   start();
   for (i = 0; i < 200 && !device_value(&s_devices[0].opens); i++)
      frame();
   retro_sleep(50);
   stop("a remote that does not open");

   /* The core goes at any time while remotes are found */
   for (i = 0; i < 40; i++)
   {
      int frames;
      plug(0, L"Nintendo RVL-CNT-01", (i & 1) != 0, false, -1);
      plug(1, L"Nintendo RVL-CNT-01", false, (i & 2) != 0, -1);
      plug(2, L"Nintendo RVL-WBC-01", false, true, i % 3);
      retro_atomic_store_release_int(&s_sources[0], WIIMOTE_SOURCE_REAL);
      retro_atomic_store_release_int(&s_sources[3], WIIMOTE_SOURCE_REAL);
      retro_atomic_store_release_int(&s_sources[WIIMOTE_BALANCE_BOARD], WIIMOTE_SOURCE_REAL);
      start();
      for (frames = i; frames; frames--)
         frame();
      if (i % 5 == 0)
         wiimote_real_stop();
      stop("remotes just found");
   }
}

int main(int argc, char **argv)
{
   const unsigned seed = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 1;

   setvbuf(stdout, NULL, _IOLBF, 0);
   s_logs = argc > 2;
   s_lock = slock_new();
   test_reports(seed);
   if (!s_logs)
   {
      test_known();
      test_boards();
      test_trouble();
   }
   slock_free(s_lock);
   return s_failures ? 1 : 0;
}
