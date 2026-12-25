// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteReal/WiimoteReal.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Quiesce.h"
#include "Common/Swap.h"
#include "Common/Thread.h"
#include "Common/FrameClock.h"
#include "Common/NetSocket.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/DataReport.h"
#include "Core/HW/WiimoteCommon/WiimoteHid.h"
#include "Core/HW/WiimoteReal/IOWin.h"
#include "Core/HW/WiimoteReal/IOhidapi.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"
#include "Core/System.h"

#include "Core/HW/WiimoteReal/WiimoteRealC.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

namespace WiimoteReal
{
using namespace WiimoteCommon;

static void TryToConnectBalanceBoard(Wiimote*);
static bool TryToConnectWiimoteToSlot(Wiimote**, unsigned int);
static void HandleWiimoteDisconnect(int index);

static bool s_real_wiimotes_initialized = false;

// Slots and the pool are owned by one thread, the manager (the scanner's pool thread). Other
// threads hand it commands; the slots themselves are published pointers anyone may read.
// A slot changes only in a job the manager hands the CPU thread, so the emulated Bluetooth
// device, which keeps the pointer, never sees one go away under it.
retro_atomic_ptr_t g_wiimotes[MAX_BBMOTES];

Wiimote* GetWiimote(unsigned int index)
{
  return static_cast<Wiimote*>(retro_atomic_load_acquire_ptr(&g_wiimotes[index]));
}

// Connected Wiimotes' IDs, so we don't connect more than once to the same device. The scanner
// reads and adds to it, a Wiimote going away takes its ID out; each change swaps in a copy: one
// block holding the IDs NUL-terminated one after another.
struct KnownIds
{
  quiesce_node_t node;  // first: the free callback casts it back
  u32 count;
  size_t size;  // the bytes of ids
  char ids[1];
};
static quiesce_t s_known_ids_quiesce;
static retro_atomic_ptr_t s_known_ids;

static void FreeKnownIds(quiesce_node_t* node)
{
  std::free(node);
}

static bool KnownIdsHas(const KnownIds* known, const char* id)
{
  const char* p = known->ids;
  for (u32 i = 0; i < known->count; i++)
  {
    if (!std::strcmp(p, id))
      return true;
    p += std::strlen(p) + 1;
  }
  return false;
}

// Swaps in a copy of the IDs with add put in, when it is not there, and remove taken out; either
// may be nullptr.
static void EditKnownIds(const char* add, const char* remove)
{
  quiesce_enter(&s_known_ids_quiesce);
  for (;;)
  {
    void* const cur = retro_atomic_load_acquire_ptr(&s_known_ids);
    const KnownIds* const known = static_cast<const KnownIds*>(cur);
    const bool adding = add && !(known && KnownIdsHas(known, add));
    const size_t size = (known ? known->size : 0) + (adding ? std::strlen(add) + 1 : 0);
    KnownIds* const next = static_cast<KnownIds*>(std::malloc(sizeof(KnownIds) + size));
    if (!next)
      break;
    std::memset(next, 0, sizeof(KnownIds));

    char* out = next->ids;
    if (known)
    {
      const char* p = known->ids;
      for (u32 i = 0; i < known->count; i++)
      {
        const size_t length = std::strlen(p) + 1;
        if (!remove || std::strcmp(p, remove))
        {
          std::memcpy(out, p, length);
          out += length;
          next->count++;
        }
        p += length;
      }
    }
    if (adding)
    {
      const size_t length = std::strlen(add) + 1;
      std::memcpy(out, add, length);
      out += length;
      next->count++;
    }
    next->size = static_cast<size_t>(out - next->ids);

    if (retro_atomic_cas_ptr(&s_known_ids, cur, next))
    {
      if (cur)
        quiesce_retire(&s_known_ids_quiesce, &static_cast<KnownIds*>(cur)->node, FreeKnownIds);
      break;
    }
    std::free(next);
  }
  quiesce_exit(&s_known_ids_quiesce);
}

struct WiimotePoolEntry
{
  Wiimote* wiimote;  // owned
  u64 entry_frame;
};

static bool IsPoolEntryExpired(const WiimotePoolEntry* entry)
{
  // Keep wii remotes in the pool for a bit, about five seconds, before disconnecting them.
  constexpr u64 POOL_FRAMES = 5 * 60;

  return frame_clock_now() - entry->entry_frame > POOL_FRAMES;
}

// Connected wii remotes are placed here when no open slot is set to "Real", oldest first.
// They are then automatically disconnected after some time. Manager only.
static constexpr u32 MAX_POOL_WIIMOTES = 16;
static WiimotePoolEntry s_wiimote_pool[MAX_POOL_WIIMOTES];
static u32 s_wiimote_pool_count = 0;

// Disconnects the pool's remote at index, keeping the rest in order
static void RemoveFromPool(u32 index)
{
  delete s_wiimote_pool[index].wiimote;
  s_wiimote_pool_count--;
  memmove(&s_wiimote_pool[index], &s_wiimote_pool[index + 1],
          (s_wiimote_pool_count - index) * sizeof(s_wiimote_pool[0]));
}

// What other threads ask of the manager.
struct ManagerCommand
{
  enum class Kind
  {
    AddToPool,
    ConnectBalanceBoard,
    SourceChange,
    ProcessPool,
    EmuStop,
    EmuResume,
    EmuPause,
  };
  mpsc_stack_node_t link;  // first: the drained chain is cast back
  Kind kind;
  Wiimote* wiimote;  // owned
  unsigned int index;
};
// The manager waits on the frame clock, so posting a command wakes it through that.
static mpsc_stack_t s_manager_commands;
static retro_atomic_int_t s_manager_running;

// Takes wiimote
static void PostToManager(ManagerCommand::Kind kind, Wiimote* wiimote = nullptr,
                          unsigned int index = 0)
{
  auto* command = new ManagerCommand{{}, kind, wiimote, index};
  mpsc_stack_push(&s_manager_commands, &command->link);
  frame_clock_wake_all();
}

// Takes wiimote
static void PutWiimoteInSlot(unsigned int index, Wiimote* wiimote)
{
  delete static_cast<Wiimote*>(retro_atomic_exchange_ptr(&g_wiimotes[index], wiimote));
}

static Wiimote* TakeWiimoteFromSlot(unsigned int index)
{
  return static_cast<Wiimote*>(retro_atomic_exchange_ptr(&g_wiimotes[index], nullptr));
}

static WiimoteScanner s_wiimote_scanner;

// A slot's remote, handed to or taken from the CPU thread by the manager
struct SlotChange
{
  unsigned int index;
  Wiimote* wiimote;  // owned
};

// CPU thread: the slot's remote taken out into the change, the emulated device told
static void TakeFromSlotOnCPU(void* context)
{
  SlotChange* const change = static_cast<SlotChange*>(context);
  change->wiimote = TakeWiimoteFromSlot(change->index);
  wiimote_update_source(change->index);
}

// CPU thread: the change's remote put in the slot, the emulated device told
static void PutInSlotOnCPU(void* context)
{
  SlotChange* const change = static_cast<SlotChange*>(context);
  PutWiimoteInSlot(change->index, change->wiimote);
  change->wiimote = nullptr;
  wiimote_update_source(change->index);
}

// Attempt to fill a real wiimote slot from the pool. Manager only.
static void TryToFillWiimoteSlot(u32 index)
{
  if (GetWiimote(index) || config_get_int(&WIIMOTE_SOURCES[index]) != WIIMOTE_SOURCE_REAL)
  {
    return;
  }

  if (s_wiimote_pool_count == 0)
    return;

  if (TryToConnectWiimoteToSlot(&s_wiimote_pool[0].wiimote, index))
    RemoveFromPool(0);
}

void PopulateDevices()
{
  // There is a very small chance of deadlocks if we didn't do it in another thread
  s_wiimote_scanner.PopulateDevices();
}
}  // namespace WiimoteReal

