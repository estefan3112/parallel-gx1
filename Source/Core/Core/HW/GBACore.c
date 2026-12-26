/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef HAS_LIBMGBA

#include "Core/HW/GBACore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>
#include <mgba/core/log.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gba/gba.h>

#include <compat/strl.h>
#include <file/archive_file.h>
#include <lrc_hash.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/GBAVFile.h"
#include "Core/HW/SystemTimers.h"
#include "VideoCommon/GBAScreens.h"

#define GBA_LOG(level) level, COMMON_LOG_CORE, __FILE__, __LINE__
#define GBA_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

#define AUDIO_BUFFER_SIZE 512
#define ARCHIVE_PATH_SIZE 4096
/* Where a Game Boy's picture starts in the GB Player's, of a GBA's size */
#define GB_VIDEO_OFFSET 1960

/* What the thread is to do */
enum
{
   GBA_EVENT_SYNC,
   GBA_EVENT_COMMAND,
   GBA_EVENT_DETACH_SCREEN /* let go of the screen's buffer, which the GPU lent */
};

typedef struct gba_event
{
   u64 run_until;
   int transfer_time; /* GBA_EVENT_COMMAND has this, and command and data */
   u16 keys;
   u8 type;
   u8 command;
   u8 data[GBA_CORE_JOYBUS_SIZE];
} gba_event_t;

/* mGBA's log has nowhere to go */
static void ignore_log(struct mLogger *logger, int category, enum mLogLevel level,
      const char *format, va_list args)
{
   (void)logger;
   (void)category;
   (void)level;
   (void)format;
   (void)args;
}

static struct mLogger s_logger = { ignore_log, NULL };

/* The ROM */

static bool is_compatible(struct VFile *file)
{
   return mCoreIsCompatible(file) != mPLATFORM_NONE;
}

/* From an archive, read straight into the memory file that the core maps */
static struct VFile *open_rom_archive(const char *path)
{
   struct VDir *const archive = VDirOpenArchive(path);
   struct VFile *file         = NULL;
   struct VFile *member;
   if (!archive)
      return NULL;
   member = VDirFindFirst(archive, is_compatible);
   if (member)
   {
      const size_t size = (size_t)member->size(member);
      file              = VFileMemChunk(NULL, size);
      if (file)
      {
         void *const data = file->map(file, size, MAP_WRITE);
         member->seek(member, 0, SEEK_SET);
         if (!data || member->read(member, data, size) != (ssize_t)size)
         {
            file->close(file);
            file = NULL;
         }
      }
      member->close(member);
   }
   archive->close(archive);
   return file;
}

/* The member of a zip at path, decoded straight into the memory file; NULL if it is no ROM */
static struct VFile *open_rom_zip_member(const char *path)
{
   struct VFile *file = NULL;
   u8 *data           = NULL;
   int64_t size       = 0;
   int64_t got        = 0;
   int64_t count;
   file_archive_entry_source_t *const source = file_archive_entry_source_open(path, &size);
   if (!source)
      return NULL;
   if (size > 0 && (file = VFileMemChunk(NULL, (size_t)size)))
      data = (u8*)file->map(file, (size_t)size, MAP_WRITE);
   if (data)
   {
      while (got < size
            && (count = file_archive_entry_source_read(source, data + got, size - got)) > 0)
         got += count;
   }
   file_archive_entry_source_close(source);
   if (file && (got != size || !is_compatible(file)))
   {
      file->close(file);
      file = NULL;
   }
   return file;
}

/* The first member of a zip that is a ROM */
static struct VFile *open_rom_zip(const char *path)
{
   struct VFile *file                       = NULL;
   struct file_archive_paths *const entries = file_archive_read_paths(path, NULL);
   char *const member                       = entries ? (char*)malloc(ARCHIVE_PATH_SIZE) : NULL;
   const char *name                         = entries ? entries->names : NULL;
   size_t i;
   for (i = 0; member && i < entries->size && !file; i++, name += strlen(name) + 1)
      if (snprintf(member, ARCHIVE_PATH_SIZE, "%s#%s", path, name) < ARCHIVE_PATH_SIZE)
         file = open_rom_zip_member(member);
   free(member);
   free(entries);
   return file;
}

