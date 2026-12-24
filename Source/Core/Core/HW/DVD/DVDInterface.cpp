// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DVD/DVDInterface.h"

#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "AudioCommon/FieldAudio.h"

#include "Common/Align.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDMath.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/StreamADPCM.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/DI/DiDevice.h"
#include "Core/IOS/IosKernel.h"
#include "Core/System.h"

#include "DiscIO/Blob.h"
#include "DiscIO/DiscUtils.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeWii.h"


// The minimum time it takes for the DVD drive to process a command (in microseconds)
constexpr u64 MINIMUM_COMMAND_LATENCY_US = 300;

// The time it takes for a read command to start (in microseconds)
constexpr u64 READ_COMMAND_LATENCY_US = 600;

// The size of the streaming buffer.
constexpr u64 STREAMING_BUFFER_SIZE = 1024 * 1024;

// A single DVD disc sector
constexpr u64 DVD_SECTOR_SIZE = 0x800;

// The minimum amount that a drive will read
constexpr u64 DVD_ECC_BLOCK_SIZE = 16 * DVD_SECTOR_SIZE;

// Rate the drive can transfer data to main memory, given the data
// is already buffered. Measured in bytes per second.
constexpr u64 BUFFER_TRANSFER_RATE = 32 * 1024 * 1024;

namespace DVD
{
// internal hardware addresses
constexpr u32 DI_STATUS_REGISTER = 0x00;
constexpr u32 DI_COVER_REGISTER = 0x04;
constexpr u32 DI_COMMAND_0 = 0x08;
constexpr u32 DI_COMMAND_1 = 0x0C;
constexpr u32 DI_COMMAND_2 = 0x10;
constexpr u32 DI_DMA_ADDRESS_REGISTER = 0x14;
constexpr u32 DI_DMA_LENGTH_REGISTER = 0x18;
constexpr u32 DI_DMA_CONTROL_REGISTER = 0x1C;
constexpr u32 DI_IMMEDIATE_DATA_BUFFER = 0x20;
constexpr u32 DI_CONFIG_REGISTER = 0x24;
}  // namespace DVD

using namespace DVD;

static size_t dvdi_process_dtk_samples(dvd_interface_t* dvdi, s16* target_samples,
                                       size_t target_block_count, const u8* audio_data,
                                       size_t audio_size);
static u32 dvdi_advance_dtk(dvd_interface_t* dvdi, u32 maximum_blocks, u32* blocks_to_process);
static void dvdi_dtk_streaming_callback(dvd_interface_t* dvdi, dvd_interrupt_t interrupt_type,
                                        const u8* audio_data, size_t audio_size, s64 cycles_late);
static void dvdi_auto_change_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate);
static void dvdi_eject_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate);
static void dvdi_insert_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate);
static void dvdi_set_lid_open(dvd_interface_t* dvdi);
static void dvdi_update_interrupts(dvd_interface_t* dvdi);
static void dvdi_generate_di_interrupt(dvd_interface_t* dvdi, dvd_interrupt_t dvd_interrupt);
static bool dvdi_check_read_preconditions(dvd_interface_t* dvdi);
static bool dvdi_execute_read_command(dvd_interface_t* dvdi, u64 dvd_offset, u32 output_address,
                                      u32 dvd_length, u32 output_length,
                                      const DiscIO::Partition& partition, dvd_reply_t reply_type,
                                      dvd_interrupt_t* interrupt_type);
static void dvdi_finish_executing_command_callback(Core::System& system, u64 userdata,
                                                   s64 cycles_late);
static void dvdi_schedule_reads(dvd_interface_t* dvdi, u64 offset, u32 length,
                                const DiscIO::Partition& partition, u32 output_address,
                                dvd_reply_t reply_type);

void dvdi_construct(dvd_interface_t* dvdi, Core::System* system)
{
  dvdi->DISR.Hex = 0;
  dvdi->DICVR.Hex = 0;
  dvdi->DICMDBUF[0] = 0;
  dvdi->DICMDBUF[1] = 0;
  dvdi->DICMDBUF[2] = 0;
  dvdi->DIMAR = 0;
  dvdi->DILENGTH = 0;
  dvdi->DICR.Hex = 0;
  dvdi->DIIMMBUF = 0;
  dvdi->DICFG.Hex = 0;
  stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
  dvdi->stream = false;
  dvdi->stop_at_track_end = false;
  dvdi->audio_position = 0;
  dvdi->current_start = 0;
  dvdi->current_length = 0;
  dvdi->next_start = 0;
  dvdi->next_length = 0;
  dvdi->pending_blocks = 0;
  dvdi->enable_dtk = false;
  dvdi->dtk_buffer_length = 0;
  dvdi->drive_state = DriveState::Ready;
  dvdi->error_code = DriveError::None;
  dvdi->disc_end_offset = 0;
  dvdi->read_buffer_start_time = 0;
  dvdi->read_buffer_end_time = 0;
  dvdi->read_buffer_start_offset = 0;
  dvdi->read_buffer_end_offset = 0;
  path_list_init(&dvdi->disc_path_to_insert);
  path_list_init(&dvdi->auto_disc_change_paths);
  dvdi->auto_disc_change_index = 0;
  dvdi->event_finish_executing_command = NULL;
  dvdi->event_auto_change_disc = NULL;
  dvdi->event_eject_disc = NULL;
  dvdi->event_insert_disc = NULL;
  dvdi->system = system;
}

void dvdi_destroy(dvd_interface_t* dvdi)
{
  path_list_free(&dvdi->disc_path_to_insert);
  path_list_free(&dvdi->auto_disc_change_paths);
}

static u64 PackFinishExecutingCommandUserdata(dvd_reply_t reply_type,
                                              dvd_interrupt_t interrupt_type);

void dvdi_do_state(dvd_interface_t* dvdi, pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, dvdi->DISR);
  POINTER_WRAP_DO(p, dvdi->DICVR);
  pointer_wrap_do(p, dvdi->DICMDBUF, sizeof(dvdi->DICMDBUF));
  POINTER_WRAP_DO(p, dvdi->DIMAR);
  POINTER_WRAP_DO(p, dvdi->DILENGTH);
  POINTER_WRAP_DO(p, dvdi->DICR);
  POINTER_WRAP_DO(p, dvdi->DIIMMBUF);
  POINTER_WRAP_DO(p, dvdi->DICFG);

  pointer_wrap_do_bool(p, &dvdi->stream);
  pointer_wrap_do_bool(p, &dvdi->stop_at_track_end);
  POINTER_WRAP_DO(p, dvdi->audio_position);
  POINTER_WRAP_DO(p, dvdi->current_start);
  POINTER_WRAP_DO(p, dvdi->current_length);
  POINTER_WRAP_DO(p, dvdi->next_start);
  POINTER_WRAP_DO(p, dvdi->next_length);
  POINTER_WRAP_DO(p, dvdi->pending_blocks);
  pointer_wrap_do_bool(p, &dvdi->enable_dtk);
  POINTER_WRAP_DO(p, dvdi->dtk_buffer_length);

  POINTER_WRAP_DO(p, dvdi->drive_state);
  POINTER_WRAP_DO(p, dvdi->error_code);

  POINTER_WRAP_DO(p, dvdi->read_buffer_start_time);
  POINTER_WRAP_DO(p, dvdi->read_buffer_end_time);
  POINTER_WRAP_DO(p, dvdi->read_buffer_start_offset);
  POINTER_WRAP_DO(p, dvdi->read_buffer_end_offset);

  // As a string was: its length, then its characters.
  if (pointer_wrap_is_read(p))
  {
    u32 path_length = 0;
    const u8* const path = pointer_wrap_do_external(p, &path_length);
    path_list_clear(&dvdi->disc_path_to_insert);
    if (pointer_wrap_is_read(p) && path_length)
    {
      path_list_add_len(&dvdi->disc_path_to_insert, reinterpret_cast<const char*>(path),
                        path_length);
    }
  }
  else
  {
    const char* const path =
        dvdi->disc_path_to_insert.count ? path_list_get(&dvdi->disc_path_to_insert, 0) : "";
    u32 path_length = static_cast<u32>(std::strlen(path));
    POINTER_WRAP_DO(p, path_length);
    // Only read from when writing or measuring
    pointer_wrap_do(p, const_cast<char*>(path), path_length);
  }

  dvdt_do_state(&dvdi->system->GetDVDThread(), p);

  POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histl1);
  POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histl2);
  POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histr1);
  POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histr2);

  if (dvdi->system->IsTriforce())
  {
    AMMediaboard::DoState(p);
    pointer_wrap_do_marker(p, "AMMediaboard");
  }
}