void wiimote_real_populate_devices(void)
{
  WiimoteReal::PopulateDevices();
}

namespace WiimoteReal
{

// Attempts to fill enabled real wiimote slots. Manager only.
static void ProcessWiimotePool()
{
  for (u32 index = 0; index != MAX_WIIMOTES; ++index)
    TryToFillWiimoteSlot(index);
}

// Takes wiimote
static void AddWiimoteToPoolNow(Wiimote* wiimote)
{
  // Our real wiimote class requires an index.
  // Within the pool it's only going to be used for logging purposes.
  static constexpr int POOL_WIIMOTE_INDEX = 99;

  if (!wiimote->Connect(POOL_WIIMOTE_INDEX))
  {
    ERROR_LOG(WIIMOTE, "Failed to connect real wiimote.");
    delete wiimote;
    return;
  }

  if (s_wiimote_pool_count == MAX_POOL_WIIMOTES)
  {
    ERROR_LOG(WIIMOTE, "Too many real wiimotes waiting in the pool.");
    delete wiimote;
    return;
  }

  wiimote->EmuStop();

  s_wiimote_pool[s_wiimote_pool_count].wiimote = wiimote;
  s_wiimote_pool[s_wiimote_pool_count].entry_frame = frame_clock_now();
  s_wiimote_pool_count++;
}

// Records each ring holds: 256 reports is over a second of input at the Wiimote's 200 Hz.
static constexpr size_t REPORT_RING_RECORDS = 256;

// What the emulated Bluetooth has it as (HidSource.h)
static Wiimote* FromSource(hid_source_t* source)
{
  return &static_cast<Wiimote&>(*source);
}

static const hid_source_ops_t HID_SOURCE_OPS = {
    [](hid_source_t* source, uint8_t index) { FromSource(source)->SetWiimoteDeviceIndex(index); },
    [](hid_source_t* source) { FromSource(source)->EventLinked(); },
    [](hid_source_t* source) { FromSource(source)->EventUnlinked(); },
    // it has its controls itself
    [](hid_source_t*, bool) {},
    [](hid_source_t* source) { FromSource(source)->Update(); },
    [](hid_source_t* source, const uint8_t* data, uint32_t size) {
      FromSource(source)->InterruptDataOutput(data, size);
    },
    [](hid_source_t* source) -> bool {
      return (FromSource(source)->GetCurrentlyPressedButtons().hex & ButtonData::BUTTON_MASK) != 0;
    },
};

Wiimote::Wiimote() : hid_source_t{&HID_SOURCE_OPS, nullptr}
{
  retro_spsc_init(&m_read_reports, REPORT_RING_RECORDS * sizeof(ReadRecord));
  retro_spsc_init(&m_write_reports, REPORT_RING_RECORDS * sizeof(WriteRecord));
  retro_eventcount_init(&m_write_event);
  common_event_init(&m_thread_ready_event);
  m_config_changed_callback_id = common_config_add_callback(
      [](void* user) { static_cast<Wiimote*>(user)->RefreshConfig(); }, this);
  RefreshConfig();
}

Wiimote::~Wiimote()
{
  common_config_remove_callback(m_config_changed_callback_id);
  retro_eventcount_free(&m_write_event);
  common_event_free(&m_thread_ready_event);
  retro_spsc_free(&m_write_reports);
  retro_spsc_free(&m_read_reports);
}

// Producer side of m_write_reports. A ring this deep is only full when the device has stopped
// taking reports, and the write thread is about to drop the connection then. A report longer than
// a Wii Remote takes, which the emulated software can send, is dropped: it would not fit the record.
void Wiimote::QueueWrite(u64 frame, const u8* data, size_t size)
{
  if (size > MAX_PAYLOAD)
  {
    WARN_LOG(WIIMOTE, "Wiimote %d: dropped a %u-byte report, longer than a Wii Remote takes",
             m_index + 1, static_cast<unsigned>(size));
    return;
  }
  WriteRecord record;
  record.frame = frame;
  record.size = static_cast<u8>(size);
  memcpy(record.data, data, size);
  retro_spsc_write_frames(&m_write_reports, &record, 1, sizeof(record));
  retro_eventcount_notify(&m_write_event);
}

void Wiimote::Shutdown()
{
  EditKnownIds(nullptr, GetId().c_str());

  StopThread();
  ClearReadQueue();
}

// to be called from CPU thread
void Wiimote::WriteReport(const u8* rpt, size_t size)
{
  if (size >= 3)
  {
    bool const new_rumble_state = (rpt[2] & 0x1) != 0;

    switch (WiimoteCommon::OutputReportID(rpt[1]))
    {
    case OutputReportID::Rumble:
      // If this is a rumble report and the rumble state didn't change, we can drop this report.
      if (new_rumble_state == m_rumble_state)
        return;
      break;

    case OutputReportID::SpeakerEnable:
      m_speaker_enable = (rpt[2] & 0x4) != 0;
      break;

    case OutputReportID::SpeakerMute:
      m_speaker_mute = (rpt[2] & 0x4) != 0;
      break;

    default:
      break;
    }

    m_rumble_state = new_rumble_state;
  }

  // Sent as soon as the write thread gets to it.
  QueueWrite(0, rpt, size);
}

// to be called from CPU thread
void Wiimote::QueueReport(WiimoteCommon::OutputReportID rpt_id, const void* data, unsigned int size)
{
  u8 rpt[MAX_PAYLOAD];

  if (size + 2 > sizeof(rpt))
  {
    WARN_LOG(WIIMOTE, "Wiimote %d: dropped a %u-byte report, longer than a Wii Remote takes",
             m_index + 1, size + 2);
    return;
  }
  rpt[0] = WR_SET_REPORT | BT_OUTPUT;
  rpt[1] = u8(rpt_id);
  memcpy(rpt + 2, data, size);
  WriteReport(rpt, size + 2);
}

void Wiimote::ResetDataReporting()
{
  m_last_input_report.size = 0;

  // "core" reporting in non-continuous mode is a wiimote's initial state.
  // FYI: This also disables rumble.
  OutputReportMode rpt = {};
  rpt.mode = InputReportID::ReportCore;
  rpt.continuous = 0;
  QueueReport(rpt);
}

void Wiimote::ClearReadQueue()
{
  // Consumer side: discards what the read thread has delivered so far.
  retro_spsc_skip(&m_read_reports, retro_spsc_read_avail(&m_read_reports));
}

void Wiimote::EventLinked()
{
  retro_atomic_store_release_int(&m_is_linked, 1);

  ClearReadQueue();
  ResetDataReporting();
  EnablePowerAssertionInternal();
}

void Wiimote::EventUnlinked()
{
  if (m_really_disconnect)
    DisconnectInternal();
  else
    EmuStop();
}

void Wiimote::InterruptDataOutput(const u8* data, const u32 size)
{
  /* the header, then the report, with the bytes past a short one zero, as they were read */
  u8 rpt[MAX_PAYLOAD] = {};
  size_t rpt_size = size + static_cast<size_t>(REPORT_HID_HEADER_SIZE);

  if (rpt_size > sizeof(rpt))
  {
    WARN_LOG(WIIMOTE, "Wiimote %d: dropped a %u-byte report, longer than a Wii Remote takes",
             m_index + 1, static_cast<unsigned>(rpt_size));
    return;
  }
  memcpy(rpt + REPORT_HID_HEADER_SIZE, data, size);

  // Convert output DATA packets to SET_REPORT packets.
  // Nintendo Wiimotes work without this translation, but 3rd
  // party ones don't.
  rpt[0] = WR_SET_REPORT | BT_OUTPUT;

  // Disallow games from turning off all of the LEDs.
  // It makes Wiimote connection status confusing.
  if (rpt[1] == u8(OutputReportID::LED))
  {
    auto& leds_rpt = *reinterpret_cast<OutputReportLeds*>(&rpt[2]);
    if (0 == leds_rpt.leds)
    {
      // Turn on ALL of the LEDs.
      leds_rpt.leds = 0xf;
    }
  }
  else if (rpt[1] == u8(OutputReportID::SpeakerData) &&
           (!m_speaker_enabled_in_dolphin_config || !m_speaker_enable || m_speaker_mute))
  {
    rpt_size = 3;
    // Translate undesired speaker data reports into rumble reports.
    rpt[1] = u8(OutputReportID::Rumble);
    // Keep only the rumble bit.
    rpt[2] &= 0x1;
  }

  WriteReport(rpt, rpt_size);
}

bool Wiimote::Read()
{
  // Receive straight into the next ring record. With the ring full the core has stopped taking
  // reports; receive into a scratch record and drop it.
  ReadRecord scratch;
  ReadRecord* record = &scratch;
  void* span;
  const bool reserved = retro_spsc_write_begin(&m_read_reports, &span) >= sizeof(ReadRecord);
  if (reserved)
    record = static_cast<ReadRecord*>(span);

  auto const result = IORead(record->data);

  // Drop the report if not connected.
  const bool keep = retro_atomic_load_acquire_int(&m_is_linked) != 0 && result > 0;
  if (keep && m_balance_board_dump_port > 0 && m_index == WIIMOTE_BALANCE_BOARD)
  {
    // The read thread's own socket.
    static const int s_socket = net_udp_open(0);
    (void)net_udp_sendto(s_socket, record->data, MAX_PAYLOAD, net_loopback_ipv4(),
                         m_balance_board_dump_port);
  }

  if (reserved)
  {
    record->size = static_cast<u8>(result);
    retro_spsc_write_end(&m_read_reports, keep ? sizeof(ReadRecord) : 0);
  }

  return result != 0;
}

// Write thread: a report is queued and its frame has come.
bool Wiimote::IsWriteDue() const
{
  if (retro_spsc_read_avail(&m_write_reports) < sizeof(WriteRecord))
    return false;
  u64 frame;
  retro_spsc_peek(&m_write_reports, &frame, sizeof(frame));
  return frame <= frame_clock_now();
}

void Wiimote::Poke()
{
  retro_eventcount_notify(&m_write_event);
}

bool Wiimote::Write(const WriteRecord& record)
{
  if (m_balance_board_dump_port > 0 && m_index == WIIMOTE_BALANCE_BOARD)
  {
    // The write thread's own socket.
    static const int s_socket = net_udp_open(0);
    (void)net_udp_sendto(s_socket, record.data, record.size, net_loopback_ipv4(),
                         m_balance_board_dump_port);
  }

  int ret = IOWrite(record.data, record.size);

  return ret != 0;
}

bool Wiimote::IsBalanceBoard()
{
  if (!ConnectInternal())
    return false;
  // Initialise the extension by writing 0x55 to 0xa400f0, then writing 0x00 to 0xa400fb.
  // TODO: Use the structs for building these reports..
  static const u8 init_extension_rpt1[MAX_PAYLOAD] = {
      WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::WriteData), 0x04, 0xa4, 0x00, 0xf0, 0x01, 0x55};
  static const u8 init_extension_rpt2[MAX_PAYLOAD] = {
      WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::WriteData), 0x04, 0xa4, 0x00, 0xfb, 0x01, 0x00};
  static const u8 status_report[] = {WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::RequestStatus),
                                     0};
  if (!IOWrite(init_extension_rpt1, sizeof(init_extension_rpt1)) ||
      !IOWrite(init_extension_rpt2, sizeof(init_extension_rpt2)))
  {
    ERROR_LOG(WIIMOTE, "IsBalanceBoard(): Failed to initialise extension.");
    return false;
  }

  int ret = IOWrite(status_report, sizeof(status_report));
  u8 buf[MAX_PAYLOAD];
  while (ret != 0)
  {
    ret = IORead(buf);
    if (ret == -1)
      continue;

    switch (InputReportID(buf[1]))
    {
    case InputReportID::Status:
    {
      const auto* status = reinterpret_cast<InputReportStatus*>(&buf[2]);
      // A Balance Board has a Balance Board extension.
      if (!status->extension)
        return false;
      // Read two bytes from 0xa400fe to identify the extension.
      static const u8 identify_ext_rpt[] = {WR_SET_REPORT | BT_OUTPUT,
                                            u8(OutputReportID::ReadData),
                                            0x04,
                                            0xa4,
                                            0x00,
                                            0xfe,
                                            0x02,
                                            0x00};
      ret = IOWrite(identify_ext_rpt, sizeof(identify_ext_rpt));
      break;
    }
    case InputReportID::ReadDataReply:
    {
      const auto* reply = reinterpret_cast<InputReportReadDataReply*>(&buf[2]);
      if (common_swap16(reply->address) != 0x00fe)
      {
        ERROR_LOG(WIIMOTE, "IsBalanceBoard(): Received unexpected data reply for address %X",
                  (unsigned)common_swap16(reply->address));
        return false;
      }
      // A Balance Board ext can be identified by checking for 0x0402.
      return reply->data[0] == 0x04 && reply->data[1] == 0x02;
    }
    case InputReportID::Ack:
    {
      const auto* ack = reinterpret_cast<InputReportAck*>(&buf[2]);
      if (ack->rpt_id == OutputReportID::ReadData && ack->error_code != ErrorCode::Success)
      {
        WARN_LOG(WIIMOTE, "Failed to read from 0xa400fe, assuming Wiimote is not a Balance Board.");
        return false;
      }
      break;
    }
    default:
      break;
    }
  }
  return false;
}

