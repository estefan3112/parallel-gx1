// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

#include "Common/Config/Config.h"
#include "Common/Event.h"
#include "Common/Flag.h"
#include "Common/WorkQueueThread.h"

#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/WiimoteConstants.h"
#include "Core/HW/WiimoteCommon/WiimoteHid.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"
#include "Core/USBUtils.h"

#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>

#include <rthreads/rthreads.h>

struct pointer_wrap;

namespace WiimoteReal
{
using WiimoteCommon::MAX_PAYLOAD;

// Includes HID "type" header byte.
// One report as read from the remote, HID header included.
struct Report
{
  u8 size;
  u8 data[MAX_PAYLOAD];
};
constexpr int REPORT_HID_HEADER_SIZE = 1;

constexpr u32 WIIMOTE_DEFAULT_TIMEOUT = 1000;

// Multiple of 1.28 seconds. Wii games use a value of 3.
constexpr u8 BLUETOOTH_INQUIRY_LENGTH = 3;

// The 4 most significant bits of the first byte of an outgoing command must be
// 0x50 if sending on the command channel and 0xA0 if sending on the interrupt
// channel. On Mac and Linux we use interrupt channel; on Windows, command.
#ifdef _WIN32
constexpr u8 WR_SET_REPORT = 0x50;
#else
constexpr u8 WR_SET_REPORT = 0xA0;
#endif

constexpr u8 BT_INPUT = 0x01;
constexpr u8 BT_OUTPUT = 0x02;

class Wiimote : public WiimoteCommon::HIDWiimote
{
public:
  Wiimote(const Wiimote&) = delete;
  Wiimote& operator=(const Wiimote&) = delete;
  Wiimote(Wiimote&&) = delete;
  Wiimote& operator=(Wiimote&&) = delete;

  ~Wiimote() override;

  virtual std::string GetId() const = 0;

  bool GetNextReport(Report* report);

  bool IsBalanceBoard();

  void InterruptDataOutput(const u8* data, const u32 size) override;

  void SetWiimoteDeviceIndex(u8 index) override;

  void PrepareInput(WiimoteEmu::DesiredWiimoteState* target_state,
                    SensorBarState sensor_bar_state) override;
  void Update(const WiimoteEmu::DesiredWiimoteState& target_state) override;
  void EventLinked() override;
  void EventUnlinked() override;
  WiimoteCommon::ButtonData GetCurrentlyPressedButtons() override;

  void EmuStop();

  void EmuResume();
  void EmuPause();

  bool Connect(int index);
  void Prepare();
  // Wakes the write thread to look at its idle time and delayed reports.
  void Poke();

  virtual bool IsConnected() const = 0;

  void QueueReport(WiimoteCommon::OutputReportID rpt_id, const void* data, unsigned int size);

  template <typename T>
  void QueueReport(const T& report)
  {
    QueueReport(report.REPORT_ID, &report, sizeof(report));
  }

protected:
  // For waits on the write thread that end when the remote is being disconnected.
  const retro_atomic_int_t* RunFlag() const { return &m_run_thread.val; }

  // This needs to be called in derived destructors!
  void Shutdown();

  Wiimote();

  int m_index = 0;
  Report m_last_input_report;

  // If true, the Wiimote will be really disconnected when it is disconnected by Dolphin.
  // In any other case, data reporting is not paused to allow reconnecting on any button press.
  // This is not enabled on all platforms as connecting a Wiimote can be a pain on some platforms.
  bool m_really_disconnect = false;

  u8 m_bt_device_index = 0;

private:
  // Reports cross threads as fixed 32-byte records in lock-free rings: a record never straddles
  // the end of a ring, so the read thread receives straight into one.
  struct ReadRecord
  {
    u8 size;
    u8 data[MAX_PAYLOAD];
    u8 pad[32 - 1 - MAX_PAYLOAD];
  };
  struct WriteRecord
  {
    u64 frame;  // first: the write thread peeks it. Sent once the frame clock reaches it.
    u8 size;
    u8 data[MAX_PAYLOAD];
  };
  static_assert(sizeof(ReadRecord) == 32 && sizeof(WriteRecord) == 32);