static size_t dvdi_process_dtk_samples(dvd_interface_t* dvdi, s16* target_samples,
                                       size_t target_block_count, const u8* audio_data,
                                       size_t audio_size)
{
  const size_t block_count_to_process =
      std::min(target_block_count, audio_size / STREAM_ADPCM_ONE_BLOCK_SIZE);
  size_t samples_processed = 0;
  size_t bytes_processed = 0;
  for (size_t i = 0; i < block_count_to_process; ++i)
  {
    stream_adpcm_decode_block(&dvdi->adpcm_decoder, &target_samples[samples_processed * 2],
                              &audio_data[bytes_processed]);
    for (size_t j = 0; j < STREAM_ADPCM_SAMPLES_PER_BLOCK * 2; ++j)
    {
      // TODO: Fix the mixer so it can accept non-byte-swapped samples.
      s16* sample = &target_samples[samples_processed * 2 + j];
      *sample = common_swap16(*sample);
    }
    samples_processed += STREAM_ADPCM_SAMPLES_PER_BLOCK;
    bytes_processed += STREAM_ADPCM_ONE_BLOCK_SIZE;
  }
  return block_count_to_process;
}

static u32 dvdi_advance_dtk(dvd_interface_t* dvdi, u32 maximum_blocks, u32* blocks_to_process)
{
  u32 bytes_to_process = 0;
  *blocks_to_process = 0;
  while (*blocks_to_process < maximum_blocks)
  {
    if (dvdi->audio_position >= dvdi->current_start + dvdi->current_length)
    {
      DEBUG_LOG(DVDINTERFACE,
                "AdvanceDTK: NextStart=%08" PRIx64 ", NextLength=%08x, "
                "CurrentStart=%08" PRIx64 ", CurrentLength=%08x, AudioPos=%08" PRIx64,
                (u64)dvdi->next_start, dvdi->next_length, (u64)dvdi->current_start,
                dvdi->current_length, (u64)dvdi->audio_position);

      dvdi->audio_position = dvdi->next_start;
      dvdi->current_start = dvdi->next_start;
      dvdi->current_length = dvdi->next_length;

      if (dvdi->stop_at_track_end)
      {
        dvdi->stop_at_track_end = false;
        dvdi->stream = false;
        break;
      }

      stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
    }

    dvdi->audio_position += STREAM_ADPCM_ONE_BLOCK_SIZE;
    bytes_to_process += STREAM_ADPCM_ONE_BLOCK_SIZE;
    *blocks_to_process += 1;
  }

  return bytes_to_process;
}

static void dvdi_dtk_streaming_callback(dvd_interface_t* dvdi, dvd_interrupt_t interrupt_type,
                                        const u8* audio_data, size_t audio_size, s64 cycles_late)
{
  const audio_interface_t* const ai = &dvdi->system->GetAudioInterface();

  // Actual games always set this to 48 KHz
  // but let's make sure to use GetAISSampleRateDivisor()
  // just in case it changes to 32 KHz
  const bool sample_rate_32khz = ai_ais_is_32khz(ai);
  const u32 sample_rate_divisor = ai_ais_sample_rate_divisor(ai);

  // Determine which audio data to read next.

  // 3.5 ms of samples
  constexpr u32 MAX_POSSIBLE_BLOCKS = 6;
  constexpr u32 MAX_POSSIBLE_SAMPLES = MAX_POSSIBLE_BLOCKS * STREAM_ADPCM_SAMPLES_PER_BLOCK;
  const u32 maximum_blocks = sample_rate_32khz ? 4 : 6;
  u64 read_offset = 0;
  u32 read_length = 0;

  if (interrupt_type == DVD_INTERRUPT_TRANSFER_COMPLETE)
  {
    // Send audio to the mixer.
    s16 temp_pcm[MAX_POSSIBLE_SAMPLES * 2] = {};
    ASSERT(dvdi->pending_blocks <= MAX_POSSIBLE_BLOCKS);
    const u32 pending_blocks = std::min(dvdi->pending_blocks, MAX_POSSIBLE_BLOCKS);
    dvdi_process_dtk_samples(dvdi, temp_pcm, pending_blocks, audio_data, audio_size);

    field_audio_mix_be_rl(FIELD_AUDIO_STREAM, temp_pcm,
                          pending_blocks * STREAM_ADPCM_SAMPLES_PER_BLOCK);

    if (dvdi->stream && ai_is_playing(ai))
    {
      read_offset = dvdi->audio_position;
      read_length = dvdi_advance_dtk(dvdi, maximum_blocks, &dvdi->pending_blocks);
    }
    else
    {
      read_length = 0;
      dvdi->pending_blocks = maximum_blocks;
    }
  }
  else
  {
    read_length = 0;
    dvdi->pending_blocks = maximum_blocks;
  }

  // Read the next chunk of audio data asynchronously.
  s64 ticks_to_dtk = st_ticks_per_second(&dvdi->system->GetSystemTimers()) *
                     s64(dvdi->pending_blocks) * STREAM_ADPCM_SAMPLES_PER_BLOCK *
                     sample_rate_divisor / FIELD_AUDIO_RATE_DIVIDEND;
  ticks_to_dtk -= cycles_late;
  if (read_length > 0)
  {
    dvdt_start_read(&dvdi->system->GetDVDThread(), read_offset, read_length, DiscIO::PARTITION_NONE,
                    DVD_REPLY_DTK, ticks_to_dtk);
  }
  else
  {
    // There's nothing to read, so using DVDThread is unnecessary.
    u64 userdata =
        PackFinishExecutingCommandUserdata(DVD_REPLY_DTK, DVD_INTERRUPT_TRANSFER_COMPLETE);
    ct_schedule_event(&dvdi->system->GetCoreTiming(), ticks_to_dtk,
                      dvdi->event_finish_executing_command, userdata, CT_FROM_CPU);
  }
}

void dvdi_init(dvd_interface_t* dvdi)
{
  ASSERT(!dvdi_is_disc_inside(dvdi));

  dvdt_start(&dvdi->system->GetDVDThread());

  dvdi->DISR.Hex = 0;
  dvdi->DICVR.Hex = 1;  // Disc Channel relies on cover being open when no disc is inserted
  dvdi->DICMDBUF[0] = 0;
  dvdi->DICMDBUF[1] = 0;
  dvdi->DICMDBUF[2] = 0;
  dvdi->DIMAR = 0;
  dvdi->DILENGTH = 0;
  dvdi->DICR.Hex = 0;
  dvdi->DIIMMBUF = 0;
  dvdi->DICFG.Hex = 0;
  dvdi->DICFG.CONFIG = 1;  // Disable bootrom descrambler

  dvdi_reset_drive(dvdi, false);

  auto& core_timing = dvdi->system->GetCoreTiming();
  dvdi->event_auto_change_disc =
      ct_register_event(&core_timing, "AutoChangeDisc", dvdi_auto_change_disc_callback);
  dvdi->event_eject_disc = ct_register_event(&core_timing, "EjectDisc", dvdi_eject_disc_callback);
  dvdi->event_insert_disc =
      ct_register_event(&core_timing, "InsertDisc", dvdi_insert_disc_callback);

  dvdi->event_finish_executing_command = ct_register_event(&core_timing, "FinishExecutingCommand",
                                                           dvdi_finish_executing_command_callback);

  u64 userdata = PackFinishExecutingCommandUserdata(DVD_REPLY_DTK, DVD_INTERRUPT_TRANSFER_COMPLETE);
  ct_schedule_event(&core_timing, 0, dvdi->event_finish_executing_command, userdata, CT_FROM_CPU);

  if (dvdi->system->IsTriforce())
  {
    AMMediaboard::Init();

    // The Triforce IPL expects the cover to be closed
    dvdi->DICVR.Hex = 0;
    // The Triforce IPL checks this bit to set the physical memory to
    // either 50MB(unset) or 24MB(set)
    dvdi->DICFG.Hex |= 8;
  }
}

// Resets state on the MN102 chip in the drive itself, but not the DI registers exposed on the
// emulated device, or any inserted disc.
void dvdi_reset_drive(dvd_interface_t* dvdi, bool spinup)
{
  dvdi->stream = false;
  dvdi->stop_at_track_end = false;
  dvdi->audio_position = 0;
  dvdi->next_start = 0;
  dvdi->next_length = 0;
  dvdi->current_start = 0;
  dvdi->current_length = 0;
  dvdi->pending_blocks = 0;
  dvdi->enable_dtk = false;
  dvdi->dtk_buffer_length = 0;

  if (!dvdi_is_disc_inside(dvdi))
  {
    // CoverOpened is used when the cover is open;
    // NoMediumPresent is used when the cover is closed but there is no disc.
    // On the Wii, this can only happen if something other than a DVD is inserted into the disc
    // drive (for instance, an audio CD) and only after it attempts to read it.  Otherwise, it will
    // report the cover as opened.
    dvdi_set_drive_state(dvdi, DriveState::CoverOpened);
  }
  else if (!spinup)
  {
    // Wii hardware tests indicate that this is used when ejecting and inserting a new disc, or
    // performing a reset without spin-up.
    dvdi_set_drive_state(dvdi, DriveState::DiscChangeDetected);
  }
  else
  {
    dvdi_set_drive_state(dvdi, DriveState::DiscIdNotRead);
  }

  dvdi_set_drive_error(dvdi, DriveError::None);

  // The buffer is empty at start
  dvdi->read_buffer_start_offset = 0;
  dvdi->read_buffer_end_offset = 0;
  dvdi->read_buffer_start_time = 0;
  dvdi->read_buffer_end_time = 0;
}

