// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>

#ifdef HAS_LIBMGBA

#include <memory>
#include <string>
#include <string_view>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#if !defined(_WIN32)
#define USE_PTHREADS  // Required for Mutex/Condition in mCoreSync.
#endif
#include <mgba/core/sync.h>
#undef USE_PTHREADS
#include <mgba/gba/interface.h>

#include "Common/CommonTypes.h"
#include "Common/WorkQueue.h"

struct pointer_wrap;

namespace Core
{
class System;
}

namespace HW::GBA
{

class Core;

struct SIODriver : GBASIODriver
{
  Core* core;
};

struct AVStream : mAVStream
{
  Core* core;
};

struct CoreInfo
{
  int device_number;
  bool is_gba;
  bool has_rom;
  bool has_ereader;
  u32 width;
  u32 height;
  std::string game_title;
};

class Core final
{
public:
  explicit Core(::Core::System& system, int device_number);
  Core(const Core&) = delete;
  Core(Core&&) = delete;
  Core& operator=(const Core&) = delete;
  Core& operator=(Core&&) = delete;
  ~Core();

  bool Start(u64 gc_ticks);
  void Stop();
  void Reset();
  bool IsStarted() const;

  void SyncJoybus(u64 gc_ticks, u16 keys);
  void SendJoybusCommand(u64 gc_ticks, int transfer_time, const u8* buffer, u16 keys);
  int GetJoybusResponse(u8* data_out);

  // Wait for requested GBA emulation to complete.
  void Flush();

  mCore* GetCore() { return m_core; }

  mAudioBuffer* GetAudioBuffer() { return m_core->getAudioBuffer(m_core); }
  const u32* GetVideoBuffer() const { return m_video_buffer; }

  mPlatform GetPlatform() const { return m_core->platform(m_core); }
  u32 GetAudioSampleRate() const { return m_core->audioSampleRate(m_core); }
  int GetDeviceNumber() const { return m_device_number; }

  void DoState(struct pointer_wrap* p);

  static std::string GetSavePath(std::string_view rom_path, int device_number);

private:
  bool StartCore(u64 gc_ticks, struct VFile** rom_out);
  void RunUntil(u64 gc_ticks);
  void RunFor(u64 gc_ticks);

  enum class SyncEventType : u8
  {
    TimeSync,
    RunCommand,
    /* let go of the screen buffer the GPU lent */
    DetachScreen,
  };
  struct SyncEvent
  {
    SyncEventType event_type{};
    u16 keys{};
    u64 run_until_ticks{};
  };
  void PushEvent(const SyncEvent& event);
  static void RunEvent(void* user, void* item);
  void HandleEvent(const SyncEvent& event);

  bool LoadBIOS(const char* bios_path);
  bool LoadSave(const char* save_path);

  void SetSIODriver();
  void SetVideoBuffer();
  static void ScreenFrameEnded(void* context);
  static void DetachScreen(void* context);
  void SetAudioBufferSize();
  void AddCallbacks();
  void SetAVStream();
  void SetupEvent();

  const int m_device_number;

  bool m_started = false;
  /* mGBA renders into a buffer its screen lent, not m_video_buffer */
  bool m_screen = false;
  std::string m_rom_path;
  std::string m_save_path;
  u8 m_rom_hash[20] = {};
  char m_game_title[17] = {};  // as mGameInfo gives it

  mCore* m_core{};
  mCoreSync m_core_sync{};
  mTimingEvent m_event{};
  bool m_waiting_for_event = false;
  SIODriver m_sio_driver{};
  AVStream m_stream{};
  // Big enough for the largest screen mGBA draws: a Super Game Boy frame, 256x224.
  static constexpr size_t MAX_VIDEO_PIXELS = 256 * 224;
  u32 m_video_buffer[MAX_VIDEO_PIXELS] = {};
  u32 m_video_pixels = 0;  // how much of m_video_buffer the current screen size uses

  // mGBA's savestate, grown and kept across DoState calls
  u8* m_state_buffer = nullptr;
  size_t m_state_capacity = 0;
  bool GrowStateBuffer(size_t size);

  u64 m_last_gc_ticks = 0;
  u64 m_gc_ticks_remainder = 0;
  u16 m_keys = 0;
  bool m_link_enabled = false;

  // Set by the GC thread before issuing a SyncEventType::RunCommand.
  int m_joybus_command_transfer_time{};
  GBASIOJOYCommand m_joybus_command{};

  // Commands are synchronous. This buffer is used for the command and the response.
  u8 m_joybus_buffer[5] = {};  // State saved.

  // Set by the GBA thread after filling in the above buffer.
  u8 m_response_size{};  // State saved.
  retro_atomic_int_t m_command_pending{};
  /* Notified when the GBA thread clears m_command_pending. */
  retro_eventcount_t m_command_done;

  // The entire threaded GBA runs within events pushed to this queue.
  work_queue_t m_event_queue;  // of SyncEvent, from the CPU thread
  // The GPU's thread asks for its screen's buffer back with this one
  SyncEvent* m_detach_event = nullptr;

  ::Core::System& m_system;
};

}  // namespace HW::GBA

#endif  // HAS_LIBMGBA