static struct VFile *open_rom(const char *path)
{
   struct VFile *file = open_rom_archive(path);
   if (!file)
      file = open_rom_zip(path);
   if (!file)
      file = gba_vfile_open(path, 0);
   if (file && !is_compatible(file))
   {
      file->close(file);
      file = NULL;
   }
   if (file)
      file->seek(file, 0, SEEK_SET);
   return file;
}

static void hash_rom(struct VFile *rom, u8 *digest)
{
   const size_t size = (size_t)rom->size(rom);
   void *const data  = rom->map(rom, size, MAP_READ);
   if (!data)
      return;
   SHA1Digest((const uint8_t*)data, size, digest);
   rom->unmap(rom, data, size);
}

/* The ROM's name with .srm, as the frontend's mGBA core has it, on the heap: next to the ROM, or
 * with the saves */
static char *get_save_path(const char *rom_path)
{
   const char *directory = "";
   const char *name      = rom_path;
   const char *start     = rom_path;
   const char *extension;
   size_t size;
   char *path;

   for (; *name; name++)
      if (*name == '/' || *name == '\\')
         start = name + 1;
   extension = strrchr(start, '.');
   name      = start;
   if (config_get_bool(&MAIN_GBA_SAVES_IN_ROM_PATH))
      name = rom_path;
   else
      directory = common_file_user_path(D_GBASAVES_IDX);
   if (!extension)
      extension = start + strlen(start);

   size = strlen(directory) + (size_t)(extension - name) + sizeof(".srm");
   path = (char*)malloc(size);
   if (!path)
      abort();
   snprintf(path, size, "%s%.*s.srm", directory, (int)(extension - name), name);
   return path;
}

/* What mGBA calls, on the GBA's thread */

static bool sio_init(struct GBASIODriver *driver)
{
   (void)driver;
   return true;
}

static void sio_disable(struct GBASIODriver *driver)
{
   ((gba_sio_driver_t*)driver)->core->link_enabled = false;
}

static void sio_set_mode(struct GBASIODriver *driver, enum GBASIOMode mode)
{
   ((gba_sio_driver_t*)driver)->core->link_enabled = mode == GBA_SIO_JOYBUS;
}

static bool sio_handles_mode(struct GBASIODriver *driver, enum GBASIOMode mode)
{
   (void)driver;
   return mode == GBA_SIO_JOYBUS;
}

static int sio_connected_devices(struct GBASIODriver *driver)
{
   (void)driver;
   return 1;
}

static void set_video_buffer(gba_core_t *core)
{
   struct mCore *const mgba = core->core;
   unsigned width, height;
   size_t stride;
   u32 *lent;
   u32 pixels;

   if (core->number == GBPLAYER_GBA_INDEX)
   {
      /* The GB Player expects a GBA's picture even of a Game Boy. It is cleared first, for no
       * colors of the last game to stay around that one's. */
      core->video_pixels = GBA_VIDEO_HORIZONTAL_PIXELS * GBA_VIDEO_VERTICAL_PIXELS;
      memset(core->video, 0, core->video_pixels * sizeof(core->video[0]));
      mgba->setVideoBuffer(mgba, (mColor*)core->video
            + (mgba->platform(mgba) == mPLATFORM_GBA ? 0 : GB_VIDEO_OFFSET),
            GBA_VIDEO_HORIZONTAL_PIXELS);
      return;
   }

   lent = core->on_screen ? gba_screen_buffer((unsigned)core->number, &stride) : NULL;
   mgba->currentVideoSize(mgba, &width, &height);
   pixels = width * height;
   if (pixels > GBA_CORE_MAX_PIXELS)
      pixels = GBA_CORE_MAX_PIXELS;
   if (pixels > core->video_pixels)
      memset(core->video + core->video_pixels, 0,
            (pixels - core->video_pixels) * sizeof(core->video[0]));
   core->video_pixels = pixels;
   core->on_screen    = lent != NULL;
   if (lent)
      mgba->setVideoBuffer(mgba, (mColor*)lent, stride);
   else
      mgba->setVideoBuffer(mgba, (mColor*)core->video, width);
}

/* Back from the screen's buffer to its own */
static void leave_screen(gba_core_t *core)
{
   unsigned width, height;
   if (!core->on_screen)
      return;
   core->on_screen = false;
   core->core->currentVideoSize(core->core, &width, &height);
   core->core->setVideoBuffer(core->core, (mColor*)core->video, width);
}