void dvdi_shutdown(dvd_interface_t* dvdi)
{
  dvdt_stop(&dvdi->system->GetDVDThread());

  if (dvdi->system->IsTriforce())
  {
    AMMediaboard::Shutdown();
  }
}

static u64 GetDiscEndOffset(const DiscIO::VolumeDisc& disc)
{
  u64 size = disc.GetDataSize();

  if (disc.GetDataSizeType() == DiscIO::DataSizeType::Accurate)
  {
    if (size == DiscIO::MINI_DVD_SIZE)
      return DiscIO::MINI_DVD_SIZE;
  }
  else
  {
    size = DiscIO::GetBiggestReferencedOffset(disc);
  }

  const bool should_be_mini_dvd =
      disc.GetVolumeType() == DISC_PLATFORM_GAMECUBE_DISC || disc.IsDatelDisc();

  // We always return standard DVD sizes here, not DVD-R sizes.
  // RVT-R (devkit) consoles can't read the extra megabytes there are on RVT-R (DVD-R) discs.
  if (should_be_mini_dvd && size <= DiscIO::MINI_DVD_SIZE)
    return DiscIO::MINI_DVD_SIZE;
  else if (size <= DiscIO::SL_DVD_R_SIZE)
    return DiscIO::SL_DVD_SIZE;
  else
    return DiscIO::DL_DVD_SIZE;
}

void dvdi_set_disc(dvd_interface_t* dvdi, DiscIO::VolumeDisc* disc,
                   const path_list_t* auto_disc_change_paths)
{
  bool had_disc = dvdi_is_disc_inside(dvdi);
  bool has_disc = disc != NULL;

  if (has_disc)
  {
    dvdi->disc_end_offset = GetDiscEndOffset(*disc);
    if (disc->GetDataSizeType() != DiscIO::DataSizeType::Accurate)
      WARN_LOG(DVDINTERFACE, "Unknown disc size, guessing %" PRIu64 " bytes",
               (u64)dvdi->disc_end_offset);

    const DiscIO::BlobReader& blob = disc->GetBlobReader();

    // DirectoryBlobs may end up larger than a real physical Wii disc, which triggers Error #001.
    // In those cases we manually make the check succeed to avoid problems.
    const bool should_fake_error_001 =
        dvdi->system->IsWii() && blob.GetBlobType() == DiscIO::BlobType::DIRECTORY;
    config_set_bool(CONFIG_LAYER_CURRENT_RUN, &SESSION_SHOULD_FAKE_ERROR_001,
                    should_fake_error_001);

    if (!blob.HasFastRandomAccessInBlock() && blob.GetBlockSize() > 0x200000)
    {
      Core::DisplayMessage("You are running a disc image with a very large block size.");
      Core::DisplayMessage("This will likely lead to performance problems.");
      Core::DisplayMessage("You can use Dolphin's convert feature to reduce the block size.");
    }
  }

  if (auto_disc_change_paths)
  {
    ASSERT_MSG(DISCIO, auto_disc_change_paths->count != 1,
               "Cannot automatically change between one disc");

    path_list_copy(&dvdi->auto_disc_change_paths, auto_disc_change_paths);
    dvdi->auto_disc_change_index = 0;
  }

  // Assume that inserting a disc requires having an empty disc before
  if (had_disc != has_disc)
    ExpansionInterface::g_rtc_flags |= static_cast<u32>(ExpansionInterface::RTCFlag::DiscChanged);

  dvdt_set_disc(&dvdi->system->GetDVDThread(), disc);
  dvdi_set_lid_open(dvdi);

  dvdi_reset_drive(dvdi, false);
}

bool dvdi_is_disc_inside(const dvd_interface_t* dvdi)
{
  return dvdt_has_disc(&dvdi->system->GetDVDThread());
}

static void dvdi_auto_change_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate)
{
  dvdi_auto_change_disc(&system.GetDVDInterface());
}

static void dvdi_eject_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate)
{
  dvdi_set_disc(&system.GetDVDInterface(), NULL, NULL);
}

static void dvdi_insert_disc_callback(Core::System& system, u64 userdata, s64 cyclesLate)
{
  dvd_interface_t* const di = &system.GetDVDInterface();
  DiscIO::VolumeDisc* new_disc =
      di->disc_path_to_insert.count ?
          DiscIO::CreateDiscForCore(path_list_get(&di->disc_path_to_insert, 0)) :
          NULL;

  if (new_disc)
  {
    dvdi_set_disc(di, new_disc, NULL);
  }
  else
  {
    PanicAlert("The disc that was about to be inserted couldn't be found.");
  }

  path_list_clear(&di->disc_path_to_insert);
}

// Must only be called on the CPU thread
void dvdi_eject_disc(dvd_interface_t* dvdi, EjectCause cause)
{
  ct_schedule_event(&dvdi->system->GetCoreTiming(), 0, dvdi->event_eject_disc, 0, CT_FROM_CPU);
  if (cause == EjectCause::User)
    ExpansionInterface::g_rtc_flags |= static_cast<u32>(ExpansionInterface::RTCFlag::EjectButton);
}

// Must only be called on the CPU thread
void dvdi_change_disc(dvd_interface_t* dvdi, const char* new_path)
{
  if (dvdi->disc_path_to_insert.count)
  {
    PanicAlert("A disc is already about to be inserted.");
    return;
  }

  dvdi_eject_disc(dvdi, EjectCause::User);

  path_list_add(&dvdi->disc_path_to_insert, new_path);
  ct_schedule_event(&dvdi->system->GetCoreTiming(),
                    st_ticks_per_second(&dvdi->system->GetSystemTimers()), dvdi->event_insert_disc,
                    0, CT_FROM_CPU);

  const int index = path_list_find(&dvdi->auto_disc_change_paths, new_path);
  if (index >= 0)
  {
    dvdi->auto_disc_change_index = static_cast<unsigned>(index);
    return;
  }

  path_list_clear(&dvdi->auto_disc_change_paths);
}

// Must only be called on the CPU thread
bool dvdi_auto_change_disc(dvd_interface_t* dvdi)
{
  if (!dvdi->auto_disc_change_paths.count)
    return false;

  dvdi->auto_disc_change_index =
      (dvdi->auto_disc_change_index + 1) % dvdi->auto_disc_change_paths.count;
  dvdi_change_disc(dvdi,
                   path_list_get(&dvdi->auto_disc_change_paths, dvdi->auto_disc_change_index));
  return true;
}

static void dvdi_set_lid_open(dvd_interface_t* dvdi)
{
  const u32 old_value = dvdi->DICVR.CVR;
  dvdi->DICVR.CVR = dvdi_is_disc_inside(dvdi) ? 0 : 1;
  if (dvdi->DICVR.CVR != old_value)
    dvdi_generate_di_interrupt(dvdi, DVD_INTERRUPT_COVER);
}

bool dvdi_update_running_game_metadata(dvd_interface_t* dvdi, const u64* title_id)
{
  auto& dvd_thread = dvdi->system->GetDVDThread();

  if (!dvdt_has_disc(&dvd_thread))
    return false;

  return dvdt_update_running_game_metadata(&dvd_thread,
                                           DiscIO::Partition(ios_di_current_partition()), title_id);
}

static void dvdi_status_write(Core::System* system, uintptr_t, u32, u32 val)
{
  dvd_interface_t* const di = &system->GetDVDInterface();
  const UDISR tmp_status_reg(val);

  di->DISR.DEINTMASK = tmp_status_reg.DEINTMASK;
  di->DISR.TCINTMASK = tmp_status_reg.TCINTMASK;
  di->DISR.BRKINTMASK = tmp_status_reg.BRKINTMASK;
  di->DISR.BREAK = tmp_status_reg.BREAK;

  if (tmp_status_reg.DEINT)
    di->DISR.DEINT = 0;

  if (tmp_status_reg.TCINT)
    di->DISR.TCINT = 0;

  if (tmp_status_reg.BRKINT)
    di->DISR.BRKINT = 0;

  if (di->DISR.BREAK)
  {
    DEBUG_ASSERT(false);
  }

  dvdi_update_interrupts(di);
}