static bool IsDataReport(const Report& rpt)
{
  return rpt.size >= 2 && rpt.data[1] >= u8(InputReportID::ReportCore);
}

bool Wiimote::GetNextReport(Report* report)
{
  const void* span;
  if (retro_spsc_read_begin(&m_read_reports, &span) < sizeof(ReadRecord))
    return false;
  const ReadRecord* const record = static_cast<const ReadRecord*>(span);
  report->size = record->size;
  memcpy(report->data, record->data, record->size);
  retro_spsc_read_end(&m_read_reports, sizeof(ReadRecord));
  return true;
}

// Returns the next report that should be sent
Report& Wiimote::ProcessReadQueue(bool repeat_last_data_report)
{
  // If we're not repeating data reports or had a non-data report, any old report is irrelevant.
  if (!repeat_last_data_report || !IsDataReport(m_last_input_report))
    m_last_input_report.size = 0;

  // Step through the read queue.
  while (GetNextReport(&m_last_input_report))
  {
    // Stop on a non-data report.
    if (!IsDataReport(m_last_input_report))
      break;
  }

  return m_last_input_report;
}

void Wiimote::SetWiimoteDeviceIndex(u8 index)
{
  m_bt_device_index = index;
}

void Wiimote::Update()
{
  // Wii remotes send input at 200hz once a Wii enables "sniff mode" on the connection.
  // PC bluetooth stacks do not enable sniff mode causing remotes to send input at only 100hz.
  //
  // Commercial games do not send speaker data unless input rates approach 200hz.
  // Some games will also present input issues.
  // e.g. Super Mario Galaxy's star cursor drops in and out.
  //
  // If we want speaker data we must pretend input is at 200hz.
  // We duplicate data reports to accomplish this.
  // Unfortunately this breaks detection of motion gestures in some games.
  // e.g. Sonic and the Secret Rings, Jett Rocket
  const bool repeat_reports_to_maintain_200hz =
      config_get_bool(&MAIN_REAL_WII_REMOTE_REPEAT_REPORTS);

  const Report& rpt = ProcessReadQueue(repeat_reports_to_maintain_200hz);

  if (rpt.size == 0)
    return;

  wiimote_device_report(target, rpt.data[0], rpt.data + REPORT_HID_HEADER_SIZE,
                        u32(rpt.size - REPORT_HID_HEADER_SIZE));
}