  void QueueWrite(u64 frame, const u8* data, size_t size);
  bool IsWriteDue() const;
  bool Read();
  bool Write(const WriteRecord& record);

  void StartThread();
  void StopThread();

  void ResetDataReporting();

  virtual void EnablePowerAssertionInternal() {}
  virtual void DisablePowerAssertionInternal() {}

  virtual bool ConnectInternal() = 0;
  virtual void DisconnectInternal() = 0;

  Report& ProcessReadQueue(bool repeat_last_data_report);
  void ClearReadQueue();
  void WriteReport(const u8* rpt, size_t size);

  virtual int IORead(u8* buf) = 0;
  virtual int IOWrite(u8 const* buf, size_t len) = 0;

  // Make a blocking IORead call immediately return.
  virtual void IOWakeup() = 0;

  void ReadThreadFunc();
  void WriteThreadFunc();

  void RefreshConfig();

  retro_atomic_int_t m_is_linked{};

  // We track the speaker state to convert unnecessary speaker data into rumble reports.
  bool m_speaker_enable = false;
  bool m_speaker_mute = false;

  // And we track the rumble state to drop unnecessary rumble reports.
  bool m_rumble_state = false;

  sthread_t* m_write_thread = nullptr;
  // Whether to keep running the thread.
  common_flag_t m_run_thread;
  // Triggered when the thread has finished ConnectInternal.
  common_event_t m_thread_ready_event;

  retro_spsc_t m_read_reports;
  retro_spsc_t m_write_reports;
  // Kick the write thread.
  retro_eventcount_t m_write_event;

  bool m_speaker_enabled_in_dolphin_config = false;
  int m_balance_board_dump_port = 0;

  Config::ConfigChangedCallbackID m_config_changed_callback_id;
};

class WiimoteScannerBackend
{
public:
  virtual ~WiimoteScannerBackend() = default;

  // function called when not looking for more Wiimotes
  virtual void Update() = 0;
  // requests the backend to stop scanning if FindWiimotes is blocking
  virtual void RequestStopSearching() = 0;

  // Takes wiimote, freeing it with delete once done with it
  typedef void (*FoundFn)(void* user, Wiimote* wiimote, bool is_balance_board);

  // Implementations are expected to perform a new inquiry if possible.
  // Only not-yet-in-use remotes shall be handed to found.
  virtual void FindNewWiimotes(FoundFn found, void* user) { FindAttachedWiimotes(found, user); }

  // Implementations shall hand found the not-in-use already connected remotes.
  // e.g. DolphinBar interfaces would be found here.
  virtual void FindAttachedWiimotes(FoundFn found, void* user) {}
};

enum class WiimoteScanMode
{
  DO_NOT_SCAN,
  CONTINUOUSLY_SCAN,
  SCAN_ONCE
};

class WiimoteScanner
{
public:
  WiimoteScanner() = default;
  void StartThread();
  void StopThread();
  void SetScanMode(WiimoteScanMode scan_mode);
  void PopulateDevices();

private:
  void ThreadFunc();
  void PoolThreadFunc();

  static constexpr u32 MAX_BACKENDS = 2;
  struct Backends
  {
    u32 count;
    WiimoteScannerBackend* backends[MAX_BACKENDS];
  };
  // The scanner thread's backends, as a Backends* while it runs, so StopThread can interrupt a
  // search.
  retro_atomic_ptr_t m_backends_published{};

  sthread_t* m_scan_thread = nullptr;
  common_flag_t m_scan_thread_running;
  common_flag_t m_populate_devices;
  retro_atomic_int_t m_scan_requested{};
  retro_atomic_int_t m_scan_mode{}; /* a WiimoteScanMode; 0 is DO_NOT_SCAN */
};

// The real remote in a slot, or null. Changed only by the scanner's pool thread, while it holds
// the CPU thread.
Wiimote* GetWiimote(unsigned int index);

bool IsValidDeviceName(std::string_view name);
bool IsWiimoteName(std::string_view name);
bool IsBalanceBoardName(std::string_view name);

bool IsNewWiimote(const std::string& identifier);

bool IsKnownDeviceId(const USBUtils::DeviceInfo&);

void HandleWiimoteSourceChange(unsigned int wiimote_number);

void PopulateDevices();
}  // namespace WiimoteReal