static void dvdi_cover_write(Core::System* system, uintptr_t, u32, u32 val)
{
  dvd_interface_t* const di = &system->GetDVDInterface();
  const UDICVR tmp_cover_reg(val);

  di->DICVR.CVRINTMASK = tmp_cover_reg.CVRINTMASK;

  if (tmp_cover_reg.CVRINT)
    di->DICVR.CVRINT = 0;

  dvdi_update_interrupts(di);
}

static void dvdi_dma_control_write(Core::System* system, uintptr_t, u32, u32 val)
{
  dvd_interface_t* const di = &system->GetDVDInterface();
  di->DICR.Hex = val & 7;
  if (di->DICR.TSTART)
  {
    dvdi_execute_command(di, DVD_REPLY_INTERRUPT);
  }
}

void dvdi_register_mmio(dvd_interface_t* dvdi, mmio_mapping_t* mmio, u32 base, bool is_wii)
{
  mmio_register32(mmio, base | DI_STATUS_REGISTER, mmio_direct_read32(&dvdi->DISR.Hex, 0xFFFFFFFF),
                  mmio_complex_write32(dvdi_status_write, 0));

  mmio_register32(mmio, base | DI_COVER_REGISTER, mmio_direct_read32(&dvdi->DICVR.Hex, 0xFFFFFFFF),
                  mmio_complex_write32(dvdi_cover_write, 0));

  // Command registers, which have no special logic
  mmio_register32(mmio, base | DI_COMMAND_0, mmio_direct_read32(&dvdi->DICMDBUF[0], 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DICMDBUF[0], 0xFFFFFFFF));
  mmio_register32(mmio, base | DI_COMMAND_1, mmio_direct_read32(&dvdi->DICMDBUF[1], 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DICMDBUF[1], 0xFFFFFFFF));
  mmio_register32(mmio, base | DI_COMMAND_2, mmio_direct_read32(&dvdi->DICMDBUF[2], 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DICMDBUF[2], 0xFFFFFFFF));

  // DMA related registers. Mostly direct accesses (+ masking for writes to
  // handle things like address alignment) and complex write on the DMA
  // control register that will trigger the DMA.

  // The DMA address register masks away the top and bottom bits on GameCube, but only the top bits
  // on Wii (which can be observed by reading back the register; this difference probably exists due
  // to the existence of MEM2). The behavior of GameCube mode on a Wii (via MIOS/booting form the
  // system menu) has not been tested yet. Note that RegisterMMIO does not get re-called when
  // switching to GameCube mode; we handle this difference by applying the masking when using the
  // GameCube's DI MMIO address (0x0C006000) but not applying it when using the Wii's DI MMIO
  // address (0x0D006000), although we allow writes to both of these addresses if Dolphin was
  // started in Wii mode. (Also, normally in Wii mode the DI MMIOs are only written by the
  // IOS /dev/di module, but we *do* emulate /dev/di writing the DI MMIOs.)
  mmio_register32(mmio, base | DI_DMA_ADDRESS_REGISTER,
                  mmio_direct_read32(&dvdi->DIMAR, 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DIMAR, is_wii ? ~0x1F : ~0xFC00001F));
  mmio_register32(mmio, base | DI_DMA_LENGTH_REGISTER,
                  mmio_direct_read32(&dvdi->DILENGTH, 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DILENGTH, ~0x1F));
  mmio_register32(mmio, base | DI_DMA_CONTROL_REGISTER,
                  mmio_direct_read32(&dvdi->DICR.Hex, 0xFFFFFFFF),
                  mmio_complex_write32(dvdi_dma_control_write, 0));

  mmio_register32(mmio, base | DI_IMMEDIATE_DATA_BUFFER,
                  mmio_direct_read32(&dvdi->DIIMMBUF, 0xFFFFFFFF),
                  mmio_direct_write32(&dvdi->DIIMMBUF, 0xFFFFFFFF));

  // DI config register is read only.
  mmio_register32(mmio, base | DI_CONFIG_REGISTER, mmio_direct_read32(&dvdi->DICFG.Hex, 0xFFFFFFFF),
                  mmio_invalid_write32());
}

static void dvdi_update_interrupts(dvd_interface_t* dvdi)
{
  const bool set_mask = (dvdi->DISR.DEINT & dvdi->DISR.DEINTMASK) != 0 ||
                        (dvdi->DISR.TCINT & dvdi->DISR.TCINTMASK) != 0 ||
                        (dvdi->DISR.BRKINT & dvdi->DISR.BRKINTMASK) != 0 ||
                        (dvdi->DICVR.CVRINT & dvdi->DICVR.CVRINTMASK) != 0;

  pi_set_interrupt(&dvdi->system->GetProcessorInterface(), PI_INT_CAUSE_DI, set_mask);

  // Required for Summoner: A Goddess Reborn
  ct_force_exception_check(&dvdi->system->GetCoreTiming(), 50);
}

static void dvdi_generate_di_interrupt(dvd_interface_t* dvdi, dvd_interrupt_t dvd_interrupt)
{
  switch (dvd_interrupt)
  {
  case DVD_INTERRUPT_ERROR:
    dvdi->DISR.DEINT = true;
    break;
  case DVD_INTERRUPT_TRANSFER_COMPLETE:
    dvdi->DISR.TCINT = true;
    break;
  case DVD_INTERRUPT_BREAK:
    dvdi->DISR.BRKINT = true;
    break;
  case DVD_INTERRUPT_COVER:
    dvdi->DICVR.CVRINT = true;
    break;
  }

  dvdi_update_interrupts(dvdi);
}

void dvdi_set_interrupt_enabled(dvd_interface_t* dvdi, dvd_interrupt_t interrupt, bool enabled)
{
  switch (interrupt)
  {
  case DVD_INTERRUPT_ERROR:
    dvdi->DISR.DEINTMASK = enabled;
    break;
  case DVD_INTERRUPT_TRANSFER_COMPLETE:
    dvdi->DISR.TCINTMASK = enabled;
    break;
  case DVD_INTERRUPT_BREAK:
    dvdi->DISR.BRKINTMASK = enabled;
    break;
  case DVD_INTERRUPT_COVER:
    dvdi->DICVR.CVRINTMASK = enabled;
    break;
  }
}

void dvdi_clear_interrupt(dvd_interface_t* dvdi, dvd_interrupt_t interrupt)
{
  switch (interrupt)
  {
  case DVD_INTERRUPT_ERROR:
    dvdi->DISR.DEINT = false;
    break;
  case DVD_INTERRUPT_TRANSFER_COMPLETE:
    dvdi->DISR.TCINT = false;
    break;
  case DVD_INTERRUPT_BREAK:
    dvdi->DISR.BRKINT = false;
    break;
  case DVD_INTERRUPT_COVER:
    dvdi->DICVR.CVRINT = false;
    break;
  }
}

// Checks the drive state to make sure a read-like command can be performed.
// If false is returned, SetDriveError will have been called, and the caller
// should issue a DEINT interrupt.
static bool dvdi_check_read_preconditions(dvd_interface_t* dvdi)
{
  if (!dvdi_is_disc_inside(dvdi))  // Implies CoverOpened or NoMediumPresent
  {
    ERROR_LOG(DVDINTERFACE, "No disc inside.");
    dvdi_set_drive_error(dvdi, DriveError::MediumNotPresent);
    return false;
  }
  if (dvdi->drive_state == DriveState::DiscChangeDetected)
  {
    ERROR_LOG(DVDINTERFACE, "Disc changed (motor stopped).");
    dvdi_set_drive_error(dvdi, DriveError::MediumChanged);
    return false;
  }
  if (dvdi->drive_state == DriveState::MotorStopped)
  {
    ERROR_LOG(DVDINTERFACE, "Motor stopped.");
    dvdi_set_drive_error(dvdi, DriveError::MotorStopped);
    return false;
  }

  // SegaBoot doesn't read the Disc ID
  if (!dvdi->system->IsTriforce())
  {
    if (dvdi->drive_state == DriveState::DiscIdNotRead)
    {
      ERROR_LOG(DVDINTERFACE, "Disc id not read.");
      dvdi_set_drive_error(dvdi, DriveError::NoDiscID);
      return false;
    }
  }
  return true;
}