ButtonData Wiimote::GetCurrentlyPressedButtons()
{
  Report& rpt = m_last_input_report;
  if (rpt.size >= 4)
  {
    const auto mode = InputReportID(rpt.data[1]);

    // TODO: Button data could also be pulled out of non-data reports if really wanted.
    if (DataReportBuilder::IsValidMode(mode))
    {
      const DataReportManipulator builder = MakeDataReportManipulator(mode, rpt.data + 2);
      ButtonData buttons = {};
      builder.GetCoreData(&buttons);

      return buttons;
    }
  }
  return ButtonData{};
}

void Wiimote::Prepare()
{
  const u64 now = frame_clock_now();

  // Set reporting mode to non-continuous core buttons and turn on rumble.
  const u8 mode_report[] = {WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::ReportMode), 1,
                            u8(InputReportID::ReportCore)};
  QueueWrite(now, mode_report, sizeof(mode_report));

  // Request status and turn off rumble a dozen frames, about 200 ms, later.
  const u8 req_status_report[] = {WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::RequestStatus), 0};
  QueueWrite(now + 12, req_status_report, sizeof(req_status_report));
}

void Wiimote::EmuStop()
{
  retro_atomic_store_release_int(&m_is_linked, 0);

  ResetDataReporting();
  DisablePowerAssertionInternal();
}