/* The next frame goes into the buffer that the screen lends, or into its own */
static void video_frame_ended(void *context)
{
   gba_core_t *const core = (gba_core_t*)context;
   unsigned width, height;
   size_t stride;
   u32 *next;

   core->core->currentVideoSize(core->core, &width, &height);
   next = gba_screen_frame_end((unsigned)core->number, width, height, &stride);
   if (next)
   {
      core->core->setVideoBuffer(core->core, (mColor*)next, stride);
      core->on_screen = true;
   }
   else
      leave_screen(core);
}

static void keys_read(void *context)
{
   gba_core_t *const core = (gba_core_t*)context;
   core->core->setKeys(core->core, core->keys);
}

static void video_dimensions_changed(struct mAVStream *stream, unsigned width, unsigned height)
{
   (void)width;
   (void)height;
   set_video_buffer(((gba_av_stream_t*)stream)->core);
}

static void audio_rate_changed(struct mAVStream *stream, unsigned rate)
{
   field_audio_gba_set_rate_hz((unsigned)((gba_av_stream_t*)stream)->core->number, rate);
}

/* mGBA's samples are read straight into this GBA's ring, which the CPU thread mixes into the
 * console's output as the field ends. */
static void post_audio_buffer(struct mAVStream *stream, struct mAudioBuffer *buffer)
{
   const unsigned number = (unsigned)((gba_av_stream_t*)stream)->core->number;
   size_t room, count;
   do
   {
      int16_t *frames;
      room = field_audio_gba_write_begin(number, &frames);
      if (room == 0)
      {
         /* The console has not taken the last ones: these are let go. */
         mAudioBufferClear(buffer);
         return;
      }
      count = mAudioBufferRead(buffer, frames, room);
      field_audio_gba_write_end(number, count);
   } while (count == room);
}

static void run_ended(struct mTiming *timing, void *context, u32 cycles_late)
{
   (void)timing;
   (void)cycles_late;
   ((gba_core_t*)context)->waiting = false;
}

/* The thread */

static void run_until(gba_core_t *core, u64 ticks)
{
   struct mCore *const mgba = core->core;
   const u64 frequency      = st_ticks_per_second(core_system_timers(core->system));
   /* mGBA gives a wrong one for some Game Boys */
   const u32 core_frequency = mgba->platform(mgba) == mPLATFORM_GBA
      ? GBA_ARM7TDMI_FREQUENCY : CGB_SM83_FREQUENCY;
   s32 begin;
   u64 parts;

   if ((s64)(ticks - core->last_ticks) <= 0)
      return;

   mTimingSchedule(mgba->timing, &core->event,
         (s32)((ticks - core->last_ticks) * core_frequency / frequency));
   core->waiting = true;
   begin         = mTimingCurrentTime(mgba->timing);
   while (core->waiting)
      mgba->runLoop(mgba);

   parts                 = (u64)(mTimingCurrentTime(mgba->timing) - begin) * frequency
      + core->ticks_remainder;
   core->last_ticks     += parts / core_frequency;
   core->ticks_remainder = parts % core_frequency;
}

static void run_event(void *user, void *item)
{
   gba_core_t *const core         = (gba_core_t*)user;
   const gba_event_t *const event = (const gba_event_t*)item;

   if (event->type == GBA_EVENT_DETACH_SCREEN)
   {
      leave_screen(core);
      gba_screen_detached((unsigned)core->number);
      return;
   }

   core->keys = event->keys;
   run_until(core, event->run_until);
   if (event->type != GBA_EVENT_COMMAND)
      return;

   memcpy(core->joybus, event->data, sizeof(core->joybus));
   core->response_size = 0;
   if (core->link_enabled)
      core->response_size = (u8)GBASIOJOYSendCommand(&core->sio_driver.base,
            (enum GBASIOJOYCommand)event->command, core->joybus);
   retro_atomic_store_release_int(&core->command_pending, 0);
   retro_eventcount_notify(&core->command_done);

   run_until(core, core->last_ticks + (u64)event->transfer_time);
}

/* Any thread */
static void detach_screen(void *context)
{
   gba_core_t *const core = (gba_core_t*)context;
   work_queue_push(&core->queue, core->detach);
}

/* The CPU thread */