// Iff false is returned, ScheduleEvent must be used to finish executing the command
static bool dvdi_execute_read_command(dvd_interface_t* dvdi, u64 dvd_offset, u32 output_address,
                                      u32 dvd_length, u32 output_length,
                                      const DiscIO::Partition& partition, dvd_reply_t reply_type,
                                      dvd_interrupt_t* interrupt_type)
{
  if (!dvdi_check_read_preconditions(dvdi))
  {
    // Disc read fails
    *interrupt_type = DVD_INTERRUPT_ERROR;
    return false;
  }
  else
  {
    // Disc read succeeds
    *interrupt_type = DVD_INTERRUPT_TRANSFER_COMPLETE;
  }

  if (dvd_length > output_length)
  {
    WARN_LOG(DVDINTERFACE, "Detected an attempt to read more data from the DVD "
                           "than what fits inside the out buffer. Clamping.");
    dvd_length = output_length;
  }

  // Many Wii games intentionally try to read from an offset which is just past the end of a
  // regular DVD but just before the end of a DVD-R, displaying "Error #001" and failing to boot
  // if the read succeeds, so it's critical that we set the correct error code for such reads.
  // See https://wiibrew.org/wiki//dev/di#0x8D_DVDLowUnencryptedRead for details on Error #001.
  if (dvd_offset + dvd_length > dvdi->disc_end_offset)
  {
    dvdi_set_drive_error(dvdi, DriveError::BlockOOB);
    *interrupt_type = DVD_INTERRUPT_ERROR;
    return false;
  }

  dvdi_schedule_reads(dvdi, dvd_offset, dvd_length, partition, output_address, reply_type);
  return true;
}