void Wiimote::EmuResume()
{
  EnablePowerAssertionInternal();
}

void Wiimote::EmuPause()
{
  DisablePowerAssertionInternal();
}

static unsigned int CalculateWantedWiimotes()
{
  // Figure out how many real Wiimotes are required
  unsigned int wanted_wiimotes = 0;
  for (int i = 0; i < MAX_WIIMOTES; ++i)
  {
    if (config_get_int(&WIIMOTE_SOURCES[i]) == WIIMOTE_SOURCE_REAL && !GetWiimote(i))
      ++wanted_wiimotes;
  }
  return wanted_wiimotes;
}

static unsigned int CalculateWantedBB()
{
  unsigned int wanted_bb = 0;
  if (config_get_int(&WIIMOTE_SOURCES[WIIMOTE_BALANCE_BOARD]) == WIIMOTE_SOURCE_REAL &&
      !GetWiimote(WIIMOTE_BALANCE_BOARD))
  {
    ++wanted_bb;
  }
  return wanted_bb;
}

void WiimoteScanner::StartThread()
{
  if (common_flag_is_set(&m_scan_thread_running))
    return;
  common_flag_set(&m_scan_thread_running, true);
  m_scan_thread =
      sthread_create([](void* self) { static_cast<WiimoteScanner*>(self)->ThreadFunc(); }, this);
}

void WiimoteScanner::StopThread()
{
  if (common_flag_is_set(&m_scan_thread_running))
  {
    SetScanMode(WiimoteScanMode::DO_NOT_SCAN);

    // The scanner thread frees its backends only after it sees the running flag drop, which
    // happens after this, so the list stays valid here.
    if (const Backends* const backends =
            static_cast<const Backends*>(retro_atomic_load_acquire_ptr(&m_backends_published)))
    {
      for (u32 i = 0; i < backends->count; i++)
        backends->backends[i]->RequestStopSearching();
    }

    common_flag_set(&m_scan_thread_running, false);
    frame_clock_wake_all();
    common_join_thread(&m_scan_thread);
  }
}

void WiimoteScanner::SetScanMode(WiimoteScanMode scan_mode)
{
  retro_atomic_store_release_int(&m_scan_mode, static_cast<int>(scan_mode));
  retro_atomic_store_release_int(&m_scan_requested, 1);
  frame_clock_wake_all();
}

// Manager only.
static void CheckForDisconnectedWiimotes()
{
  for (unsigned int i = 0; i < MAX_BBMOTES; ++i)
    if (const Wiimote* wiimote = GetWiimote(i); wiimote && !wiimote->IsConnected())
      HandleWiimoteDisconnect(i);
}

static void RunManagerCommand(ManagerCommand& command)
{
  switch (command.kind)
  {
  case ManagerCommand::Kind::AddToPool:
    AddWiimoteToPoolNow(command.wiimote);
    command.wiimote = nullptr;
    break;
  case ManagerCommand::Kind::ConnectBalanceBoard:
    TryToConnectBalanceBoard(command.wiimote);
    command.wiimote = nullptr;
    break;
  case ManagerCommand::Kind::SourceChange:
  {
    SlotChange change{command.index, nullptr};
    Core::RunOnCPUThread(Core::System::GetInstance(), TakeFromSlotOnCPU, &change);
    Wiimote* const removed_wiimote = change.wiimote;

    // The Wiimote pool isn't currently designed to handle Balance Boards.
    // Refactoring will be needed to differentiate between remotes/boards.
    const bool is_balance_board = command.index == WIIMOTE_BALANCE_BOARD;

    if (removed_wiimote != nullptr && !is_balance_board)
      AddWiimoteToPoolNow(removed_wiimote);
    else
      delete removed_wiimote;
    ciface_platform_populate_devices(ProcessWiimotePool);
    break;
  }
  case ManagerCommand::Kind::ProcessPool:
    ciface_platform_populate_devices(ProcessWiimotePool);
    break;
  case ManagerCommand::Kind::EmuStop:
  case ManagerCommand::Kind::EmuResume:
  case ManagerCommand::Kind::EmuPause:
    for (unsigned int i = 0; i < MAX_BBMOTES; ++i)
    {
      Wiimote* const wiimote = GetWiimote(i);
      if (!wiimote || !wiimote->IsConnected())
        continue;
      if (command.kind == ManagerCommand::Kind::EmuStop)
        wiimote->EmuStop();
      else if (command.kind == ManagerCommand::Kind::EmuResume)
        wiimote->EmuResume();
      else
        wiimote->EmuPause();
    }
    break;
  }
}