void gba_core_init(gba_core_t *core, core_system_t *system, int number)
{
   gba_event_t *detach;

   mLogSetDefaultLogger(&s_logger);
   core->system = system;
   core->number = number;
   work_queue_init(&core->queue, sizeof(gba_event_t));
   detach = (gba_event_t*)work_queue_keep_item(&core->queue);
   if (!detach)
      abort();
   memset(detach, 0, sizeof(*detach));
   detach->type = GBA_EVENT_DETACH_SCREEN;
   core->detach = detach;
   retro_atomic_int_init(&core->command_pending, 0);
   retro_eventcount_init(&core->command_done);
}

void gba_core_deinit(gba_core_t *core)
{
   gba_core_stop(core);
   work_queue_free(&core->queue);
   work_queue_drop_item(core->detach);
   retro_eventcount_free(&core->command_done);
   free(core->state);
}

static void load_bios(gba_core_t *core)
{
   const char *const path   = common_file_user_path(F_GBABIOS_IDX);
   struct VFile *const file = gba_vfile_open(path, 0);
   if (!file)
      common_log(GBA_LOG(COMMON_LOG_LERROR), "GBA%d failed to open the BIOS in %s",
            core->number + 1, path);
   else if (!core->core->loadBIOS(core->core, file, 0))
   {
      common_log(GBA_LOG(COMMON_LOG_LERROR), "GBA%d failed to load the BIOS in %s",
            core->number + 1, path);
      file->close(file);
   }
}

static bool load_save(gba_core_t *core, const char *rom_path)
{
   char *const path         = get_save_path(rom_path);
   struct VFile *const file = gba_vfile_open(path, 1);
   const bool loaded        = file && core->core->loadSave(core->core, file);
   if (!loaded)
   {
      common_msg_alert(GBA_ALERT, "Error: GBA%d failed to %s the save in %s", core->number + 1,
            file ? "load" : "open", path);
      if (file)
         file->close(file);
   }
   free(path);
   return loaded;
}

static void configure(struct mCore *mgba)
{
   mCoreInitConfig(mgba, "dolphin");
   mCoreConfigSetValue(&mgba->config, "idleOptimization", "detect");
   mCoreConfigSetIntValue(&mgba->config, "useBios", 0);
   mCoreConfigSetIntValue(&mgba->config, "skipBios", 0);

   /* If we eventually load GBC BIOS, then these should potentially all be "CGB". */
   mCoreConfigSetValue(&mgba->config, "gb.model", "DMG");
   mCoreConfigSetValue(&mgba->config, "sgb.model", "DMG");
   mCoreConfigSetValue(&mgba->config, "cgb.model", "CGB");
   mCoreConfigSetValue(&mgba->config, "cgb.hybridModel", "CGB");
   mCoreConfigSetValue(&mgba->config, "cgb.sgbModel", "CGB");
   mCoreConfigSetIntValue(&mgba->config, "gb.colors", GB_COLORS_CGB);
}

/* mGBA with the ROM at rom_path, none where that is empty */
static bool load_core(gba_core_t *core, const char *rom_path)
{
   struct VFile *rom = NULL;
   struct mCore *mgba;
   struct mGameInfo info;

   if (*rom_path)
   {
      rom = open_rom(rom_path);
      if (!rom)
      {
         common_msg_alert(GBA_ALERT, "Error: GBA%d failed to open the ROM in %s",
               core->number + 1, rom_path);
         return false;
      }
      hash_rom(rom, core->rom_hash);
   }

   mgba = rom ? mCoreFindVF(rom) : mCoreCreate(mPLATFORM_GBA);
   if (!mgba)
   {
      common_msg_alert(GBA_ALERT, "Error: GBA%d failed to create core", core->number + 1);
      if (rom)
         rom->close(rom);
      return false;
   }
   core->core = mgba;
   mgba->init(mgba);
   configure(mgba);
   if (mgba->platform(mgba) == mPLATFORM_GBA)
      load_bios(core);
   if (!rom)
      return true;

   if (!mgba->loadROM(mgba, rom))
   {
      common_msg_alert(GBA_ALERT, "Error: GBA%d failed to load the ROM in %s",
            core->number + 1, rom_path);
      rom->close(rom);
      return false;
   }
   core->has_rom = true;
   mgba->getGameInfo(mgba, &info);
   strlcpy(core->title, info.title, sizeof(core->title));
   return load_save(core, rom_path);
}