// When the command has finished executing, callback_event_type
// will be called using CoreTiming::ScheduleEvent,
// with the userdata set to the interrupt type.
void dvdi_execute_command(dvd_interface_t* dvdi, dvd_reply_t reply_type)
{
  dvd_interrupt_t interrupt_type = DVD_INTERRUPT_TRANSFER_COMPLETE;
  bool command_handled_by_thread = false;

  if (dvdi->system->IsTriforce())
  {
    if (!AMMediaboard::ExecuteCommand(dvdi->DICMDBUF, &dvdi->DIIMMBUF, dvdi->DIMAR, dvdi->DILENGTH))
    {
      // Transfer is done
      dvdi->DICR.TSTART = 0;
      dvdi->DIMAR += dvdi->DILENGTH;
      dvdi->DILENGTH = 0;
      dvdi_generate_di_interrupt(dvdi, DVD_INTERRUPT_TRANSFER_COMPLETE);
      dvdi->error_code = DriveError::None;
      return;
    }
    // Normal read command pass on to normal handling
    dvdi->DICMDBUF[0] <<= 24;
  }

  // DVDLowRequestError needs access to the error code set by the previous command
  if (static_cast<DICommand>(dvdi->DICMDBUF[0] >> 24) != DICommand::RequestError)
    dvdi_set_drive_error(dvdi, DriveError::None);

  switch (static_cast<DICommand>(dvdi->DICMDBUF[0] >> 24))
  {
  // Used by both GC and Wii
  case DICommand::Inquiry:
  {
    // (shuffle2) Taken from my Wii
    auto& memory = dvdi->system->GetMemory();
    mem_write_u32(&memory, 0x00000002, dvdi->DIMAR);      // Revision level, device code
    mem_write_u32(&memory, 0x20060526, dvdi->DIMAR + 4);  // Release date
    mem_write_u32(&memory, 0x41000000, dvdi->DIMAR + 8);  // Version

    INFO_LOG(DVDINTERFACE, "DVDLowInquiry (Buffer %#010x, %#x)", dvdi->DIMAR, dvdi->DILENGTH);
    break;
  }
  // GC-only patched drive firmware command, used by libogc
  case DICommand::Unknown55:
    INFO_LOG(DVDINTERFACE, "SetExtension");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;

  // Wii-exclusive
  case DICommand::ReportKey:
    INFO_LOG(DVDINTERFACE, "DVDLowReportKey");
    // Does not work on retail discs/drives
    // Retail games send this command to see if they are running on real retail hw
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;

  // DMA Read from Disc. Only used through direct access on GC; direct use is prohibited by
  // IOS (which uses it internally)
  case DICommand::Read:
    switch (dvdi->DICMDBUF[0] & 0xFF)
    {
    case 0x00:  // Read Sector
    {
      const u64 dvd_offset = static_cast<u64>(dvdi->DICMDBUF[1]) << 2;

      INFO_LOG(DVDINTERFACE,
               "Read: DVDOffset=%08" PRIx64
               ", DMABuffer = %08x, SrcLength = %08x, DMALength = %08x",
               (u64)dvd_offset, dvdi->DIMAR, dvdi->DICMDBUF[2], dvdi->DILENGTH);

      if (dvdi->drive_state == DriveState::ReadyNoReadsMade)
        dvdi_set_drive_state(dvdi, DriveState::Ready);

      command_handled_by_thread = dvdi_execute_read_command(
          dvdi, dvd_offset, dvdi->DIMAR, dvdi->DICMDBUF[2], dvdi->DILENGTH, DiscIO::PARTITION_NONE,
          reply_type, &interrupt_type);
    }
    break;

    case 0x40:  // Read DiscID
      INFO_LOG(DVDINTERFACE, "Read DiscID: buffer %08x", dvdi->DIMAR);
      if (dvdi->drive_state == DriveState::DiscIdNotRead)
      {
        dvdi_set_drive_state(dvdi, DriveState::ReadyNoReadsMade);
      }
      else if (dvdi->drive_state == DriveState::ReadyNoReadsMade)
      {
        // The first disc ID reading is required before DTK can be configured.
        // If the disc ID is read again (or any other read occurs), it no longer can
        // be configured.
        dvdi_set_drive_state(dvdi, DriveState::Ready);
      }

      command_handled_by_thread =
          dvdi_execute_read_command(dvdi, 0, dvdi->DIMAR, 0x20, dvdi->DILENGTH,
                                    DiscIO::PARTITION_NONE, reply_type, &interrupt_type);
      break;

    default:
      ERROR_LOG(DVDINTERFACE, "Unknown read subcommand: %08x", dvdi->DICMDBUF[0]);
      break;
    }
    break;

  // Used by both GC and Wii
  case DICommand::Seek:
    // Currently unimplemented
    INFO_LOG(DVDINTERFACE, "Seek: offset=%09" PRIx64 " (ignoring)",
             (u64)(static_cast<u64>(dvdi->DICMDBUF[1]) << 2));
    break;

  // Wii-exclusive
  case DICommand::ReadDVDMetadata:
    switch ((dvdi->DICMDBUF[0] >> 16) & 0xFF)
    {
    case 0:
      ERROR_LOG(DVDINTERFACE, "DVDLowReadDvdPhysical");
      break;
    case 1:
      ERROR_LOG(DVDINTERFACE, "DVDLowReadDvdCopyright");
      break;
    case 2:
      ERROR_LOG(DVDINTERFACE, "DVDLowReadDvdDiscKey");
      break;
    default:
      ERROR_LOG(DVDINTERFACE, "Unknown 0xAD subcommand in %08x", dvdi->DICMDBUF[0]);
      break;
    }
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::ReadDVD:
    ERROR_LOG(DVDINTERFACE, "DVDLowReadDvd");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::ReadDVDConfig:
    ERROR_LOG(DVDINTERFACE, "DVDLowReadDvdConfig");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::StopLaser:
    ERROR_LOG(DVDINTERFACE, "DVDLowStopLaser");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::Offset:
    ERROR_LOG(DVDINTERFACE, "DVDLowOffset");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::ReadBCA:
  {
    WARN_LOG(DVDINTERFACE, "DVDLowReadDiskBca - supplying dummy data to appease NSMBW");
    // NSMBW checks that the first 0x33 bytes of the BCA are 0, then it expects a 1.
    // Most (all?) other games have 0x34 0's at the start of the BCA, but don't actually
    // read it.  NSMBW doesn't care about the other 12 bytes (which contain manufacturing data?)

    auto& memory = dvdi->system->GetMemory();
    // TODO: Read the .bca file that cleanrip generates, if it exists
    // mem_copy_to_emu(&memory, output_address, bca_data, 0x40);
    mem_memset(&memory, dvdi->DIMAR, 0, 0x40);
    mem_write_u8(&memory, 1, dvdi->DIMAR + 0x33);
    break;
  }
  // Wii-exclusive
  case DICommand::RequestDiscStatus:
    ERROR_LOG(DVDINTERFACE, "DVDLowRequestDiscStatus");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::RequestRetryNumber:
    ERROR_LOG(DVDINTERFACE, "DVDLowRequestRetryNumber");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::SetMaximumRotation:
    ERROR_LOG(DVDINTERFACE, "DVDLowSetMaximumRotation");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  // Wii-exclusive
  case DICommand::SerMeasControl:
    ERROR_LOG(DVDINTERFACE, "DVDLowSerMeasControl");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;

  // Used by both GC and Wii
  case DICommand::RequestError:
  {
    u32 drive_state;
    if (dvdi->drive_state == DriveState::Ready)
      drive_state = 0;
    else
      drive_state = static_cast<u32>(dvdi->drive_state) - 1;

    const u32 result = (drive_state << 24) | static_cast<u32>(dvdi->error_code);
    INFO_LOG(DVDINTERFACE, "Requesting error... (%#010x)", result);
    dvdi->DIIMMBUF = result;
    dvdi_set_drive_error(dvdi, DriveError::None);
    break;
  }

  // Audio Stream (Immediate). Only used by some GC games, but does exist on the Wii
  // (command_0 >> 16) & 0xFF = Subcommand
  // command_1 << 2           = Offset on disc
  // command_2                = Length of the stream
  case DICommand::AudioStream:
  {
    if (!dvdi_check_read_preconditions(dvdi))
    {
      ERROR_LOG(DVDINTERFACE, "Cannot play audio (command %08x)", dvdi->DICMDBUF[0]);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }
    if (!dvdi->enable_dtk)
    {
      ERROR_LOG(DVDINTERFACE,
                "Attempted to change playing audio while audio is disabled!  (%08x %08x %08x)",
                dvdi->DICMDBUF[0], dvdi->DICMDBUF[1], dvdi->DICMDBUF[2]);
      dvdi_set_drive_error(dvdi, DriveError::NoAudioBuf);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }

    if (dvdi->drive_state == DriveState::ReadyNoReadsMade)
      dvdi_set_drive_state(dvdi, DriveState::Ready);

    switch ((dvdi->DICMDBUF[0] >> 16) & 0xFF)
    {
    case 0x00:
    {
      const u64 offset = static_cast<u64>(dvdi->DICMDBUF[1]) << 2;
      const u32 length = dvdi->DICMDBUF[2];
      INFO_LOG(DVDINTERFACE, "(Audio) Start stream: offset: %08" PRIx64 " length: %08x",
               (u64)offset, length);

      if ((offset == 0) && (length == 0))
      {
        dvdi->stop_at_track_end = true;
      }
      else if (!dvdi->stop_at_track_end)
      {
        dvdi->next_start = offset;
        dvdi->next_length = length;
        if (!dvdi->stream)
        {
          dvdi->current_start = dvdi->next_start;
          dvdi->current_length = dvdi->next_length;
          dvdi->audio_position = dvdi->current_start;
          stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
          dvdi->stream = true;
        }
      }
      break;
    }
    case 0x01:
      INFO_LOG(DVDINTERFACE, "(Audio) Stop stream");
      dvdi->stop_at_track_end = false;
      dvdi->stream = false;
      break;
    default:
      ERROR_LOG(DVDINTERFACE, "Invalid audio command!  (%08x %08x %08x)", dvdi->DICMDBUF[0],
                dvdi->DICMDBUF[1], dvdi->DICMDBUF[2]);
      dvdi_set_drive_error(dvdi, DriveError::InvalidAudioCommand);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }
  }
  break;

  // Request Audio Status (Immediate). Only used by some GC games, but does exist on the Wii
  case DICommand::RequestAudioStatus:
  {
    if (!dvdi_check_read_preconditions(dvdi))
    {
      ERROR_LOG(DVDINTERFACE, "Attempted to request audio status in an invalid state!");
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }

    if (!dvdi->enable_dtk)
    {
      ERROR_LOG(DVDINTERFACE, "Attempted to request audio status while audio is disabled!");
      dvdi_set_drive_error(dvdi, DriveError::NoAudioBuf);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }

    switch (dvdi->DICMDBUF[0] >> 16 & 0xFF)
    {
    case 0x00:  // Returns streaming status
      INFO_LOG(DVDINTERFACE,
               "(Audio): Stream Status: Request Audio status "
               "AudioPos:%08" PRIx64 "/%08" PRIx64 " "
               "CurrentStart:%08" PRIx64 " CurrentLength:%08x",
               (u64)dvdi->audio_position, (u64)(dvdi->current_start + dvdi->current_length),
               (u64)dvdi->current_start, dvdi->current_length);
      dvdi->DIIMMBUF = (dvdi->stream ? 1 : 0);
      break;
    case 0x01:  // Returns the current offset
      INFO_LOG(DVDINTERFACE, "(Audio): Stream Status: Request Audio status AudioPos:%08" PRIx64,
               (u64)dvdi->audio_position);
      dvdi->DIIMMBUF = static_cast<u32>((dvdi->audio_position & 0xffffffffffff8000ull) >> 2);
      break;
    case 0x02:  // Returns the start offset
      INFO_LOG(DVDINTERFACE, "(Audio): Stream Status: Request Audio status CurrentStart:%08" PRIx64,
               (u64)dvdi->current_start);
      dvdi->DIIMMBUF = static_cast<u32>(dvdi->current_start >> 2);
      break;
    case 0x03:  // Returns the total length
      INFO_LOG(DVDINTERFACE, "(Audio): Stream Status: Request Audio status CurrentLength:%08x",
               dvdi->current_length);
      dvdi->DIIMMBUF = dvdi->current_length;
      break;
    default:
      ERROR_LOG(DVDINTERFACE, "Invalid audio status command!  (%08x %08x %08x)", dvdi->DICMDBUF[0],
                dvdi->DICMDBUF[1], dvdi->DICMDBUF[2]);
      dvdi_set_drive_error(dvdi, DriveError::InvalidAudioCommand);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }
  }
  break;

  // Used by both GC and Wii
  case DICommand::StopMotor:
  {
    const bool eject = (dvdi->DICMDBUF[0] & (1 << 17));
    const bool kill = (dvdi->DICMDBUF[0] & (1 << 20));
    INFO_LOG(DVDINTERFACE, "DVDLowStopMotor%s%s", eject ? " eject" : "", kill ? " kill!" : "");

    if (dvdi->drive_state == DriveState::Ready ||
        dvdi->drive_state == DriveState::ReadyNoReadsMade ||
        dvdi->drive_state == DriveState::DiscIdNotRead)
    {
      dvdi_set_drive_state(dvdi, DriveState::MotorStopped);
    }

    const bool force_eject = eject && !kill;

    if (config_get_bool(&MAIN_AUTO_DISC_CHANGE) &&
        dvdt_is_inserted_disc_running(&dvdi->system->GetDVDThread()) &&
        dvdi->auto_disc_change_paths.count)
    {
      ct_schedule_event(&dvdi->system->GetCoreTiming(),
                        force_eject ? 0 : st_ticks_per_second(&dvdi->system->GetSystemTimers()) / 2,
                        dvdi->event_auto_change_disc, 0, CT_FROM_CPU);
      Core::DisplayMessage("Changing discs automatically...");
    }
    else if (force_eject)
    {
      dvdi_eject_disc(dvdi, EjectCause::Software);
    }
    break;
  }

  // DVD Audio Enable/Disable (Immediate). GC uses this, and the Wii can use it to configure GC
  // games.
  case DICommand::AudioBufferConfig:
    // The IPL uses this command to enable or disable DTK audio depending on the value of byte 0x8
    // in the disc header. See http://www.crazynation.org/GC/GC_DD_TECH/GCTech.htm for more info.
    // The link is dead, but you can access the page using the Wayback Machine at archive.org.

    // This command can only be used immediately after reading the disc ID, before any other
    // reads. Too early, and you get NoDiscID.  Too late, and you get InvalidPeriod.
    if (!dvdi_check_read_preconditions(dvdi))
    {
      ERROR_LOG(DVDINTERFACE, "Attempted to change DTK configuration in an invalid state!");
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }

    if (dvdi->drive_state == DriveState::Ready)
    {
      ERROR_LOG(DVDINTERFACE, "Attempted to change DTK configuration after a read has been made!");
      dvdi_set_drive_error(dvdi, DriveError::InvalidPeriod);
      interrupt_type = DVD_INTERRUPT_ERROR;
      break;
    }

    // Note that this can be called multiple times, as long as the drive is in the ReadyNoReadsMade
    // state. Calling it does not exit that state.
    dvdi_audio_buffer_config(dvdi, (dvdi->DICMDBUF[0] >> 16) & 1, dvdi->DICMDBUF[0] & 0xf);
    break;

  // GC-only patched drive firmware command, used by libogc
  case DICommand::UnknownEE:
    INFO_LOG(DVDINTERFACE, "SetStatus");
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;

  // Debug commands; see yagcd. We don't really care
  // NOTE: commands to stream data will send...a raw data stream
  // This will appear as unknown commands, unless the check is re-instated to catch such data.
  // Can only be used through direct access and only after unlocked.
  case DICommand::Debug:
    ERROR_LOG(DVDINTERFACE, "Unsupported DVD Drive debug command %#010x", dvdi->DICMDBUF[0]);
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;

  // Unlock Commands. 1: "MATSHITA" 2: "DVD-GAME"
  // Just for fun
  // Can only be used through direct access.  The unlock command doesn't seem to work on the Wii.
  case DICommand::DebugUnlock:
  {
    if (dvdi->DICMDBUF[0] == 0xFF014D41 && dvdi->DICMDBUF[1] == 0x54534849 &&
        dvdi->DICMDBUF[2] == 0x54410200)
    {
      INFO_LOG(DVDINTERFACE, "Unlock test 1 passed");
    }
    else if (dvdi->DICMDBUF[0] == 0xFF004456 && dvdi->DICMDBUF[1] == 0x442D4741 &&
             dvdi->DICMDBUF[2] == 0x4D450300)
    {
      INFO_LOG(DVDINTERFACE, "Unlock test 2 passed");
    }
    else
    {
      INFO_LOG(DVDINTERFACE, "Unlock test failed");
    }
  }
  break;

  default:
    ERROR_LOG(DVDINTERFACE, "Unknown command %#010x (Buffer %#010x, %#x)", dvdi->DICMDBUF[0],
              dvdi->DIMAR, dvdi->DILENGTH);
    PanicAlert("Unknown DVD command %08x - fatal error", dvdi->DICMDBUF[0]);
    dvdi_set_drive_error(dvdi, DriveError::InvalidCommand);
    interrupt_type = DVD_INTERRUPT_ERROR;
    break;
  }

  if (!command_handled_by_thread)
  {
    // TODO: Needs testing to determine if MINIMUM_COMMAND_LATENCY_US is accurate for this
    ct_schedule_event(&dvdi->system->GetCoreTiming(),
                      MINIMUM_COMMAND_LATENCY_US *
                          (st_ticks_per_second(&dvdi->system->GetSystemTimers()) / 1000000),
                      dvdi->event_finish_executing_command,
                      PackFinishExecutingCommandUserdata(reply_type, interrupt_type), CT_FROM_CPU);
  }
}