static void RunManagerCommands()
{
  // The stack gives the newest first; run them in the order they were posted.
  for (mpsc_stack_node_t* node =
           mpsc_stack_reverse(mpsc_stack_drain(&s_manager_commands));
       node;)
  {
    auto* command = reinterpret_cast<ManagerCommand*>(node);
    node = node->next;
    RunManagerCommand(*command);
    delete command->wiimote;
    delete command;
  }
}

void WiimoteScanner::PoolThreadFunc()
{
  common_set_current_thread_name("Wiimote Pool Thread");

  // Toggle between 1010 and 0101.
  u8 led_value = 0b1010;

  // About a quarter of a second of frontend frames.
  constexpr u64 TICK_FRAMES = 15;
  u64 next_tick = frame_clock_now();

  while (common_flag_is_set(&m_scan_thread_running))
  {
    RunManagerCommands();

    if (frame_clock_now() < next_tick)
    {
      // Wait for the next tick or a command, whichever comes first.
      const int key = frame_clock_prepare_wait();
      if (!mpsc_stack_empty(&s_manager_commands) || !common_flag_is_set(&m_scan_thread_running) ||
          frame_clock_now() >= next_tick)
      {
        frame_clock_cancel_wait();
        continue;
      }
      frame_clock_commit_wait(key);
      continue;
    }
    next_tick = frame_clock_now() + TICK_FRAMES;

    CheckForDisconnectedWiimotes();

    // Let the write threads look at their idle time and delayed reports.
    for (unsigned int i = 0; i < MAX_BBMOTES; ++i)
      if (Wiimote* const wiimote = GetWiimote(i))
        wiimote->Poke();
    for (u32 i = 0; i < s_wiimote_pool_count; i++)
      s_wiimote_pool[i].wiimote->Poke();

    // Remove stale pool entries.
    for (u32 i = 0; i < s_wiimote_pool_count;)
    {
      if (!s_wiimote_pool[i].wiimote->IsConnected())
      {
        INFO_LOG(WIIMOTE, "Removing disconnected wiimote pool entry.");
        RemoveFromPool(i);
      }
      else if (IsPoolEntryExpired(&s_wiimote_pool[i]))
      {
        INFO_LOG(WIIMOTE, "Removing expired wiimote pool entry.");
        RemoveFromPool(i);
      }
      else
      {
        ++i;
      }
    }

    // Make wiimote pool LEDs dance.
    for (u32 i = 0; i < s_wiimote_pool_count; i++)
    {
      OutputReportLeds leds = {};
      leds.leds = led_value;
      s_wiimote_pool[i].wiimote->QueueReport(leds);
    }

    led_value ^= 0b1111;
  }

  // What was posted before the stop still runs, so no remote handed over is lost.
  RunManagerCommands();
}

void WiimoteScanner::PopulateDevices()
{
  PostToManager(ManagerCommand::Kind::ProcessPool);
}

// Scanner thread: a remote a backend found, handed to the manager
static void HandFoundToManager(void* user, Wiimote* wiimote, bool is_balance_board)
{
  EditKnownIds(wiimote->GetId().c_str(), nullptr);
  if (is_balance_board)
  {
    PostToManager(ManagerCommand::Kind::ConnectBalanceBoard, wiimote);
  }
  else
  {
    PostToManager(ManagerCommand::Kind::AddToPool, wiimote);
    PostToManager(ManagerCommand::Kind::ProcessPool);
  }
}