static void attach_sio_driver(gba_core_t *core)
{
   struct GBASIODriver *const driver = &core->sio_driver.base;
   if (core->core->platform(core->core) != mPLATFORM_GBA)
      return;
   core->sio_driver.core    = core;
   driver->init             = sio_init;
   driver->deinit           = sio_disable;
   driver->reset            = sio_disable;
   driver->setMode          = sio_set_mode;
   driver->handlesMode      = sio_handles_mode;
   driver->connectedDevices = sio_connected_devices;
   GBASIOSetDriver(&((struct GBA*)core->core->board)->sio, driver);
}

bool gba_core_start(gba_core_t *core, u64 ticks)
{
   struct mCoreCallbacks callbacks;
   char thread_name[32];
   struct mCore *mgba;
   char *rom_path;
   bool loaded;

   if (core->started)
      return false;

   rom_path = config_get_string(&MAIN_GBA_ROM_PATHS[core->number]);
   loaded   = load_core(core, rom_path);
   free(rom_path);
   if (!loaded)
   {
      gba_core_stop(core);
      return false;
   }

   mgba                  = core->core;
   core->last_ticks      = ticks;
   core->ticks_remainder = 0;
   core->keys            = 0;

   if (core->number != GBPLAYER_GBA_INDEX)
   {
      attach_sio_driver(core);
      core->stream.core                        = core;
      core->stream.base.videoDimensionsChanged = video_dimensions_changed;
      core->stream.base.audioRateChanged       = audio_rate_changed;
      core->stream.base.postAudioBuffer        = post_audio_buffer;
      mgba->setAVStream(mgba, &core->stream.base);
      field_audio_gba_set_rate_hz((unsigned)core->number, mgba->audioSampleRate(mgba));
   }
   set_video_buffer(core);
   mgba->setAudioBufferSize(mgba, AUDIO_BUFFER_SIZE);

   memset(&callbacks, 0, sizeof(callbacks));
   callbacks.context  = core;
   callbacks.keysRead = keys_read;
   if (core->number < GBA_SCREENS)
      callbacks.videoFrameEnded = video_frame_ended;
   mgba->addCoreCallbacks(mgba, &callbacks);

   core->event.context  = core;
   core->event.name     = "Dolphin Sync";
   core->event.callback = run_ended;
   core->event.priority = 0x80;

   mgba->reset(mgba);
   core->started = true;
   /* The screen's size may have changed with that */
   set_video_buffer(core);

   snprintf(thread_name, sizeof(thread_name), "GBA%d", core->number + 1);
   if (!work_queue_start(&core->queue, thread_name, run_event, core))
   {
      gba_core_stop(core);
      return false;
   }
   if (core->number < GBA_SCREENS)
      gba_screen_start((unsigned)core->number, detach_screen, core);
   return true;
}

void gba_core_stop(gba_core_t *core)
{
   work_queue_shutdown(&core->queue);
   /* The thread is gone, so nothing renders into a lent buffer now */
   if (core->number < GBA_SCREENS)
      gba_screen_stop((unsigned)core->number);
   /* A detach that the thread was gone for */
   work_queue_cancel(&core->queue);
   core->on_screen = false;

   if (core->core)
   {
      mCoreConfigDeinit(&core->core->config);
      core->core->deinit(core->core);
      core->core = NULL;
   }
   core->started = false;
   core->has_rom = false;
   memset(core->rom_hash, 0, sizeof(core->rom_hash));
   core->title[0] = '\0';
}

void gba_core_reset(gba_core_t *core)
{
   work_queue_wait(&core->queue);
   if (core->started)
      core->core->reset(core->core);
}

/* NULL without its thread */
static gba_event_t *next_event(gba_core_t *core, u8 type, u64 ticks, u16 keys)
{
   gba_event_t *const event = core->started
      ? (gba_event_t*)work_queue_item(&core->queue) : NULL;
   if (event)
   {
      event->run_until = ticks;
      event->keys      = keys;
      event->type      = type;
   }
   return event;
}

void gba_core_sync(gba_core_t *core, u64 ticks, u16 keys)
{
   gba_event_t *const event = next_event(core, GBA_EVENT_SYNC, ticks, keys);
   if (event)
      work_queue_push(&core->queue, event);
}

