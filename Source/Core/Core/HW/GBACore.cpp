// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef HAS_LIBMGBA

#include "Core/HW/GBACore.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mgba-util/vfs.h>
#include <mgba/core/log.h>
#include <mgba/core/timing.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gba/gba.h>

#include <compat/strl.h>
#include <file/archive_file.h>

#include <lrc_hash.h>
#include "AudioCommon/FieldAudio.h"

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/HW/GBACoreC.h"
#include "Core/HW/GBAVFile.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/SystemTimers.h"
#include "Core/Host.h"
#include "Core/System.h"
#include "VideoCommon/GBAScreens.h"

namespace HW::GBA
{
namespace
{
mLogger s_stub_logger = {
    [](mLogger*, int category, mLogLevel level, const char* format, va_list args) {}, nullptr};
}  // namespace

constexpr size_t AUDIO_BUFFER_SIZE = 512;

// libmGBA does not return the correct frequency for some GB models
static u32 GetCoreFrequency(mCore* core)
{
  return (core->platform(core) == mPLATFORM_GBA) ? GBA_ARM7TDMI_FREQUENCY : CGB_SM83_FREQUENCY;
}

static VFile* OpenROM_Archive(const char* path)
{
  VFile* vf{};
  VDir* archive = VDirOpenArchive(path);
  if (!archive)
    return nullptr;
  VFile* vf_archive =
      VDirFindFirst(archive, [](VFile* vf_) { return mCoreIsCompatible(vf_) != mPLATFORM_NONE; });
  if (vf_archive)
  {
    // read straight into the memory file the core will map
    const size_t size = static_cast<size_t>(vf_archive->size(vf_archive));
    vf = VFileMemChunk(nullptr, size);
    if (vf)
    {
      void* dst = vf->map(vf, size, MAP_WRITE);
      vf_archive->seek(vf_archive, 0, SEEK_SET);
      if (!dst || vf_archive->read(vf_archive, dst, size) != static_cast<ssize_t>(size))
      {
        vf->close(vf);
        vf = nullptr;
      }
    }
    vf_archive->close(vf_archive);
  }
  archive->close(archive);
  return vf;
}

/* The first member of a zip that is a ROM mGBA takes, each decoded straight into the memory file
 * the core will map */
static VFile* OpenROM_Zip(const char* path)
{
  VFile* vf = nullptr;
  struct file_archive_paths* entries = file_archive_read_paths(path, nullptr);
  const char* name = entries ? entries->names : nullptr;
  char member[4096];
  size_t i;

  for (i = 0; entries && i < entries->size && !vf; i++, name += strlen(name) + 1)
  {
    file_archive_entry_source_t* src;
    int64_t usize = 0, got = 0, n;
    u8* dst;

    if (snprintf(member, sizeof(member), "%s#%s", path, name) >= static_cast<int>(sizeof(member)))
      continue;
    if (!(src = file_archive_entry_source_open(member, &usize)))
      continue;
    if (usize > 0 && (vf = VFileMemChunk(nullptr, static_cast<size_t>(usize))) &&
        (dst = static_cast<u8*>(vf->map(vf, static_cast<size_t>(usize), MAP_WRITE))))
    {
      while (got < usize && (n = file_archive_entry_source_read(src, dst + got, usize - got)) > 0)
        got += n;
    }
    file_archive_entry_source_close(src);
    if (vf && (got != usize || mCoreIsCompatible(vf) == mPLATFORM_NONE))
    {
      vf->close(vf);
      vf = nullptr;
    }
  }
  if (vf)
    vf->seek(vf, 0, SEEK_SET);
  free(entries);
  return vf;
}

static VFile* OpenReadOnlyFile(const char* path)
{
  return gba_vfile_open(path, 0);
}

static VFile* OpenROM(const char* rom_path)
{
  VFile* vf{};

  vf = OpenROM_Archive(rom_path);
  if (!vf)
    vf = OpenROM_Zip(rom_path);
  if (!vf)
    vf = OpenReadOnlyFile(rom_path);
  if (!vf)
    return nullptr;

  if (mCoreIsCompatible(vf) == mPLATFORM_NONE)
  {
    vf->close(vf);
    return nullptr;
  }
  vf->seek(vf, 0, SEEK_SET);

  return vf;
}

static void GetROMHash(VFile* rom, u8* digest)
{
  size_t size = rom->size(rom);
  u8* buffer = static_cast<u8*>(rom->map(rom, size, MAP_READ));

  SHA1Digest(buffer, size, digest);
  rom->unmap(rom, buffer, size);
}

Core::Core(::Core::System& system, int device_number)
    : m_device_number(device_number), m_system(system)
{
  mLogSetDefaultLogger(&s_stub_logger);
  work_queue_init(&m_event_queue, sizeof(SyncEvent));
  m_detach_event = static_cast<SyncEvent*>(work_queue_keep_item(&m_event_queue));
  if (m_detach_event)
    *m_detach_event = SyncEvent{.event_type = SyncEventType::DetachScreen};

  MutexInit(&m_core_sync.videoFrameMutex);
  ConditionInit(&m_core_sync.videoFrameAvailableCond);
  ConditionInit(&m_core_sync.videoFrameRequiredCond);
  ConditionInit(&m_core_sync.audioRequiredCond);
  MutexInit(&m_core_sync.audioBufferMutex);

  retro_eventcount_init(&m_command_done);
}

Core::~Core()
{
  Stop();
  work_queue_free(&m_event_queue);
  work_queue_drop_item(m_detach_event);

  MutexDeinit(&m_core_sync.videoFrameMutex);
  ConditionDeinit(&m_core_sync.videoFrameAvailableCond);
  ConditionDeinit(&m_core_sync.videoFrameRequiredCond);
  ConditionDeinit(&m_core_sync.audioRequiredCond);
  MutexDeinit(&m_core_sync.audioBufferMutex);

  retro_eventcount_free(&m_command_done);
  free(m_state_buffer);
}

bool Core::GrowStateBuffer(size_t size)
{
  if (size <= m_state_capacity)
    return true;
  size_t capacity = m_state_capacity ? m_state_capacity : 1;
  while (capacity < size)
    capacity *= 2;
  u8* const grown = static_cast<u8*>(realloc(m_state_buffer, capacity));
  if (!grown)
    return false;
  m_state_buffer = grown;
  m_state_capacity = capacity;
  return true;
}

bool Core::Start(u64 gc_ticks)
{
  if (IsStarted())
    return false;

  // The ROM stays this function's until the core has loaded it.
  VFile* rom = nullptr;
  if (!StartCore(gc_ticks, &rom))
  {
    if (rom)
      rom->close(rom);
    Stop();
    return false;
  }

  // Notify the host and handle a dimension change if that happened after reset()
  SetVideoBuffer();

  char thread_name[32];
  snprintf(thread_name, sizeof(thread_name), "GBA%d", m_device_number + 1);
  if (!work_queue_start(&m_event_queue, thread_name, RunEvent, this))
  {
    Stop();
    return false;
  }
  if (m_device_number < GBA_SCREENS && m_detach_event)
    GBAScreenStart((unsigned)m_device_number, DetachScreen, this);
  return true;
}

bool Core::StartCore(u64 gc_ticks, VFile** rom_out)
{
  VFile* rom = nullptr;
  config_read_string(
      &MAIN_GBA_ROM_PATHS[m_device_number],
      [](void* user, const char* value) { *static_cast<std::string*>(user) = value; }, &m_rom_path);
  if (!m_rom_path.empty())
  {
    rom = OpenROM(m_rom_path.c_str());
    *rom_out = rom;
    if (!rom)
    {
      PanicAlert("Error: GBA%d failed to open the ROM in %s", m_device_number + 1,
                 m_rom_path.c_str());
      return false;
    }
    GetROMHash(rom, m_rom_hash);
  }

  m_core = rom ? mCoreFindVF(rom) : mCoreCreate(mPLATFORM_GBA);
  if (!m_core)
  {
    PanicAlert("Error: GBA%d failed to create core", m_device_number + 1);
    return false;
  }
  m_core->init(m_core);

  mCoreInitConfig(m_core, "dolphin");
  mCoreConfigSetValue(&m_core->config, "idleOptimization", "detect");
  mCoreConfigSetIntValue(&m_core->config, "useBios", 0);
  mCoreConfigSetIntValue(&m_core->config, "skipBios", 0);

  // If we eventually load GBC BIOS, then these should potentially all be "CGB".
  mCoreConfigSetValue(&m_core->config, "gb.model", "DMG");
  mCoreConfigSetValue(&m_core->config, "sgb.model", "DMG");
  mCoreConfigSetValue(&m_core->config, "cgb.model", "CGB");
  mCoreConfigSetValue(&m_core->config, "cgb.hybridModel", "CGB");
  mCoreConfigSetValue(&m_core->config, "cgb.sgbModel", "CGB");

  mCoreConfigSetIntValue(&m_core->config, "gb.colors", GB_COLORS_CGB);

  if (m_core->platform(m_core) == mPLATFORM_GBA)
  {
    LoadBIOS(common_file_user_path(F_GBABIOS_IDX));
  }

  if (rom)
  {
    if (!m_core->loadROM(m_core, rom))
    {
      PanicAlert("Error: GBA%d failed to load the ROM in %s", m_device_number + 1,
                 m_rom_path.c_str());
      return false;
    }
    *rom_out = nullptr;

    mGameInfo info;
    m_core->getGameInfo(m_core, &info);
    strlcpy(m_game_title, info.title, sizeof(m_game_title));

    m_save_path = GetSavePath(m_rom_path, m_device_number);
    if (!m_save_path.empty() && !LoadSave(m_save_path.c_str()))
      return false;
  }

  m_last_gc_ticks = gc_ticks;
  m_gc_ticks_remainder = 0;
  m_keys = 0;

  if (m_device_number != GBPLAYER_GBA_INDEX)
  {
    SetSIODriver();
    SetAVStream();
  }

  SetVideoBuffer();
  SetAudioBufferSize();
  AddCallbacks();
  SetupEvent();

  m_core->setSync(m_core, &m_core_sync);

  m_core->reset(m_core);
  m_started = true;
  return true;
}

void Core::Stop()
{
  work_queue_shutdown(&m_event_queue);
  /* the GBA's thread is gone: nothing renders into a lent buffer now */
  if (m_device_number < GBA_SCREENS)
    GBAScreenStop((unsigned)m_device_number);
  /* a detach the thread was gone for */
  work_queue_cancel(&m_event_queue);
  m_screen = false;

  if (m_core)
  {
    mCoreConfigDeinit(&m_core->config);
    m_core->deinit(m_core);
    m_core = nullptr;
  }
  m_started = false;
  m_rom_path = {};
  m_save_path = {};
  memset(m_rom_hash, 0, sizeof(m_rom_hash));
  m_game_title[0] = '\0';
}

void Core::Reset()
{
  Flush();
  if (!IsStarted())
    return;

  m_core->reset(m_core);
}

bool Core::IsStarted() const
{
  return m_started;
}

bool Core::LoadBIOS(const char* bios_path)
{
  VFile* vf = OpenReadOnlyFile(bios_path);
  if (!vf)
  {
    ERROR_LOG(CORE, "GBA%d failed to open the BIOS in %s", m_device_number + 1, bios_path);
    return false;
  }

  if (!m_core->loadBIOS(m_core, vf, 0))
  {
    ERROR_LOG(CORE, "GBA%d failed to load the BIOS in %s", m_device_number + 1, bios_path);
    vf->close(vf);
    return false;
  }

  return true;
}

bool Core::LoadSave(const char* save_path)
{
  VFile* vf = gba_vfile_open(save_path, 1);
  if (!vf)
  {
    PanicAlert("Error: GBA%d failed to open the save in %s", m_device_number + 1, save_path);
    return false;
  }

  if (!m_core->loadSave(m_core, vf))
  {
    PanicAlert("Error: GBA%d failed to load the save in %s", m_device_number + 1, save_path);
    vf->close(vf);
    return false;
  }

  return true;
}

void Core::SetSIODriver()
{
  if (m_core->platform(m_core) != mPLATFORM_GBA)
    return;

  m_sio_driver.core = this;
  m_sio_driver.init = [](GBASIODriver*) { return true; };
  m_sio_driver.deinit = [](GBASIODriver* driver) {
    static_cast<SIODriver*>(driver)->core->m_link_enabled = false;
  };
  m_sio_driver.reset = [](GBASIODriver* driver) {
    static_cast<SIODriver*>(driver)->core->m_link_enabled = false;
  };
  m_sio_driver.setMode = [](GBASIODriver* driver, GBASIOMode mode) {
    static_cast<SIODriver*>(driver)->core->m_link_enabled = mode == GBA_SIO_JOYBUS;
  };
  m_sio_driver.handlesMode = [](GBASIODriver*, GBASIOMode mode) { return mode == GBA_SIO_JOYBUS; };
  m_sio_driver.connectedDevices = [](GBASIODriver*) { return 1; };

  GBASIOSetDriver(&static_cast<::GBA*>(m_core->board)->sio, &m_sio_driver);
}

void Core::SetVideoBuffer()
{
  if (m_device_number == GBPLAYER_GBA_INDEX)
  {
    // GBPlayer expects a GBA-sized video buffer even in GB mode.
    // Clear it first to avoid stuck colors from the previous game on switch from GBA->GB.
    m_video_pixels = GBA_VIDEO_HORIZONTAL_PIXELS * GBA_VIDEO_VERTICAL_PIXELS;
    memset(m_video_buffer, 0, m_video_pixels * sizeof(u32));

    constexpr size_t GB_VIDEO_OFFSET = 1960;

    m_core->setVideoBuffer(
        m_core, m_video_buffer + ((GetPlatform() == mPLATFORM_GBA) ? 0 : GB_VIDEO_OFFSET),
        GBA_VIDEO_HORIZONTAL_PIXELS);
  }
  else
  {
    u32 width;
    u32 height;
    size_t stride;
    u32* const lent = m_screen ? GBAScreenBuffer((unsigned)m_device_number, &stride) : nullptr;
    m_core->currentVideoSize(m_core, &width, &height);
    /* growing zero-fills like the std::vector this replaced */
    const u32 pixels = width * height <= MAX_VIDEO_PIXELS ? width * height : u32(MAX_VIDEO_PIXELS);
    if (pixels > m_video_pixels)
      memset(m_video_buffer + m_video_pixels, 0, (pixels - m_video_pixels) * sizeof(u32));
    m_video_pixels = pixels;
    if (lent)
    {
      m_core->setVideoBuffer(m_core, lent, stride);
    }
    else
    {
      m_screen = false;
      m_core->setVideoBuffer(m_core, m_video_buffer, width);
    }
  }
}

/* GBA thread, as a frame ends: the next one goes into the buffer the
 * screen lends, or the GBA's own */
void Core::ScreenFrameEnded(void* context)
{
  Core* const core = static_cast<Core*>(context);
  u32 width;
  u32 height;
  size_t stride;
  u32* next;

  core->m_core->currentVideoSize(core->m_core, &width, &height);
  next = GBAScreenFrameEnd((unsigned)core->m_device_number, width, height, &stride);
  if (next)
  {
    core->m_core->setVideoBuffer(core->m_core, next, stride);
    core->m_screen = true;
  }
  else if (core->m_screen)
  {
    core->m_screen = false;
    core->m_core->setVideoBuffer(core->m_core, core->m_video_buffer, width);
  }
}

/* Any thread: the GBA's thread lets go of its screen's buffer next. */
void Core::DetachScreen(void* context)
{
  Core* const core = static_cast<Core*>(context);
  work_queue_push(&core->m_event_queue, core->m_detach_event);
}

void Core::SetAudioBufferSize()
{
  m_core->setAudioBufferSize(m_core, AUDIO_BUFFER_SIZE);
}

void Core::AddCallbacks()
{
  mCoreCallbacks callbacks{};
  callbacks.context = this;
  callbacks.keysRead = [](void* context) {
    auto core = static_cast<Core*>(context);
    core->m_core->setKeys(core->m_core, core->m_keys);
  };
  if (m_device_number < GBA_SCREENS)
    callbacks.videoFrameEnded = ScreenFrameEnded;
  m_core->addCoreCallbacks(m_core, &callbacks);
}

/* GBA thread: mGBA's samples are read straight into this GBA's ring, which the CPU thread
 * mixes into the console's output as the field ends. */
static void QueueAudioBuffer(mAVStream* stream, mAudioBuffer* audio_buffer)
{
  Core* const core = static_cast<AVStream*>(stream)->core;
  const unsigned gba = (unsigned)core->GetDeviceNumber();
  for (;;)
  {
    int16_t* frames;
    size_t room = field_audio_gba_write_begin(gba, &frames);
    size_t read;
    if (room == 0)
    {
      /* The console has not taken the last ones: these are let go. */
      mAudioBufferClear(audio_buffer);
      return;
    }
    read = mAudioBufferRead(audio_buffer, frames, room);
    field_audio_gba_write_end(gba, read);
    if (read < room)
      return;
  }
}

static void AudioRateChanged(mAVStream* stream, unsigned rate)
{
  Core* const core = static_cast<AVStream*>(stream)->core;
  field_audio_gba_set_rate_hz((unsigned)core->GetDeviceNumber(), rate);
}

void Core::SetAVStream()
{
  m_stream = {
      .core = this,
  };

  m_stream.videoDimensionsChanged = [](mAVStream* stream, unsigned /*width*/, unsigned /*height*/) {
    auto* core = static_cast<AVStream*>(stream)->core;
    core->SetVideoBuffer();
  };
  m_stream.audioRateChanged = AudioRateChanged;
  m_stream.postAudioBuffer = QueueAudioBuffer;

  m_core->setAVStream(m_core, &m_stream);
  field_audio_gba_set_rate_hz((unsigned)m_device_number, GetAudioSampleRate());
}

void Core::SetupEvent()
{
  m_event.context = this;
  m_event.name = "Dolphin Sync";
  m_event.callback = [](mTiming* /*timing*/, void* context, u32 /*cycles_late*/) {
    auto* const core = static_cast<Core*>(context);
    core->m_waiting_for_event = false;
  };
  m_event.priority = 0x80;
}

void Core::SyncJoybus(u64 gc_ticks, u16 keys)
{
  PushEvent({
      .event_type = SyncEventType::TimeSync,
      .keys = keys,
      .run_until_ticks = gc_ticks,
  });
}

void Core::SendJoybusCommand(u64 gc_ticks, int transfer_time, const u8* buffer, u16 keys)
{
  if (!IsStarted())
    return;

  m_joybus_command_transfer_time = transfer_time;
  m_joybus_command = GBASIOJOYCommand(buffer[0]);
  memcpy(m_joybus_buffer, buffer + 1, sizeof(m_joybus_buffer));

  retro_atomic_store_relaxed_int(&m_command_pending, 1);

  PushEvent({
      .event_type = SyncEventType::RunCommand,
      .keys = keys,
      .run_until_ticks = gc_ticks,
  });
}

int Core::GetJoybusResponse(u8* data_out)
{
  /* The GBA thread answers the command in emulated time; wait for its reply. */
  for (;;)
  {
    int key;

    if (retro_atomic_load_acquire_int(&m_command_pending) == 0)
      break;

    key = retro_eventcount_prepare_wait(&m_command_done);

    if (retro_atomic_load_acquire_int(&m_command_pending) == 0)
    {
      retro_eventcount_cancel_wait(&m_command_done);
      break;
    }

    retro_eventcount_commit_wait(&m_command_done, key);
  }

  /* at most the joybus buffer, whatever a savestate held */
  size_t size = m_response_size;
  if (size > sizeof(m_joybus_buffer))
    size = sizeof(m_joybus_buffer);
  memcpy(data_out, m_joybus_buffer, size);
  return static_cast<int>(size);
}

void Core::Flush()
{
  work_queue_wait(&m_event_queue);
}

void Core::PushEvent(const SyncEvent& event)
{
  auto* const item = static_cast<SyncEvent*>(work_queue_item(&m_event_queue));
  if (!item)
    return;
  *item = event;
  work_queue_push(&m_event_queue, item);
}

void Core::RunEvent(void* user, void* item)
{
  static_cast<Core*>(user)->HandleEvent(*static_cast<const SyncEvent*>(item));
}

void Core::HandleEvent(const SyncEvent& event)
{
  if (event.event_type == SyncEventType::DetachScreen)
  {
    if (m_screen)
    {
      u32 width;
      u32 height;
      m_screen = false;
      m_core->currentVideoSize(m_core, &width, &height);
      m_core->setVideoBuffer(m_core, m_video_buffer, width);
    }
    GBAScreenDetached((unsigned)m_device_number);
    return;
  }

  m_keys = event.keys;

  RunUntil(event.run_until_ticks);

  if (event.event_type != SyncEventType::RunCommand)
    return;

  if (m_link_enabled)
  {
    m_response_size = u8(GBASIOJOYSendCommand(&m_sio_driver, m_joybus_command, m_joybus_buffer));
  }
  else
  {
    m_response_size = 0;
  }

  retro_atomic_store_release_int(&m_command_pending, 0);
  retro_eventcount_notify(&m_command_done);

  RunFor(m_joybus_command_transfer_time);
}

void Core::RunUntil(u64 gc_ticks)
{
  if (static_cast<s64>(gc_ticks - m_last_gc_ticks) <= 0)
    return;

  const u64 gc_frequency = st_ticks_per_second(&m_system.GetSystemTimers());
  const u32 core_frequency = GetCoreFrequency(m_core);

  mTimingSchedule(m_core->timing, &m_event,
                  static_cast<s32>((gc_ticks - m_last_gc_ticks) * core_frequency / gc_frequency));
  m_waiting_for_event = true;

  s32 begin_time = mTimingCurrentTime(m_core->timing);
  while (m_waiting_for_event)
    m_core->runLoop(m_core);
  s32 end_time = mTimingCurrentTime(m_core->timing);

  u64 d = (static_cast<u64>(end_time - begin_time) * gc_frequency) + m_gc_ticks_remainder;
  m_last_gc_ticks += d / core_frequency;
  m_gc_ticks_remainder = d % core_frequency;
}

void Core::RunFor(u64 gc_ticks)
{
  RunUntil(m_last_gc_ticks + gc_ticks);
}

void Core::DoState(pointer_wrap_t* p)
{
  Flush();

  bool is_started = IsStarted();
  pointer_wrap_do_bool(p, &is_started);

  if (!is_started)
  {
    Stop();
    return;
  }

  bool has_rom = !m_rom_path.empty();
  pointer_wrap_do_bool(p, &has_rom);
  u8 old_hash[sizeof(m_rom_hash)];
  memcpy(old_hash, m_rom_hash, sizeof(old_hash));
  POINTER_WRAP_DO(p, m_rom_hash);
  char old_title[sizeof(m_game_title)];
  std::memcpy(old_title, m_game_title, sizeof(old_title));
  pointer_wrap_do_cstring(p, m_game_title, sizeof(m_game_title));

  if (pointer_wrap_is_read(p) &&
      (has_rom != !m_rom_path.empty() ||
       (has_rom && (memcmp(old_hash, m_rom_hash, sizeof(old_hash)) != 0 ||
                    std::strcmp(old_title, m_game_title) != 0))))
  {
    ::Core::DisplayMessage("Incompatible ROM state in GBA%d. Aborting load state.",
                           m_device_number + 1);
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }

  Start(0);

  // Same layout as the std::vector this replaced: the pixel count, then the pixels.
  POINTER_WRAP_DO(p, m_video_pixels);
  if (m_video_pixels > MAX_VIDEO_PIXELS)
  {
    m_video_pixels = 0;
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, m_video_buffer, m_video_pixels * sizeof(*m_video_buffer));
  POINTER_WRAP_DO(p, m_last_gc_ticks);
  POINTER_WRAP_DO(p, m_gc_ticks_remainder);
  POINTER_WRAP_DO(p, m_keys);
  pointer_wrap_do_bool(p, &m_link_enabled);
  POINTER_WRAP_DO(p, m_response_size);
  POINTER_WRAP_DO(p, m_joybus_buffer);

  // Same layout as the std::vector this replaced: the byte count, then the bytes.
  const size_t state_size = m_core->stateSize(m_core);
  if (!GrowStateBuffer(state_size))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }

  if (p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_VERIFY)
    m_core->saveState(m_core, m_state_buffer);

  u32 stored_size = static_cast<u32>(state_size);
  POINTER_WRAP_DO(p, stored_size);
  if (stored_size && !GrowStateBuffer(stored_size))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  if (stored_size)
    pointer_wrap_do(p, m_state_buffer, stored_size);

  if (pointer_wrap_is_read(p) && state_size == stored_size)
    m_core->loadState(m_core, m_state_buffer);
}

std::string Core::GetSavePath(std::string_view rom_path, int device_number)
{
  // This is done to make the save file compatible with the save from the mGBA core in RA as it
  // saves in *.srm format.
  std::string save_path(rom_path.substr(0, rom_path.find_last_of('.')));
  save_path += ".srm";

  if (!config_get_bool(&MAIN_GBA_SAVES_IN_ROM_PATH))
  {
    save_path = std::string(common_file_user_path(D_GBASAVES_IDX)) +
                save_path.substr(save_path.find_last_of("\\/") + 1);
  }

  return save_path;
}
}  // namespace HW::GBA

gba_core_t* gba_core_new(core_system_t* system, int device_number, u64 ticks)
{
  auto* const core = new HW::GBA::Core(*system, device_number);
  core->Start(ticks);
  return core;
}

void gba_core_free(gba_core_t* core)
{
  delete core;
}

void gba_core_reset(gba_core_t* core)
{
  core->Reset();
}

void gba_core_do_state(gba_core_t* core, pointer_wrap_t* p)
{
  core->DoState(p);
}

void gba_core_sync(gba_core_t* core, u64 ticks, u16 keys)
{
  core->SyncJoybus(ticks, keys);
}

void gba_core_send_command(gba_core_t* core, u64 ticks, int transfer_time, const u8* buffer,
                           u16 keys)
{
  core->SendJoybusCommand(ticks, transfer_time, buffer, keys);
}

int gba_core_get_response(gba_core_t* core, u8* buffer)
{
  return core->GetJoybusResponse(buffer);
}
#endif  // HAS_LIBMGBA