void WiimoteScanner::ThreadFunc()
{
#if defined(SKIP_WIMOTESCANNER_THREAD)
  return;
#endif
  retro_atomic_store_release_int(&s_manager_running, 1);
  sthread_t* pool_thread = sthread_create(
      [](void* self) { static_cast<WiimoteScanner*>(self)->PoolThreadFunc(); }, this);

  common_set_current_thread_name("Wiimote Scanning Thread");

  NOTICE_LOG(WIIMOTE, "Wiimote scanning thread has started.");

  // Create and destroy scanner backends here to ensure all operations stay on the same thread. The
  // HIDAPI backend on macOS has an error condition when IOHIDManagerCreate and IOHIDManagerClose
  // are called on different threads (and so reference different CFRunLoops) which can cause an
  // EXC_BAD_ACCES crash.
  Backends backends;
  backends.count = 0;
#ifdef _WIN32
  backends.backends[backends.count++] = new WiimoteScannerWindows();
#endif
#ifdef HAVE_HIDAPI
  backends.backends[backends.count++] = new WiimoteScannerHidapi();
#endif
  retro_atomic_store_release_ptr(&m_backends_published, &backends);

  // About half a second of frontend frames between looks for remotes.
  constexpr u64 SCAN_FRAMES = 30;
  while (common_flag_is_set(&m_scan_thread_running))
  {
    const u64 next_scan = frame_clock_now() + SCAN_FRAMES;
    for (;;)
    {
      const int key = frame_clock_prepare_wait();
      if (!common_flag_is_set(&m_scan_thread_running) || frame_clock_now() >= next_scan ||
          retro_atomic_exchange_int(&m_scan_requested, 0))
      {
        frame_clock_cancel_wait();
        break;
      }
      frame_clock_commit_wait(key);
    }
    if (!common_flag_is_set(&m_scan_thread_running))
      break;

    // Currently does nothing. To be removed.
    for (u32 i = 0; i < backends.count; i++)
      backends.backends[i]->Update();

    auto& system = Core::System::GetInstance();
    // We don't want any remotes in passthrough mode or running in GC mode.
    const bool core_running = Core::GetState(system) != Core::State::Uninitialized;
    if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED) || (core_running && !system.IsWii()))
    {
      continue;
    }

    // We don't want any remotes if we already connected everything we need.
    if (0 == CalculateWantedWiimotes() && 0 == CalculateWantedBB())
      continue;

    // Stop scanning if not in continuous mode.
    WiimoteScanMode scan_mode;
    for (;;)
    {
      scan_mode = static_cast<WiimoteScanMode>(retro_atomic_load_acquire_int(&m_scan_mode));
      if (scan_mode != WiimoteScanMode::SCAN_ONCE ||
          retro_atomic_cas_int(&m_scan_mode, static_cast<int>(WiimoteScanMode::SCAN_ONCE),
                               static_cast<int>(WiimoteScanMode::DO_NOT_SCAN)))
      {
        break;
      }
    }

    // When not scanning we still look for already attached devices.
    // This allows Windows, hidapi, and DolphinBar remotes to be quickly discovered.
    const bool should_perform_inquiry = scan_mode != WiimoteScanMode::DO_NOT_SCAN;

    for (u32 i = 0; i < backends.count; i++)
    {
      if (should_perform_inquiry)
        backends.backends[i]->FindNewWiimotes(HandFoundToManager, nullptr);
      else
        backends.backends[i]->FindAttachedWiimotes(HandFoundToManager, nullptr);
    }
  }

  retro_atomic_store_release_ptr(&m_backends_published, nullptr);
  for (u32 i = 0; i < backends.count; i++)
    delete backends.backends[i];

  common_join_thread(&pool_thread);
  retro_atomic_store_release_int(&s_manager_running, 0);

  NOTICE_LOG(WIIMOTE, "Wiimote scanning thread has stopped.");
}

bool Wiimote::Connect(int index)
{
  m_index = index;
  StartThread();
  return IsConnected();
}

void Wiimote::StartThread()
{
  if (m_write_thread)
    return;

  common_flag_set(&m_run_thread, true);
  // Note that the write thread starts the read thread.
  m_write_thread =
      sthread_create([](void* self) { static_cast<Wiimote*>(self)->WriteThreadFunc(); }, this);

  common_event_wait(&m_thread_ready_event);
}

void Wiimote::StopThread()
{
  if (!m_write_thread)
    return;

  common_flag_set(&m_run_thread, false);
  retro_eventcount_notify(&m_write_event);

  // Note that the write thread stops the read thread.
  common_join_thread(&m_write_thread);
}

void Wiimote::ReadThreadFunc()
{
  common_set_current_thread_name("Wiimote Read Thread");

  while (common_flag_is_set(&m_run_thread))
  {
    if (!Read())
    {
      WARN_LOG(WIIMOTE, "Wiimote::Read failed on Wiimote %d.", m_index + 1);
      common_flag_set(&m_run_thread, false);
      retro_eventcount_notify(&m_write_event);
      break;
    }
  }
}

void Wiimote::WriteThreadFunc()
{
  common_set_current_thread_name("Wiimote Write Thread");

  bool ok = ConnectInternal();

  if (!ok)
  {
    // try again a few frames later, it might take a moment to settle
    if (frame_clock_wait_until(frame_clock_now() + 6, &m_run_thread.val))
      ok = ConnectInternal();
  }

  common_event_set(&m_thread_ready_event);

  if (!ok)
  {
    return;
  }

  sthread_t* read_thread =
      sthread_create([](void* self) { static_cast<Wiimote*>(self)->ReadThreadFunc(); }, this);

  // Windows and also the DolphinBar require performing a write
  //  to detect disconnections in a timely manner
  // If we haven't written a report in some time, attempt a rumble-off report.
  // This also has a minor benefit of preventing rumble from being stuck on.
  // About a second of frontend frames. The pool manager pokes this thread every few frames,
  // so it notices the time passing without a timed wait.
  constexpr u64 WRITE_TEST_FRAMES = 60;

  u64 last_write_frame = frame_clock_now();

  while (common_flag_is_set(&m_run_thread))
  {
    bool write_success = false;

    if (IsWriteDue())
    {
      // Send a normal report.
      WriteRecord record;
      retro_spsc_read(&m_write_reports, &record, sizeof(record));
      write_success = Write(record);
    }
    else if (frame_clock_now() - last_write_frame >= WRITE_TEST_FRAMES)
    {
      // We haven't written in a while, test a write so we can check for a disconnect.
      DEBUG_LOG(WIIMOTE, "Sending periodic write test for Wiimote %d.", m_index + 1);
      const u8 rumble_off[] = {WR_SET_REPORT | BT_OUTPUT, u8(OutputReportID::Rumble), 0x00};

      write_success = IOWrite(std::data(rumble_off), std::size(rumble_off)) > 0;
    }
    else
    {
      // Nothing to do. Wait for a report or a poke.
      const int key = retro_eventcount_prepare_wait(&m_write_event);
      if (IsWriteDue() || !common_flag_is_set(&m_run_thread))
        retro_eventcount_cancel_wait(&m_write_event);
      else
        retro_eventcount_commit_wait(&m_write_event, key);
      continue;
    }

    last_write_frame = frame_clock_now();

    if (!write_success)
    {
      WARN_LOG(WIIMOTE, "Wiimote::Write failed on Wiimote %d.", m_index + 1);
      common_flag_set(&m_run_thread, false);
      break;
    }
  }

  IOWakeup();
  common_join_thread(&read_thread);

  NOTICE_LOG(WIIMOTE, "Disconnecting Wiimote %d.", m_index + 1);
  DisconnectInternal();
}