void gba_core_send_command(gba_core_t *core, u64 ticks, int transfer_time, const u8 *buffer,
      u16 keys)
{
   gba_event_t *const event = next_event(core, GBA_EVENT_COMMAND, ticks, keys);
   if (!event)
      return;
   event->transfer_time = transfer_time;
   event->command       = buffer[0];
   memcpy(event->data, buffer + 1, sizeof(event->data));
   retro_atomic_store_relaxed_int(&core->command_pending, 1);
   work_queue_push(&core->queue, event);
}

int gba_core_get_response(gba_core_t *core, u8 *buffer)
{
   size_t size;
   while (retro_atomic_load_acquire_int(&core->command_pending))
   {
      const int key = retro_eventcount_prepare_wait(&core->command_done);
      if (retro_atomic_load_acquire_int(&core->command_pending))
         retro_eventcount_commit_wait(&core->command_done, key);
      else
         retro_eventcount_cancel_wait(&core->command_done);
   }

   /* It can come from a savestate */
   size = core->response_size;
   if (size > sizeof(core->joybus))
      size = sizeof(core->joybus);
   memcpy(buffer, core->joybus, size);
   return (int)size;
}

/* mGBA's own savestate, behind its size. It is made and read in memory of its own: in the
 * console's it is not aligned as mGBA needs it, and mGBA leaves what it does not use as it was. */
static void do_mgba_state(gba_core_t *core, pointer_wrap_t *p)
{
   struct mCore *const mgba = core->core;
   const u32 size           = (u32)mgba->stateSize(mgba);
   u32 stored_size          = size;
   u8 *stored;

   POINTER_WRAP_DO(p, stored_size);
   stored = pointer_wrap_skip(p, stored_size);
   if (!stored || stored_size != size
         || (p->mode != POINTER_WRAP_READ && p->mode != POINTER_WRAP_WRITE))
      return;

   if (core->state_size < size)
   {
      free(core->state);
      core->state      = (u8*)calloc(1, size);
      core->state_size = size;
      if (!core->state)
         abort();
   }
   if (p->mode == POINTER_WRAP_READ)
   {
      memcpy(core->state, stored, size);
      mgba->loadState(mgba, core->state);
   }
   else
   {
      mgba->saveState(mgba, core->state);
      memcpy(stored, core->state, size);
   }
}

void gba_core_do_state(gba_core_t *core, pointer_wrap_t *p)
{
   const bool was_started = core->started;
   bool started           = was_started;
   bool has_rom           = core->has_rom;
   u8 hash[sizeof(core->rom_hash)];
   char title[sizeof(core->title)];

   work_queue_wait(&core->queue);

   pointer_wrap_do_bool(p, &started);
   if (!started)
   {
      gba_core_stop(core);
      return;
   }

   memcpy(hash, core->rom_hash, sizeof(hash));
   memcpy(title, core->title, sizeof(title));
   pointer_wrap_do_bool(p, &has_rom);
   POINTER_WRAP_DO(p, hash);
   pointer_wrap_do_cstring(p, title, sizeof(title));

   if (pointer_wrap_is_read(p))
      gba_core_start(core, 0);
   if (!core->started || (pointer_wrap_is_read(p)
            && (has_rom != core->has_rom || memcmp(hash, core->rom_hash, sizeof(hash)) != 0
               || strcmp(title, core->title) != 0)))
   {
      common_log(GBA_LOG(COMMON_LOG_LNOTICE),
            "Incompatible ROM state in GBA%d. Aborting load state.", core->number + 1);
      if (!was_started)
         gba_core_stop(core);
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }

   POINTER_WRAP_DO(p, core->video_pixels);
   if (core->video_pixels > GBA_CORE_MAX_PIXELS)
   {
      core->video_pixels = 0;
      p->mode            = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, core->video, core->video_pixels * (u32)sizeof(core->video[0]));
   POINTER_WRAP_DO(p, core->last_ticks);
   POINTER_WRAP_DO(p, core->ticks_remainder);
   POINTER_WRAP_DO(p, core->keys);
   pointer_wrap_do_bool(p, &core->link_enabled);
   POINTER_WRAP_DO(p, core->response_size);
   POINTER_WRAP_DO(p, core->joybus);
   do_mgba_state(core, p);
}

#endif /* HAS_LIBMGBA */