void dvdi_perform_decrypting_read(dvd_interface_t* dvdi, u32 position, u32 length,
                                  u32 output_address, u64 partition, dvd_reply_t reply_type)
{
  dvd_interrupt_t interrupt_type = DVD_INTERRUPT_TRANSFER_COMPLETE;

  if (dvdi->drive_state == DriveState::ReadyNoReadsMade)
    dvdi_set_drive_state(dvdi, DriveState::Ready);

  const bool command_handled_by_thread =
      dvdi_execute_read_command(dvdi, static_cast<u64>(position) << 2, output_address, length,
                                length, DiscIO::Partition(partition), reply_type, &interrupt_type);

  if (!command_handled_by_thread)
  {
    // TODO: Needs testing to determine if MINIMUM_COMMAND_LATENCY_US is accurate for this
    ct_schedule_event(&dvdi->system->GetCoreTiming(),
                      MINIMUM_COMMAND_LATENCY_US *
                          (st_ticks_per_second(&dvdi->system->GetSystemTimers()) / 1000000),
                      dvdi->event_finish_executing_command,
                      PackFinishExecutingCommandUserdata(reply_type, interrupt_type), CT_FROM_CPU);
  }
}

void dvdi_force_out_of_bounds_read(dvd_interface_t* dvdi, dvd_reply_t reply_type)
{
  INFO_LOG(DVDINTERFACE, "Forcing an out-of-bounds disc read.");

  if (dvdi->drive_state == DriveState::ReadyNoReadsMade)
    dvdi_set_drive_state(dvdi, DriveState::Ready);

  dvdi_set_drive_error(dvdi, DriveError::BlockOOB);

  // TODO: Needs testing to determine if MINIMUM_COMMAND_LATENCY_US is accurate for this
  const dvd_interrupt_t interrupt_type = DVD_INTERRUPT_ERROR;
  ct_schedule_event(&dvdi->system->GetCoreTiming(),
                    MINIMUM_COMMAND_LATENCY_US *
                        (st_ticks_per_second(&dvdi->system->GetSystemTimers()) / 1000000),
                    dvdi->event_finish_executing_command,
                    PackFinishExecutingCommandUserdata(reply_type, interrupt_type), CT_FROM_CPU);
}

void dvdi_audio_buffer_config(dvd_interface_t* dvdi, bool enable_dtk, u8 dtk_buffer_length)
{
  dvdi->enable_dtk = enable_dtk;
  dvdi->dtk_buffer_length = dtk_buffer_length;
  if (dvdi->enable_dtk)
    INFO_LOG(DVDINTERFACE, "DTK enabled: buffer size %u", (unsigned)dvdi->dtk_buffer_length);
  else
    INFO_LOG(DVDINTERFACE, "DTK disabled");
}

static u64 PackFinishExecutingCommandUserdata(dvd_reply_t reply_type,
                                              dvd_interrupt_t interrupt_type)
{
  return (static_cast<u64>(reply_type) << 32) + static_cast<u32>(interrupt_type);
}

static void dvdi_finish_executing_command_callback(Core::System& system, u64 userdata,
                                                   s64 cycles_late)
{
  dvd_reply_t reply_type = static_cast<dvd_reply_t>(userdata >> 32);
  dvd_interrupt_t interrupt_type = static_cast<dvd_interrupt_t>(userdata & 0xFFFFFFFF);
  dvdi_finish_executing_command(&system.GetDVDInterface(), reply_type, interrupt_type, cycles_late,
                                NULL, 0);
}

void dvdi_set_drive_state(dvd_interface_t* dvdi, DriveState state)
{
  dvdi->drive_state = state;
}

void dvdi_set_drive_error(dvd_interface_t* dvdi, DriveError error)
{
  dvdi->error_code = error;
}

void dvdi_finish_executing_command(dvd_interface_t* dvdi, dvd_reply_t reply_type,
                                   dvd_interrupt_t interrupt_type, s64 cycles_late, const u8* data,
                                   size_t size)
{
  // The data parameter contains the requested data iff this was called from DVDThread, and is
  // empty otherwise. DVDThread is the only source of DVD_REPLY_NONE and DVD_REPLY_DTK.

  u32 transfer_size = 0;
  if (reply_type == DVD_REPLY_NONE)
    transfer_size = static_cast<u32>(size);
  else if (reply_type == DVD_REPLY_INTERRUPT || reply_type == DVD_REPLY_IOS)
    transfer_size = dvdi->DILENGTH;

  if (interrupt_type == DVD_INTERRUPT_TRANSFER_COMPLETE)
  {
    dvdi->DIMAR += transfer_size;
    dvdi->DILENGTH -= transfer_size;
  }

  switch (reply_type)
  {
  case DVD_REPLY_NONE:
  /* never here: dvdt_read_now takes its own result */
  case DVD_REPLY_DIRECT:
  {
    break;
  }

  case DVD_REPLY_INTERRUPT:
  {
    if (dvdi->DICR.TSTART)
    {
      dvdi->DICR.TSTART = 0;
      dvdi_generate_di_interrupt(dvdi, interrupt_type);
    }
    break;
  }

  case DVD_REPLY_IOS:
  {
    ios_di_finish_command(interrupt_type);
    break;
  }

  case DVD_REPLY_DTK:
  {
    dvdi_dtk_streaming_callback(dvdi, interrupt_type, data, size, cycles_late);
    break;
  }
  }
}