void Wiimote::RefreshConfig()
{
  m_speaker_enabled_in_dolphin_config = config_get_bool(&MAIN_WIIMOTE_ENABLE_SPEAKER);
  m_balance_board_dump_port = config_get_int(&MAIN_BB_DUMP_PORT);
}

// Manager only.
// On success *wm is taken, left null unless the CPU thread had gone, which leaves it to the caller.
static bool TryToConnectWiimoteToSlot(Wiimote** wm_slot, unsigned int i)
{
  Wiimote* const wm = *wm_slot;
  if (config_get_int(&WIIMOTE_SOURCES[i]) != WIIMOTE_SOURCE_REAL || GetWiimote(i))
    return false;

  if (!wm->Connect(i))
  {
    ERROR_LOG(WIIMOTE, "Failed to connect real wiimote.");
    return false;
  }

  wm->Prepare();

  // Set LEDs.
  OutputReportLeds led_report = {};
  led_report.leds = u8(1 << (i % WIIMOTE_BALANCE_BOARD));
  wm->QueueReport(led_report);

  SlotChange change{i, wm};
  Core::RunOnCPUThread(Core::System::GetInstance(), PutInSlotOnCPU, &change);
  // still here when the CPU thread had gone and dropped the job
  *wm_slot = change.wiimote;

  NOTICE_LOG(WIIMOTE, "Connected real wiimote to slot %u.", i + 1);

  return true;
}

// Takes wm
static void TryToConnectBalanceBoard(Wiimote* wm)
{
  if (!TryToConnectWiimoteToSlot(&wm, WIIMOTE_BALANCE_BOARD))
    NOTICE_LOG(WIIMOTE, "No open slot for real balance board.");
  delete wm;
}

// Manager only.
static void HandleWiimoteDisconnect(int index)
{
  // The Wii Remote object must exist through the call to UpdateSource
  // to prevent the emulated Bluetooth from having a dangling pointer to it.
  SlotChange change{static_cast<unsigned int>(index), nullptr};
  Core::RunOnCPUThread(Core::System::GetInstance(), TakeFromSlotOnCPU, &change);
  delete change.wiimote;
}

// This is called from the GUI thread
void Refresh()
{
  if (!config_get_bool(&MAIN_WIIMOTE_CONTINUOUS_SCANNING))
    s_wiimote_scanner.SetScanMode(WiimoteScanMode::SCAN_ONCE);
}

bool IsValidDeviceName(std::string_view name)
{
  return IsWiimoteName(name) || IsBalanceBoardName(name);
}

bool IsWiimoteName(std::string_view name)
{
  // Wii software similarly checks just the start of the name.
  return name.starts_with("Nintendo RVL-CNT");
}

bool IsBalanceBoardName(std::string_view name)
{
  // Wii software similarly checks just the start of the name.
  return name.starts_with("Nintendo RVL-WBC");
}

// This is called from the scanner backends (currently on the scanner thread).
bool IsNewWiimote(const std::string& identifier)
{
  quiesce_enter(&s_known_ids_quiesce);
  const auto* known = static_cast<const KnownIds*>(retro_atomic_load_acquire_ptr(&s_known_ids));
  const bool is_new = !known || !KnownIdsHas(known, identifier.c_str());
  quiesce_exit(&s_known_ids_quiesce);
  return is_new;
}

bool IsKnownDeviceId(const usb_device_id_t& device_info)
{
  return device_info.vid == 0x057e && (device_info.pid == 0x0306 || device_info.pid == 0x0330);
}

}  // namespace WiimoteReal

void wiimote_real_init(void)
{
  using namespace WiimoteReal;
  if (!s_real_wiimotes_initialized)
  {
    s_wiimote_scanner.StartThread();
  }

  if (config_get_bool(&MAIN_WIIMOTE_CONTINUOUS_SCANNING))
    s_wiimote_scanner.SetScanMode(WiimoteScanMode::CONTINUOUSLY_SCAN);
  else
    s_wiimote_scanner.SetScanMode(WiimoteScanMode::DO_NOT_SCAN);

  if (s_real_wiimotes_initialized)
    return;

  NOTICE_LOG(WIIMOTE, "WiimoteReal::Initialize");

  s_real_wiimotes_initialized = true;
}

void wiimote_real_stop(void)
{
  using namespace WiimoteReal;
  PostToManager(ManagerCommand::Kind::EmuStop);
}

void wiimote_real_shutdown(void)
{
  using namespace WiimoteReal;
  s_real_wiimotes_initialized = false;
  s_wiimote_scanner.StopThread();

  NOTICE_LOG(WIIMOTE, "WiimoteReal::Shutdown");

  // The manager has stopped, so this thread now owns the slots and the pool.
  for (unsigned int i = 0; i < MAX_BBMOTES; ++i)
    HandleWiimoteDisconnect(i);

  // Empty the pool.
  while (s_wiimote_pool_count)
    RemoveFromPool(s_wiimote_pool_count - 1);

  // Commands nobody will run now.
  for (mpsc_stack_node_t* node = mpsc_stack_drain(&s_manager_commands); node;)
  {
    auto* command = reinterpret_cast<ManagerCommand*>(node);
    node = node->next;
    delete command->wiimote;
    delete command;
  }
}

void wiimote_real_resume(void)
{
  using namespace WiimoteReal;
  PostToManager(ManagerCommand::Kind::EmuResume);
}

void wiimote_real_pause(void)
{
  using namespace WiimoteReal;
  PostToManager(ManagerCommand::Kind::EmuPause);
}

void wiimote_real_source_changed(unsigned index)
{
  using namespace WiimoteReal;
  PostToManager(ManagerCommand::Kind::SourceChange, {}, index);
}

hid_source_t* wiimote_real_hid_source(unsigned index)
{
  return WiimoteReal::GetWiimote(index);
}