// Determines from a given read request how much of the request is buffered,
// and how much is required to be read from disc.
static void dvdi_schedule_reads(dvd_interface_t* dvdi, u64 offset, u32 length,
                                const DiscIO::Partition& partition, u32 output_address,
                                dvd_reply_t reply_type)
{
  // The drive continues to read 1 MiB beyond the last read position when idle.
  // If a future read falls within this window, part of the read may be returned
  // from the buffer. Data can be transferred from the buffer at up to 32 MiB/s.

  // Metroid Prime is a good example of a game that's sensitive to disc timing
  // details; if there isn't enough latency in the right places, doors can open
  // faster than on real hardware, and if there's too much latency in the wrong
  // places, the video before the save-file select screen lags.

  auto& core_timing = dvdi->system->GetCoreTiming();
  const u64 current_time = ct_ticks(&core_timing);
  const u32 ticks_per_second = st_ticks_per_second(&dvdi->system->GetSystemTimers());
  auto& dvd_thread = dvdi->system->GetDVDThread();
  const bool wii_disc = dvdt_disc_type(&dvd_thread) == DISC_PLATFORM_WII_DISC;

  // Whether we have performed a seek.
  bool seek = false;

  // Where the DVD read head is (usually parked at the end of the buffer,
  // unless we've interrupted it mid-buffer-read).
  u64 head_position;

  // Compute the start (inclusive) and end (exclusive) of the buffer.
  // If we fall within its bounds, we get DMA-speed reads.
  u64 buffer_start, buffer_end;

  // The variable offset uses the same addressing as games do.
  // The variable dvd_offset tracks the actual offset on the DVD
  // that the disc drive starts reading at, which differs in two ways:
  // It's rounded to a whole ECC block and never uses Wii partition addressing.
  u64 dvd_offset = dvdt_partition_offset_to_raw_offset(&dvd_thread, offset, partition);
  dvd_offset = common_align_down_u64(dvd_offset, DVD_ECC_BLOCK_SIZE);
  const u64 first_block = dvd_offset;

  if (config_get_bool(&MAIN_FAST_DISC_SPEED))
  {
    // The SUDTR setting makes us act as if all reads are buffered
    buffer_start = std::numeric_limits<u64>::min();
    buffer_end = std::numeric_limits<u64>::max();
    head_position = 0;
  }
  else
  {
    if (dvdi->read_buffer_start_time == dvdi->read_buffer_end_time)
    {
      // No buffer
      buffer_start = buffer_end = head_position = 0;
    }
    else
    {
      buffer_start = dvdi->read_buffer_end_offset > STREAMING_BUFFER_SIZE ?
                         dvdi->read_buffer_end_offset - STREAMING_BUFFER_SIZE :
                         0;

      DEBUG_LOG(DVDINTERFACE, "Buffer: now=%#" PRIx64 " start time=%#" PRIx64 " end time=%#" PRIx64,
                (u64)current_time, (u64)dvdi->read_buffer_start_time,
                (u64)dvdi->read_buffer_end_time);

      if (current_time >= dvdi->read_buffer_end_time)
      {
        // Buffer is fully read
        buffer_end = dvdi->read_buffer_end_offset;
      }
      else
      {
        // The amount of data the buffer contains *right now*, rounded to a DVD ECC block.
        buffer_end = dvdi->read_buffer_start_offset +
                     common_align_down_u64(
                         (current_time - dvdi->read_buffer_start_time) *
                             (dvdi->read_buffer_end_offset - dvdi->read_buffer_start_offset) /
                             (dvdi->read_buffer_end_time - dvdi->read_buffer_start_time),
                         DVD_ECC_BLOCK_SIZE);
      }
      head_position = buffer_end;

      // Reading before the buffer is not only unbuffered,
      // but also destroys the old buffer for future reads.
      if (dvd_offset < buffer_start)
      {
        // Kill the buffer, but maintain the head position for seeks.
        buffer_start = buffer_end = 0;
      }
    }
  }

  DEBUG_LOG(DVDINTERFACE, "Buffer: start=%#" PRIx64 " end=%#" PRIx64 " avail=%#" PRIx64,
            (u64)buffer_start, (u64)buffer_end, (u64)(buffer_end - buffer_start));

  DEBUG_LOG(DVDINTERFACE, "Schedule reads: offset=%#" PRIx64 " length=%#x address=%#x", (u64)offset,
            length, output_address);

  s64 ticks_until_completion =
      READ_COMMAND_LATENCY_US * (st_ticks_per_second(&dvdi->system->GetSystemTimers()) / 1000000);

  u32 buffered_blocks = 0;
  u32 unbuffered_blocks = 0;

  const u32 bytes_per_chunk =
      partition != DiscIO::PARTITION_NONE && dvdt_has_wii_hashes(&dvd_thread) ?
          DiscIO::VolumeWii::BLOCK_DATA_SIZE :
          DVD_ECC_BLOCK_SIZE;

  do
  {
    // The length of this read - "+1" so that if this read is already
    // aligned to a block we'll read the entire block.
    u32 chunk_length = static_cast<u32>(common_align_up_u64(offset + 1, bytes_per_chunk) - offset);

    // The last chunk may be short
    chunk_length = std::min(chunk_length, length);

    // TODO: If the emulated software requests 0 bytes of data, should we seek or not?

    if (dvd_offset >= buffer_start && dvd_offset < buffer_end)
    {
      // Number of ticks it takes to transfer the data from the buffer to memory.
      // TODO: This calculation is slightly wrong when decrypt is true - it uses the size of
      // the copy from IOS to PPC but is supposed to model the copy from the disc drive to IOS.
      ticks_until_completion +=
          static_cast<u64>(chunk_length) * ticks_per_second / BUFFER_TRANSFER_RATE;
      buffered_blocks++;
    }
    else
    {
      // In practice we'll only ever seek if this is the first time
      // through this loop.
      if (dvd_offset != head_position)
      {
        // Unbuffered seek+read
        seek = true;
        ticks_until_completion += static_cast<u64>(
            ticks_per_second * DVDMath::CalculateSeekTime(head_position, dvd_offset));

        // TODO: The above emulates seeking and then reading one ECC block of data,
        // and then the below emulates the rotational latency. The rotational latency
        // should actually happen before reading data from the disc.

        const double time_after_seek =
            (ct_ticks(&core_timing) + ticks_until_completion) / ticks_per_second;
        ticks_until_completion += ticks_per_second * DVDMath::CalculateRotationalLatency(
                                                         dvd_offset, time_after_seek, wii_disc);

        DEBUG_LOG(DVDINTERFACE, "Seek+read %#x bytes @ %#" PRIx64 " ticks=%" PRId64, chunk_length,
                  (u64)offset, (s64)ticks_until_completion);
      }
      else
      {
        // Unbuffered read
        ticks_until_completion +=
            static_cast<u64>(ticks_per_second * DVDMath::CalculateRawDiscReadTime(
                                                    dvd_offset, DVD_ECC_BLOCK_SIZE, wii_disc));
      }

      unbuffered_blocks++;
      head_position = dvd_offset + DVD_ECC_BLOCK_SIZE;
    }

    // Schedule this read to complete at the appropriate time
    const dvd_reply_t chunk_reply_type = chunk_length == length ? reply_type : DVD_REPLY_NONE;
    dvdt_start_read_to_emulated_ram(&dvd_thread, output_address, offset, chunk_length, partition,
                                    chunk_reply_type, ticks_until_completion);

    // Advance the read window
    output_address += chunk_length;
    offset += chunk_length;
    length -= chunk_length;
    dvd_offset += DVD_ECC_BLOCK_SIZE;
  } while (length > 0);

  // Evict blocks from the buffer which are unlikely to be used again after this read,
  // so that the buffer gets space for prefetching new blocks. Based on hardware testing,
  // the blocks which are kept are the most recently accessed block, the block immediately
  // before it, and all blocks after it.
  //
  // If the block immediately before the most recently accessed block is not kept, loading
  // screens in Pitfall: The Lost Expedition are longer than they should be.
  // https://bugs.dolphin-emu.org/issues/12279
  const u64 last_block = dvd_offset;
  constexpr u32 BUFFER_BACKWARD_SEEK_LIMIT = DVD_ECC_BLOCK_SIZE * 2;
  if (last_block - buffer_start <= BUFFER_BACKWARD_SEEK_LIMIT && buffer_start != buffer_end)
  {
    // Special case: reading the first two blocks of the buffer doesn't change the buffer state
  }
  else
  {
    // Note that the read_buffer_start_offset value we calculate here is not the
    // actual start of the buffer - it is just the start of the portion we need to read.
    // The actual start of the buffer is read_buffer_end_offset - STREAMING_BUFFER_SIZE.
    if (last_block >= buffer_end)
    {
      // Full buffer read
      dvdi->read_buffer_start_offset = last_block;
    }
    else
    {
      // Partial buffer read
      dvdi->read_buffer_start_offset = buffer_end;
    }

    dvdi->read_buffer_end_offset = last_block + STREAMING_BUFFER_SIZE - BUFFER_BACKWARD_SEEK_LIMIT;
    if (seek)
    {
      // If we seek, the block preceding the first accessed block never gets read into the buffer
      dvdi->read_buffer_end_offset =
          std::max(dvdi->read_buffer_end_offset, first_block + STREAMING_BUFFER_SIZE);
    }

    // Assume the buffer starts prefetching new blocks right after the end of the last operation
    dvdi->read_buffer_start_time = current_time + ticks_until_completion;
    dvdi->read_buffer_end_time =
        dvdi->read_buffer_start_time +
        static_cast<u64>(ticks_per_second *
                         DVDMath::CalculateRawDiscReadTime(dvdi->read_buffer_start_offset,
                                                           dvdi->read_buffer_end_offset -
                                                               dvdi->read_buffer_start_offset,
                                                           wii_disc));
  }

  DEBUG_LOG(DVDINTERFACE,
            "Schedule reads: ECC blocks unbuffered=%u, buffered=%u, "
            "ticks=%" PRId64 ", time=%" PRId64 " us",
            unbuffered_blocks, buffered_blocks, (s64)ticks_until_completion,
            (s64)(ticks_until_completion * 1000000 /
                  st_ticks_per_second(&dvdi->system->GetSystemTimers())));
}
