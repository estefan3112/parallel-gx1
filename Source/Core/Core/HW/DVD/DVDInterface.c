/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DVD/DVDInterface.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/Align.h"
#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDMath.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/DI/DiDevice.h"

/* The minimum time it takes for the DVD drive to process a command (in microseconds) */
#define MINIMUM_COMMAND_LATENCY_US 300

/* The time it takes for a read command to start (in microseconds) */
#define READ_COMMAND_LATENCY_US 600

/* The size of the streaming buffer. */
#define STREAMING_BUFFER_SIZE (1024 * 1024)

/* The minimum amount that a drive will read: 16 sectors of 0x800 */
#define DVD_ECC_BLOCK_SIZE (16 * 0x800)

/* Rate the drive can transfer data to main memory, given the data is already buffered. Measured in
 * bytes per second. */
#define BUFFER_TRANSFER_RATE (32 * 1024 * 1024)

/* The registers' addresses */
#define DI_STATUS_REGISTER       0x00
#define DI_COVER_REGISTER        0x04
#define DI_COMMAND_0             0x08
#define DI_COMMAND_1             0x0C
#define DI_COMMAND_2             0x10
#define DI_DMA_ADDRESS_REGISTER  0x14
#define DI_DMA_LENGTH_REGISTER   0x18
#define DI_DMA_CONTROL_REGISTER  0x1C
#define DI_IMMEDIATE_DATA_BUFFER 0x20
#define DI_CONFIG_REGISTER       0x24

/* The status register: an interrupt's mask is the bit below it, and a 1 written clears it */
#define DI_STATUS_BREAK      0x01u /* Stop the Device + Interrupt */
#define DI_STATUS_DEINTMASK  0x02u
#define DI_STATUS_DEINT      0x04u /* Access Device Error */
#define DI_STATUS_TCINTMASK  0x08u
#define DI_STATUS_TCINT      0x10u /* Transfer Complete */
#define DI_STATUS_BRKINTMASK 0x20u
#define DI_STATUS_BRKINT     0x40u /* Break Complete */
#define DI_STATUS_INTS       (DI_STATUS_DEINT | DI_STATUS_TCINT | DI_STATUS_BRKINT)
#define DI_STATUS_MASKS      (DI_STATUS_DEINTMASK | DI_STATUS_TCINTMASK | DI_STATUS_BRKINTMASK)

/* The cover register, likewise */
#define DI_COVER_CVR        0x1u /* 0: Cover closed  1: Cover open */
#define DI_COVER_CVRINTMASK 0x2u
#define DI_COVER_CVRINT     0x4u

/* The DMA control register, whose other bits tell DMA from immediate mode, and the direction */
#define DI_CONTROL_TSTART 0x1u /* w:1 start   r:0 ready */

/* The sizes of discs. We always return standard DVD sizes, not DVD-R sizes: RVT-R (devkit) consoles
 * can't read the extra megabytes there are on RVT-R (DVD-R) discs. */
#define MINI_DVD_SIZE UINT64_C(1459978240) /* GameCube */
#define SL_DVD_SIZE   UINT64_C(4699979776) /* Wii retail */
#define SL_DVD_R_SIZE UINT64_C(4707319808) /* Wii RVT-R */
#define DL_DVD_SIZE   UINT64_C(8511160320) /* Wii retail */

/* The commands, by their top byte */
enum
{
   DI_INQUIRY = 0x12,
   DI_SET_EXTENSION = 0x55, /* of patched firmware */
   DI_REPORT_KEY = 0xa4,
   DI_READ = 0xa8,
   DI_SEEK = 0xab,
   DI_READ_DVD_METADATA = 0xad,
   DI_READ_DVD = 0xd0,
   DI_READ_DVD_CONFIG = 0xd1,
   DI_STOP_LASER = 0xd2,
   DI_OFFSET = 0xd9,
   DI_READ_BCA = 0xda,
   DI_REQUEST_DISC_STATUS = 0xdb,
   DI_REQUEST_RETRY_NUMBER = 0xdc,
   DI_SET_MAXIMUM_ROTATION = 0xdd,
   DI_SER_MEAS_CONTROL = 0xdf,
   DI_REQUEST_ERROR = 0xe0,
   DI_AUDIO_STREAM = 0xe1,
   DI_REQUEST_AUDIO_STATUS = 0xe2,
   DI_STOP_MOTOR = 0xe3,
   DI_AUDIO_BUFFER_CONFIG = 0xe4,
   DI_SET_STATUS = 0xee, /* of patched firmware */
   DI_DEBUG = 0xfe,
   DI_DEBUG_UNLOCK = 0xff
};

/* What a log line of here starts with */
#define DI_LOG(level) level, COMMON_LOG_DVDINTERFACE, __FILE__, __LINE__

static void di_alert(const char *format, const char *text, u32 value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, format,
         text, (unsigned)value);
}

static u32 ticks_per_second(const dvd_interface_t *dvdi)
{
   return st_ticks_per_second(core_system_timers(dvdi->system));
}

/* ---- The interrupts */

static void update_interrupts(dvd_interface_t *dvdi)
{
   const bool set = (dvdi->status & (dvdi->status << 1) & DI_STATUS_INTS) ||
         (dvdi->cover & (dvdi->cover << 1) & DI_COVER_CVRINT);

   pi_set_interrupt(core_system_processor_interface(dvdi->system), PI_INT_CAUSE_DI, set);

   /* Required for Summoner: A Goddess Reborn */
   ct_force_exception_check(core_system_timing(dvdi->system), 50);
}

/* An interrupt's register and bit there; its mask is the bit below */
static u32 *interrupt_bit(dvd_interface_t *dvdi, dvd_interrupt_t interrupt, u32 *bit)
{
   *bit = interrupt == DVD_INTERRUPT_ERROR           ? DI_STATUS_DEINT
         : interrupt == DVD_INTERRUPT_TRANSFER_COMPLETE ? DI_STATUS_TCINT
         : interrupt == DVD_INTERRUPT_BREAK          ? DI_STATUS_BRKINT
                                                     : DI_COVER_CVRINT;
   return interrupt == DVD_INTERRUPT_COVER ? &dvdi->cover : &dvdi->status;
}

static void generate_interrupt(dvd_interface_t *dvdi, dvd_interrupt_t interrupt)
{
   u32 bit;
   u32 *const reg = interrupt_bit(dvdi, interrupt, &bit);
   *reg |= bit;
   update_interrupts(dvdi);
}

void dvdi_set_interrupt_enabled(dvd_interface_t *dvdi, dvd_interrupt_t interrupt, bool enabled)
{
   u32 bit;
   u32 *const reg = interrupt_bit(dvdi, interrupt, &bit);
   *reg           = (*reg & ~(bit >> 1)) | (enabled ? bit >> 1 : 0);
}

void dvdi_clear_interrupt(dvd_interface_t *dvdi, dvd_interrupt_t interrupt)
{
   u32 bit;
   u32 *const reg = interrupt_bit(dvdi, interrupt, &bit);
   *reg &= ~bit;
}

/* ---- The commands' ends. An event's userdata, which a state has, is whom it is for and the
 * interrupt. */

static void schedule_finish(dvd_interface_t *dvdi, s64 ticks, dvd_reply_t reply,
      dvd_interrupt_t interrupt)
{
   ct_schedule_event(core_system_timing(dvdi->system), ticks, dvdi->event_finish_executing_command,
         ((u64)reply << 32) | (u32)interrupt, CT_FROM_CPU);
}

/* TODO: Needs testing to determine if MINIMUM_COMMAND_LATENCY_US is accurate for this */
static void schedule_finish_soon(
      dvd_interface_t *dvdi, dvd_reply_t reply, dvd_interrupt_t interrupt)
{
   schedule_finish(dvdi, (s64)MINIMUM_COMMAND_LATENCY_US * (ticks_per_second(dvdi) / 1000000),
         reply, interrupt);
}

void dvdi_set_drive_state(dvd_interface_t *dvdi, dvd_drive_state_t state)
{
   dvdi->drive_state = state;
}

void dvdi_set_drive_error(dvd_interface_t *dvdi, dvd_drive_error_t error)
{
   dvdi->error = error;
}

/* ---- The disc's streamed audio */

/* 3.5 ms of samples */
#define DTK_MAX_BLOCKS 6

/* The bytes of the next blocks; it stops at the track's end where that was asked for */
static u32 advance_dtk(dvd_interface_t *dvdi, u32 maximum_blocks)
{
   u32 blocks;
   for (blocks = 0; blocks < maximum_blocks; blocks++)
   {
      if (dvdi->audio_position >= dvdi->current_start + dvdi->current_length)
      {
         dvdi->audio_position = dvdi->next_start;
         dvdi->current_start  = dvdi->next_start;
         dvdi->current_length = dvdi->next_length;

         if (dvdi->stop_at_track_end)
         {
            dvdi->stop_at_track_end = false;
            dvdi->stream            = false;
            break;
         }

         stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
      }
      dvdi->audio_position += STREAM_ADPCM_ONE_BLOCK_SIZE;
   }
   dvdi->pending_blocks = blocks;
   return blocks * STREAM_ADPCM_ONE_BLOCK_SIZE;
}

/* Blocks go to the mixer as they are decoded; those that were not read are silence. */
static void mix_dtk(dvd_interface_t *dvdi, const u8 *data, size_t size)
{
   static const s16 silence[STREAM_ADPCM_SAMPLES_PER_BLOCK * 2] = {0};
   const u32 blocks = MIN(dvdi->pending_blocks, DTK_MAX_BLOCKS);
   u32 i;
   for (i = 0; i < blocks; i++)
   {
      s16 pcm[STREAM_ADPCM_SAMPLES_PER_BLOCK * 2];
      const bool is_there = (i + 1) * STREAM_ADPCM_ONE_BLOCK_SIZE <= size;
      if (is_there)
         stream_adpcm_decode_block(
               &dvdi->adpcm_decoder, pcm, data + i * STREAM_ADPCM_ONE_BLOCK_SIZE);
      field_audio_mix_rl(
            FIELD_AUDIO_STREAM, is_there ? pcm : silence, STREAM_ADPCM_SAMPLES_PER_BLOCK);
   }
}

/* What was read is played, and the next of it asked for. This goes on whether there is any or
 * not. */
static void dtk_streaming(dvd_interface_t *dvdi, dvd_interrupt_t interrupt, const u8 *data,
      size_t size, s64 cycles_late)
{
   const audio_interface_t *const ai = core_system_audio_interface(dvdi->system);

   /* Actual games always set this to 48 KHz but let's make sure to use ai_ais_sample_rate_divisor
    * just in case it changes to 32 KHz */
   const u32 maximum_blocks = ai_ais_is_32khz(ai) ? 4 : DTK_MAX_BLOCKS;
   u64 read_offset          = 0;
   u32 read_length          = 0;
   s64 ticks;

   if (interrupt == DVD_INTERRUPT_TRANSFER_COMPLETE)
      mix_dtk(dvdi, data, size);
   if (interrupt == DVD_INTERRUPT_TRANSFER_COMPLETE && dvdi->stream && ai_is_playing(ai))
   {
      read_offset = dvdi->audio_position;
      read_length = advance_dtk(dvdi, maximum_blocks);
   }
   else
      dvdi->pending_blocks = maximum_blocks;

   /* Read the next chunk of audio data asynchronously. */
   ticks = (s64)ticks_per_second(dvdi) * dvdi->pending_blocks * STREAM_ADPCM_SAMPLES_PER_BLOCK *
               ai_ais_sample_rate_divisor(ai) / FIELD_AUDIO_RATE_DIVIDEND -
         cycles_late;
   if (read_length > 0)
      dvdt_start_read(core_system_dvd_thread(dvdi->system), read_offset, read_length,
            DISC_PARTITION_NONE, DVD_REPLY_DTK, ticks);
   else
      schedule_finish(dvdi, ticks, DVD_REPLY_DTK, DVD_INTERRUPT_TRANSFER_COMPLETE);
}

void dvdi_audio_buffer_config(dvd_interface_t *dvdi, bool enable_dtk, u8 dtk_buffer_length)
{
   dvdi->enable_dtk        = enable_dtk;
   dvdi->dtk_buffer_length = dtk_buffer_length;
   common_log(DI_LOG(COMMON_LOG_LINFO), "DTK %s: buffer size %u",
         enable_dtk ? "enabled" : "disabled", (unsigned)dtk_buffer_length);
}

/* ---- */

void dvdi_finish_executing_command(dvd_interface_t *dvdi, dvd_reply_t reply,
      dvd_interrupt_t interrupt, s64 cycles_late, const u8 *data, size_t size)
{
   if (interrupt == DVD_INTERRUPT_TRANSFER_COMPLETE)
   {
      u32 transfer_size = 0;
      if (reply == DVD_REPLY_NONE)
         transfer_size = (u32)size;
      else if (reply == DVD_REPLY_INTERRUPT || reply == DVD_REPLY_IOS)
         transfer_size = dvdi->dma_length;
      dvdi->dma_address += transfer_size;
      dvdi->dma_length -= transfer_size;
   }

   switch (reply)
   {
   case DVD_REPLY_INTERRUPT:
      if (dvdi->control & DI_CONTROL_TSTART)
      {
         dvdi->control &= ~DI_CONTROL_TSTART;
         generate_interrupt(dvdi, interrupt);
      }
      break;

   case DVD_REPLY_IOS:
      ios_di_finish_command(interrupt);
      break;

   case DVD_REPLY_DTK:
      dtk_streaming(dvdi, interrupt, data, size, cycles_late);
      break;
   }
}

static void finish_executing_command_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   dvdi_finish_executing_command(core_system_dvd_interface(system), (dvd_reply_t)(userdata >> 32),
         (dvd_interrupt_t)(u32)userdata, cycles_late, NULL, 0);
}

/* ---- The disc */

static u64 disc_end_offset(const disc_volume_t *disc)
{
   bool accurate;
   u64 size = disc_volume_data_size(disc, &accurate);

   if (accurate)
   {
      if (size == MINI_DVD_SIZE)
         return MINI_DVD_SIZE;
   }
   else
      size = disc_volume_biggest_offset(disc);

   if (size <= MINI_DVD_SIZE && (disc_volume_platform(disc) == DISC_PLATFORM_GAMECUBE_DISC ||
                                      disc_volume_is_datel(disc)))
      return MINI_DVD_SIZE;
   return size <= SL_DVD_R_SIZE ? SL_DVD_SIZE : DL_DVD_SIZE;
}

bool dvdi_is_disc_inside(const dvd_interface_t *dvdi)
{
   return dvdt_has_disc(core_system_dvd_thread(dvdi->system));
}

void dvdi_reset_drive(dvd_interface_t *dvdi, bool spinup)
{
   dvdi->stream            = false;
   dvdi->stop_at_track_end = false;
   dvdi->audio_position    = 0;
   dvdi->next_start        = 0;
   dvdi->next_length       = 0;
   dvdi->current_start     = 0;
   dvdi->current_length    = 0;
   dvdi->pending_blocks    = 0;
   dvdi->enable_dtk        = false;
   dvdi->dtk_buffer_length = 0;

   /* COVER_OPENED is used when the cover is open; NO_MEDIUM_PRESENT is used when the cover is
    * closed but there is no disc. On the Wii, this can only happen if something other than a DVD
    * is inserted into the disc drive (for instance, an audio CD) and only after it attempts to
    * read it. Otherwise, it will report the cover as opened.
    *
    * Wii hardware tests indicate that DISC_CHANGE_DETECTED is used when ejecting and inserting a
    * new disc, or performing a reset without spin-up. */
   dvdi->drive_state = !dvdi_is_disc_inside(dvdi) ? DVD_DRIVE_COVER_OPENED
         : !spinup                                ? DVD_DRIVE_DISC_CHANGE_DETECTED
                                                  : DVD_DRIVE_DISC_ID_NOT_READ;
   dvdi->error       = DVD_ERROR_NONE;

   /* The buffer is empty at start */
   dvdi->read_buffer_start_offset = 0;
   dvdi->read_buffer_end_offset   = 0;
   dvdi->read_buffer_start_time   = 0;
   dvdi->read_buffer_end_time     = 0;
}

static void update_lid(dvd_interface_t *dvdi)
{
   const u32 open = dvdi_is_disc_inside(dvdi) ? 0 : DI_COVER_CVR;
   if ((dvdi->cover & DI_COVER_CVR) == open)
      return;
   dvdi->cover ^= DI_COVER_CVR;
   generate_interrupt(dvdi, DVD_INTERRUPT_COVER);
}

void dvdi_set_disc(dvd_interface_t *dvdi, disc_volume_t *disc,
      const path_list_t *auto_disc_change_paths)
{
   const bool had_disc = dvdi_is_disc_inside(dvdi);

   if (disc)
   {
      dvdi->disc_end_offset = disc_end_offset(disc);

      /* DirectoryBlobs may end up larger than a real physical Wii disc, which triggers Error #001.
       * In those cases we manually make the check succeed to avoid problems. */
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &SESSION_SHOULD_FAKE_ERROR_001,
            core_system_is_wii() && disc_volume_is_directory(disc));

      if (disc_volume_has_large_blocks(disc))
      {
         core_display_message("You are running a disc image with a very large block size.");
         core_display_message("This will likely lead to performance problems.");
         core_display_message("You can use Dolphin's convert feature to reduce the block size.");
      }
   }

   if (auto_disc_change_paths)
   {
      path_list_copy(&dvdi->auto_disc_change_paths, auto_disc_change_paths);
      dvdi->auto_disc_change_index = 0;
   }

   /* Assume that inserting a disc requires having an empty disc before */
   if (had_disc != (disc != NULL))
      exi_ipl_rtc_flags |= EXI_RTC_FLAG_DISC_CHANGED;

   dvdt_set_disc(core_system_dvd_thread(dvdi->system), disc);
   update_lid(dvdi);
   dvdi_reset_drive(dvdi, false);
}

static void eject_disc_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   (void)userdata;
   (void)cycles_late;
   dvdi_set_disc(core_system_dvd_interface(system), NULL, NULL);
}

static void insert_disc_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   disc_volume_t *disc         = NULL;
   (void)userdata;
   (void)cycles_late;

   if (dvdi->disc_path_to_insert.count)
      disc = disc_volume_open_disc(path_list_get(&dvdi->disc_path_to_insert, 0));
   if (disc)
      dvdi_set_disc(dvdi, disc, NULL);
   else
      di_alert("%s", "The disc that was about to be inserted couldn't be found.", 0);
   path_list_clear(&dvdi->disc_path_to_insert);
}

void dvdi_eject_disc(dvd_interface_t *dvdi, dvd_eject_cause_t cause)
{
   ct_schedule_event(
         core_system_timing(dvdi->system), 0, dvdi->event_eject_disc, 0, CT_FROM_CPU);
   if (cause == DVD_EJECT_USER)
      exi_ipl_rtc_flags |= EXI_RTC_FLAG_EJECT_BUTTON;
}

void dvdi_change_disc(dvd_interface_t *dvdi, const char *new_path)
{
   int index;

   if (dvdi->disc_path_to_insert.count)
   {
      di_alert("%s", "A disc is already about to be inserted.", 0);
      return;
   }

   dvdi_eject_disc(dvdi, DVD_EJECT_USER);

   path_list_add(&dvdi->disc_path_to_insert, new_path);
   ct_schedule_event(core_system_timing(dvdi->system), ticks_per_second(dvdi),
         dvdi->event_insert_disc, 0, CT_FROM_CPU);

   index = path_list_find(&dvdi->auto_disc_change_paths, new_path);
   if (index >= 0)
      dvdi->auto_disc_change_index = (unsigned)index;
   else
      path_list_clear(&dvdi->auto_disc_change_paths);
}

static void auto_change_disc_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   (void)userdata;
   (void)cycles_late;

   if (!dvdi->auto_disc_change_paths.count)
      return;
   dvdi->auto_disc_change_index =
         (dvdi->auto_disc_change_index + 1) % dvdi->auto_disc_change_paths.count;
   dvdi_change_disc(
         dvdi, path_list_get(&dvdi->auto_disc_change_paths, dvdi->auto_disc_change_index));
}

bool dvdi_update_running_game_metadata(dvd_interface_t *dvdi, const u64 *title_id)
{
   return dvdt_update_running_game_metadata(
         core_system_dvd_thread(dvdi->system), ios_di_current_partition(), title_id);
}

/* ---- The registers */

static void status_write(core_system_t *system, uintptr_t ctx, u32 address, u32 value)
{
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   const u32 written           = DI_STATUS_MASKS | DI_STATUS_BREAK;
   (void)ctx;
   (void)address;
   dvdi->status = (dvdi->status & ~written) | (value & written);
   dvdi->status &= ~(value & DI_STATUS_INTS);
   update_interrupts(dvdi);
}

static void cover_write(core_system_t *system, uintptr_t ctx, u32 address, u32 value)
{
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   (void)ctx;
   (void)address;
   dvdi->cover = (dvdi->cover & ~DI_COVER_CVRINTMASK) | (value & DI_COVER_CVRINTMASK);
   dvdi->cover &= ~(value & DI_COVER_CVRINT);
   update_interrupts(dvdi);
}

static void dma_control_write(core_system_t *system, uintptr_t ctx, u32 address, u32 value)
{
   dvd_interface_t *const dvdi = core_system_dvd_interface(system);
   (void)ctx;
   (void)address;
   dvdi->control = value & 7;
   if (dvdi->control & DI_CONTROL_TSTART)
      dvdi_execute_command(dvdi, DVD_REPLY_INTERRUPT);
}

static void register_plain(mmio_mapping_t *mmio, u32 address, u32 *value, u32 write_mask)
{
   mmio_register32(mmio, address, mmio_direct_read32(value, 0xFFFFFFFF),
         mmio_direct_write32(value, write_mask));
}

/* The DMA address register masks away the top and bottom bits on GameCube, but only the bottom bits
 * on Wii (which can be observed by reading back the register; this difference probably exists due
 * to the existence of MEM2). The behavior of GameCube mode on a Wii (via MIOS/booting form the
 * system menu) has not been tested yet. Note that this does not get called again when switching to
 * GameCube mode; we handle this difference by applying the masking when using the GameCube's DI
 * MMIO address (0x0C006000) but not applying it when using the Wii's DI MMIO address (0x0D006000),
 * although we allow writes to both of these addresses if Dolphin was started in Wii mode. (Also,
 * normally in Wii mode the DI MMIOs are only written by the IOS /dev/di module, but we *do* emulate
 * /dev/di writing the DI MMIOs.) */
void dvdi_register_mmio(dvd_interface_t *dvdi, mmio_mapping_t *mmio, u32 base, bool is_wii)
{
   mmio_register32(mmio, base | DI_STATUS_REGISTER, mmio_direct_read32(&dvdi->status, 0xFFFFFFFF),
         mmio_complex_write32(status_write, 0));
   mmio_register32(mmio, base | DI_COVER_REGISTER, mmio_direct_read32(&dvdi->cover, 0xFFFFFFFF),
         mmio_complex_write32(cover_write, 0));

   register_plain(mmio, base | DI_COMMAND_0, &dvdi->command[0], 0xFFFFFFFF);
   register_plain(mmio, base | DI_COMMAND_1, &dvdi->command[1], 0xFFFFFFFF);
   register_plain(mmio, base | DI_COMMAND_2, &dvdi->command[2], 0xFFFFFFFF);

   register_plain(mmio, base | DI_DMA_ADDRESS_REGISTER, &dvdi->dma_address,
         is_wii ? ~0x1Fu : ~0xFC00001Fu);
   register_plain(mmio, base | DI_DMA_LENGTH_REGISTER, &dvdi->dma_length, ~0x1Fu);
   mmio_register32(mmio, base | DI_DMA_CONTROL_REGISTER,
         mmio_direct_read32(&dvdi->control, 0xFFFFFFFF),
         mmio_complex_write32(dma_control_write, 0));

   register_plain(mmio, base | DI_IMMEDIATE_DATA_BUFFER, &dvdi->immediate, 0xFFFFFFFF);

   /* the config register is read only */
   mmio_register32(mmio, base | DI_CONFIG_REGISTER, mmio_direct_read32(&dvdi->config, 0xFFFFFFFF),
         mmio_invalid_write32());
}

/* ---- The reads */

/* Whether the drive can do a read-like command; where not, the drive's error is set, and the
 * command is to end with DVD_INTERRUPT_ERROR. */
static bool check_read_preconditions(dvd_interface_t *dvdi)
{
   if (!dvdi_is_disc_inside(dvdi)) /* Implies COVER_OPENED or NO_MEDIUM_PRESENT */
      dvdi->error = DVD_ERROR_MEDIUM_NOT_PRESENT;
   else if (dvdi->drive_state == DVD_DRIVE_DISC_CHANGE_DETECTED)
      dvdi->error = DVD_ERROR_MEDIUM_CHANGED;
   else if (dvdi->drive_state == DVD_DRIVE_MOTOR_STOPPED)
      dvdi->error = DVD_ERROR_MOTOR_STOPPED;
   /* SegaBoot doesn't read the Disc ID */
   else if (dvdi->drive_state == DVD_DRIVE_DISC_ID_NOT_READ && !core_system_is_triforce())
      dvdi->error = DVD_ERROR_NO_DISC_ID;
   else
      return true;
   common_log(DI_LOG(COMMON_LOG_LERROR), "The drive cannot read: %#x", (unsigned)dvdi->error);
   return false;
}

/* What the drive has read ahead of a time, as offsets of the disc, and where its head is */
typedef struct read_buffer
{
   u64 start; /* inclusive */
   u64 end;   /* exclusive */
   /* usually parked at the end of the buffer, unless we've interrupted it mid-buffer-read */
   u64 head;
} read_buffer_t;

static void find_read_buffer(
      const dvd_interface_t *dvdi, read_buffer_t *buffer, u64 now, u64 dvd_offset)
{
   buffer->start = 0;
   buffer->end   = 0;
   buffer->head  = 0;

   if (config_get_bool(&MAIN_FAST_DISC_SPEED))
   {
      /* The SUDTR setting makes us act as if all reads are buffered */
      buffer->end = ~(u64)0;
      return;
   }

   if (dvdi->read_buffer_start_time == dvdi->read_buffer_end_time)
      return; /* No buffer */

   if (dvdi->read_buffer_end_offset > STREAMING_BUFFER_SIZE)
      buffer->start = dvdi->read_buffer_end_offset - STREAMING_BUFFER_SIZE;

   if (now >= dvdi->read_buffer_end_time)
      buffer->end = dvdi->read_buffer_end_offset; /* Buffer is fully read */
   else if (now <= dvdi->read_buffer_start_time)
      /* The read before this one is still under way, which nothing keeps a program from */
      buffer->end = dvdi->read_buffer_start_offset;
   else
      /* The amount of data the buffer contains *right now*, rounded to a DVD ECC block. */
      buffer->end = dvdi->read_buffer_start_offset +
            common_align_down_u64((now - dvdi->read_buffer_start_time) *
                        (dvdi->read_buffer_end_offset - dvdi->read_buffer_start_offset) /
                        (dvdi->read_buffer_end_time - dvdi->read_buffer_start_time),
                  DVD_ECC_BLOCK_SIZE);
   buffer->head = buffer->end;

   /* Reading before the buffer is not only unbuffered, but also destroys the old buffer for future
    * reads. */
   if (dvd_offset < buffer->start)
   {
      /* Kill the buffer, but maintain the head position for seeks. */
      buffer->start = 0;
      buffer->end   = 0;
   }
}

/* Determines from a given read request how much of the request is buffered, and how much is
 * required to be read from disc.
 *
 * The drive continues to read 1 MiB beyond the last read position when idle. If a future read falls
 * within this window, part of the read may be returned from the buffer. Data can be transferred
 * from the buffer at up to 32 MiB/s.
 *
 * Metroid Prime is a good example of a game that's sensitive to disc timing details; if there isn't
 * enough latency in the right places, doors can open faster than on real hardware, and if there's
 * too much latency in the wrong places, the video before the save-file select screen lags. */
static void schedule_reads(dvd_interface_t *dvdi, u64 offset, u32 length, u64 partition,
      u32 output_address, dvd_reply_t reply)
{
   dvd_thread_t *const dvdt  = core_system_dvd_thread(dvdi->system);
   const disc_volume_t *disc = dvdt->disc;
   const u64 now             = ct_ticks(core_system_timing(dvdi->system));
   const u32 tps             = ticks_per_second(dvdi);
   const bool wii_disc       = disc_volume_platform(disc) == DISC_PLATFORM_WII_DISC;
   const u32 bytes_per_chunk =
         partition != DISC_PARTITION_NONE && disc_volume_has_wii_hashes(disc)
         ? DISC_WII_BLOCK_DATA_SIZE
         : DVD_ECC_BLOCK_SIZE;
   s64 ticks = (s64)READ_COMMAND_LATENCY_US * (tps / 1000000);
   bool seek = false;
   read_buffer_t buffer;

   /* offset uses the same addressing as games do. dvd_offset tracks the actual offset on the DVD
    * that the disc drive starts reading at, which differs in two ways: It's rounded to a whole ECC
    * block and never uses Wii partition addressing. */
   const u64 first_block = common_align_down_u64(
         disc_volume_raw_offset(disc, partition, offset), DVD_ECC_BLOCK_SIZE);
   u64 dvd_offset        = first_block;

   find_read_buffer(dvdi, &buffer, now, dvd_offset);

   do
   {
      /* "+1" so that if this read is already aligned to a block we'll read the entire block. The
       * last chunk may be short. */
      const u32 whole_chunk  = (u32)(common_align_up_u64(offset + 1, bytes_per_chunk) - offset);
      const u32 chunk_length = MIN(whole_chunk, length);

      /* TODO: If the emulated software requests 0 bytes of data, should we seek or not? */

      if (dvd_offset >= buffer.start && dvd_offset < buffer.end)
      {
         /* Number of ticks it takes to transfer the data from the buffer to memory.
          * TODO: This calculation is slightly wrong when decrypt is true - it uses the size of the
          * copy from IOS to PPC but is supposed to model the copy from the disc drive to IOS. */
         ticks += (u64)chunk_length * tps / BUFFER_TRANSFER_RATE;
      }
      else
      {
         /* In practice we'll only ever seek if this is the first time through this loop. */
         if (dvd_offset != buffer.head)
         {
            /* TODO: The above emulates seeking and then reading one ECC block of data, and then the
             * below emulates the rotational latency. The rotational latency should actually happen
             * before reading data from the disc. */
            double time_after_seek;
            seek = true;
            ticks += (s64)(tps * dvd_seek_time(buffer.head, dvd_offset));
            /* TODO: this is in whole seconds */
            time_after_seek = (double)((now + ticks) / tps);
            ticks           = (s64)((double)ticks +
                  tps * dvd_rotational_latency(dvd_offset, time_after_seek, wii_disc));
         }
         else
            ticks += (s64)(tps * dvd_raw_read_time(dvd_offset, DVD_ECC_BLOCK_SIZE, wii_disc));
         buffer.head = dvd_offset + DVD_ECC_BLOCK_SIZE;
      }

      /* Schedule this read to complete at the appropriate time */
      dvdt_start_read_to_emulated_ram(dvdt, output_address, offset, chunk_length, partition,
            chunk_length == length ? reply : DVD_REPLY_NONE, ticks);

      /* Advance the read window */
      output_address += chunk_length;
      offset += chunk_length;
      length -= chunk_length;
      dvd_offset += DVD_ECC_BLOCK_SIZE;
   } while (length > 0);

   /* Evict blocks from the buffer which are unlikely to be used again after this read, so that the
    * buffer gets space for prefetching new blocks. Based on hardware testing, the blocks which are
    * kept are the most recently accessed block, the block immediately before it, and all blocks
    * after it.
    *
    * If the block immediately before the most recently accessed block is not kept, loading screens
    * in Pitfall: The Lost Expedition are longer than they should be.
    * https://bugs.dolphin-emu.org/issues/12279
    *
    * Special case: reading the first two blocks of the buffer doesn't change the buffer state */
   if (dvd_offset - buffer.start <= 2 * DVD_ECC_BLOCK_SIZE && buffer.start != buffer.end)
      return;

   /* Note that the read_buffer_start_offset value we calculate here is not the actual start of the
    * buffer - it is just the start of the portion we need to read. The actual start of the buffer
    * is read_buffer_end_offset - STREAMING_BUFFER_SIZE. */
   dvdi->read_buffer_start_offset = MAX(dvd_offset, buffer.end);
   dvdi->read_buffer_end_offset =
         dvd_offset + STREAMING_BUFFER_SIZE - 2 * DVD_ECC_BLOCK_SIZE;
   /* If we seek, the block preceding the first accessed block never gets read into the buffer */
   if (seek)
      dvdi->read_buffer_end_offset =
            MAX(dvdi->read_buffer_end_offset, first_block + STREAMING_BUFFER_SIZE);

   /* Assume the buffer starts prefetching new blocks right after the end of the last operation */
   dvdi->read_buffer_start_time = now + ticks;
   dvdi->read_buffer_end_time   = dvdi->read_buffer_start_time +
         (u64)(tps * dvd_raw_read_time(dvdi->read_buffer_start_offset,
                           dvdi->read_buffer_end_offset - dvdi->read_buffer_start_offset,
                           wii_disc));
}

/* A read to emulated memory: it ends when its last part does, and with an error soon */
static void execute_read(dvd_interface_t *dvdi, u64 dvd_offset, u32 output_address, u32 length,
      u32 output_length, u64 partition, dvd_reply_t reply)
{
   if (check_read_preconditions(dvdi))
   {
      if (length > output_length)
      {
         common_log(DI_LOG(COMMON_LOG_LWARNING),
               "Detected an attempt to read more data from the DVD than what fits inside the out "
               "buffer. Clamping.");
         length = output_length;
      }

      /* Many Wii games intentionally try to read from an offset which is just past the end of a
       * regular DVD but just before the end of a DVD-R, displaying "Error #001" and failing to boot
       * if the read succeeds, so it's critical that we set the correct error code for such reads.
       * See https://wiibrew.org/wiki//dev/di#0x8D_DVDLowUnencryptedRead for details on Error
       * #001. */
      if (dvd_offset + length <= dvdi->disc_end_offset)
      {
         schedule_reads(dvdi, dvd_offset, length, partition, output_address, reply);
         return;
      }
      dvdi->error = DVD_ERROR_BLOCK_OOB;
   }
   schedule_finish_soon(dvdi, reply, DVD_INTERRUPT_ERROR);
}

static void note_read(dvd_interface_t *dvdi)
{
   if (dvdi->drive_state == DVD_DRIVE_READY_NO_READS_MADE)
      dvdi->drive_state = DVD_DRIVE_READY;
}

void dvdi_perform_decrypting_read(dvd_interface_t *dvdi, u32 position, u32 length,
      u32 output_address, u64 partition, dvd_reply_t reply)
{
   note_read(dvdi);
   execute_read(dvdi, (u64)position << 2, output_address, length, length, partition, reply);
}

void dvdi_force_out_of_bounds_read(dvd_interface_t *dvdi, dvd_reply_t reply)
{
   common_log(DI_LOG(COMMON_LOG_LINFO), "Forcing an out-of-bounds disc read.");
   note_read(dvdi);
   dvdi->error = DVD_ERROR_BLOCK_OOB;
   schedule_finish_soon(dvdi, reply, DVD_INTERRUPT_ERROR);
}

/* ---- The commands. One is done at once but for its interrupt, which comes later. */

static dvd_interrupt_t command_error(
      dvd_interface_t *dvdi, dvd_drive_error_t error, const char *what)
{
   common_log(DI_LOG(COMMON_LOG_LERROR), "%s (%08x %08x %08x)", what, (unsigned)dvdi->command[0],
         (unsigned)dvdi->command[1], (unsigned)dvdi->command[2]);
   dvdi->error = error;
   return DVD_INTERRUPT_ERROR;
}

/* Some GC games only, but exists on the Wii:
 * (command 0 >> 16) & 0xFF = Subcommand
 * command 1 << 2           = Offset on disc
 * command 2                = Length of the stream */
static dvd_interrupt_t audio_stream(dvd_interface_t *dvdi)
{
   if (!check_read_preconditions(dvdi))
      return DVD_INTERRUPT_ERROR;
   if (!dvdi->enable_dtk)
      return command_error(dvdi, DVD_ERROR_NO_AUDIO_BUF,
            "Attempted to change playing audio while audio is disabled!");
   note_read(dvdi);

   switch ((dvdi->command[0] >> 16) & 0xFF)
   {
   case 0x00:
   {
      const u64 offset = (u64)dvdi->command[1] << 2;
      const u32 length = dvdi->command[2];
      common_log(DI_LOG(COMMON_LOG_LINFO), "(Audio) Start stream: offset: %08x * 4 length: %08x",
            (unsigned)dvdi->command[1], (unsigned)length);

      if (offset == 0 && length == 0)
         dvdi->stop_at_track_end = true;
      else if (!dvdi->stop_at_track_end)
      {
         dvdi->next_start  = offset;
         dvdi->next_length = length;
         if (!dvdi->stream)
         {
            dvdi->current_start  = offset;
            dvdi->current_length = length;
            dvdi->audio_position = offset;
            stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
            dvdi->stream = true;
         }
      }
      break;
   }

   case 0x01:
      common_log(DI_LOG(COMMON_LOG_LINFO), "(Audio) Stop stream");
      dvdi->stop_at_track_end = false;
      dvdi->stream            = false;
      break;

   default:
      return command_error(dvdi, DVD_ERROR_INVALID_AUDIO_COMMAND, "Invalid audio command!");
   }
   return DVD_INTERRUPT_TRANSFER_COMPLETE;
}

static dvd_interrupt_t request_audio_status(dvd_interface_t *dvdi)
{
   if (!check_read_preconditions(dvdi))
      return DVD_INTERRUPT_ERROR;
   if (!dvdi->enable_dtk)
      return command_error(dvdi, DVD_ERROR_NO_AUDIO_BUF,
            "Attempted to request audio status while audio is disabled!");

   switch ((dvdi->command[0] >> 16) & 0xFF)
   {
   case 0x00: /* Returns streaming status */
      dvdi->immediate = dvdi->stream ? 1 : 0;
      break;
   case 0x01: /* Returns the current offset */
      dvdi->immediate = (u32)(common_align_down_u64(dvdi->audio_position, 0x8000) >> 2);
      break;
   case 0x02: /* Returns the start offset */
      dvdi->immediate = (u32)(dvdi->current_start >> 2);
      break;
   case 0x03: /* Returns the total length */
      dvdi->immediate = dvdi->current_length;
      break;
   default:
      return command_error(
            dvdi, DVD_ERROR_INVALID_AUDIO_COMMAND, "Invalid audio status command!");
   }
   common_log(DI_LOG(COMMON_LOG_LINFO), "(Audio): Stream Status %u: %08x",
         (unsigned)((dvdi->command[0] >> 16) & 0xFF), (unsigned)dvdi->immediate);
   return DVD_INTERRUPT_TRANSFER_COMPLETE;
}

/* GC uses this, and the Wii can use it to configure GC games.
 *
 * The IPL uses this command to enable or disable DTK audio depending on the value of byte 0x8 in
 * the disc header. See http://www.crazynation.org/GC/GC_DD_TECH/GCTech.htm for more info. The link
 * is dead, but you can access the page using the Wayback Machine at archive.org.
 *
 * This command can only be used immediately after reading the disc ID, before any other reads. Too
 * early, and you get NO_DISC_ID. Too late, and you get INVALID_PERIOD. It can be called multiple
 * times, as long as the drive is in the READY_NO_READS_MADE state. Calling it does not exit that
 * state. */
static dvd_interrupt_t audio_buffer_config(dvd_interface_t *dvdi)
{
   if (!check_read_preconditions(dvdi))
      return DVD_INTERRUPT_ERROR;
   if (dvdi->drive_state == DVD_DRIVE_READY)
      return command_error(dvdi, DVD_ERROR_INVALID_PERIOD,
            "Attempted to change DTK configuration after a read has been made!");
   dvdi_audio_buffer_config(dvdi, (dvdi->command[0] >> 16) & 1, dvdi->command[0] & 0xf);
   return DVD_INTERRUPT_TRANSFER_COMPLETE;
}

static void stop_motor(dvd_interface_t *dvdi)
{
   const bool eject       = (dvdi->command[0] & (1 << 17)) != 0;
   const bool kill        = (dvdi->command[0] & (1 << 20)) != 0;
   const bool force_eject = eject && !kill;
   common_log(DI_LOG(COMMON_LOG_LINFO), "DVDLowStopMotor%s%s", eject ? " eject" : "",
         kill ? " kill!" : "");

   if (dvdi->drive_state == DVD_DRIVE_READY ||
         dvdi->drive_state == DVD_DRIVE_READY_NO_READS_MADE ||
         dvdi->drive_state == DVD_DRIVE_DISC_ID_NOT_READ)
      dvdi->drive_state = DVD_DRIVE_MOTOR_STOPPED;

   if (config_get_bool(&MAIN_AUTO_DISC_CHANGE) && dvdi->auto_disc_change_paths.count &&
         dvdt_is_inserted_disc_running(core_system_dvd_thread(dvdi->system)))
   {
      ct_schedule_event(core_system_timing(dvdi->system),
            force_eject ? 0 : ticks_per_second(dvdi) / 2, dvdi->event_auto_change_disc, 0,
            CT_FROM_CPU);
      core_display_message("Changing discs automatically...");
   }
   else if (force_eject)
      dvdi_eject_disc(dvdi, DVD_EJECT_SOFTWARE);
}

/* The commands that only read registers, or write them and a bit of memory */
static dvd_interrupt_t execute_plain_command(dvd_interface_t *dvdi)
{
   memory_manager_t *const memory = core_system_memory(dvdi->system);

   switch (dvdi->command[0] >> 24)
   {
   case DI_INQUIRY: /* Used by both GC and Wii */
      /* (shuffle2) Taken from my Wii */
      mem_write_u32(memory, 0x00000002, dvdi->dma_address);     /* Revision level, device code */
      mem_write_u32(memory, 0x20060526, dvdi->dma_address + 4); /* Release date */
      mem_write_u32(memory, 0x41000000, dvdi->dma_address + 8); /* Version */
      common_log(DI_LOG(COMMON_LOG_LINFO), "DVDLowInquiry (Buffer %#010x, %#x)",
            (unsigned)dvdi->dma_address, (unsigned)dvdi->dma_length);
      break;

   case DI_READ: /* one with no such subcommand */
      common_log(DI_LOG(COMMON_LOG_LERROR), "Unknown read subcommand: %08x",
            (unsigned)dvdi->command[0]);
      break;

   case DI_SEEK: /* Used by both GC and Wii. Currently unimplemented */
      common_log(DI_LOG(COMMON_LOG_LINFO), "Seek: offset=%08x * 4 (ignoring)",
            (unsigned)dvdi->command[1]);
      break;

   case DI_READ_BCA: /* Wii-exclusive */
      common_log(DI_LOG(COMMON_LOG_LWARNING),
            "DVDLowReadDiskBca - supplying dummy data to appease NSMBW");
      /* NSMBW checks that the first 0x33 bytes of the BCA are 0, then it expects a 1. Most (all?)
       * other games have 0x34 0's at the start of the BCA, but don't actually read it. NSMBW
       * doesn't care about the other 12 bytes (which contain manufacturing data?)
       * TODO: Read the .bca file that cleanrip generates, if it exists */
      mem_memset(memory, dvdi->dma_address, 0, 0x40);
      mem_write_u8(memory, 1, dvdi->dma_address + 0x33);
      break;

   case DI_REQUEST_ERROR: /* Used by both GC and Wii */
   {
      const u32 state =
            dvdi->drive_state == DVD_DRIVE_READY ? 0 : (u32)dvdi->drive_state - 1;
      dvdi->immediate = (state << 24) | dvdi->error;
      dvdi->error     = DVD_ERROR_NONE;
      common_log(DI_LOG(COMMON_LOG_LINFO), "Requesting error... (%#010x)",
            (unsigned)dvdi->immediate);
      break;
   }

   case DI_AUDIO_STREAM:
      return audio_stream(dvdi);
   case DI_REQUEST_AUDIO_STATUS: /* as the former */
      return request_audio_status(dvdi);
   case DI_AUDIO_BUFFER_CONFIG:
      return audio_buffer_config(dvdi);

   case DI_STOP_MOTOR: /* Used by both GC and Wii */
      stop_motor(dvdi);
      break;

   /* 1: "MATSHITA" 2: "DVD-GAME". Can only be used through direct access. It doesn't seem to work
    * on the Wii. */
   case DI_DEBUG_UNLOCK:
      common_log(DI_LOG(COMMON_LOG_LINFO), "Unlock (%08x %08x %08x)", (unsigned)dvdi->command[0],
            (unsigned)dvdi->command[1], (unsigned)dvdi->command[2]);
      break;

   /* These do not work here: the first two are only in patched drive firmware, and used by libogc.
    * The next one does not work on retail discs/drives, and retail games send it to see if they are
    * running on real retail hw. The rest are the Wii's, but for the debug commands (see yagcd),
    * which can only be used through direct access and only after unlocked. */
   case DI_SET_EXTENSION:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "SetExtension");
   case DI_SET_STATUS:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "SetStatus");
   case DI_REPORT_KEY:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowReportKey");
   case DI_READ_DVD_METADATA:
      return command_error(
            dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowReadDvdPhysical, Copyright or DiscKey");
   case DI_READ_DVD:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowReadDvd");
   case DI_READ_DVD_CONFIG:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowReadDvdConfig");
   case DI_STOP_LASER:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowStopLaser");
   case DI_OFFSET:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowOffset");
   case DI_REQUEST_DISC_STATUS:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowRequestDiscStatus");
   case DI_REQUEST_RETRY_NUMBER:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowRequestRetryNumber");
   case DI_SET_MAXIMUM_ROTATION:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowSetMaximumRotation");
   case DI_SER_MEAS_CONTROL:
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "DVDLowSerMeasControl");
   case DI_DEBUG:
      return command_error(
            dvdi, DVD_ERROR_INVALID_COMMAND, "Unsupported DVD Drive debug command");

   default:
      di_alert("%s %08x - fatal error", "Unknown DVD command", dvdi->command[0]);
      return command_error(dvdi, DVD_ERROR_INVALID_COMMAND, "Unknown command");
   }
   return DVD_INTERRUPT_TRANSFER_COMPLETE;
}

void dvdi_execute_command(dvd_interface_t *dvdi, dvd_reply_t reply)
{
   dvd_interrupt_t interrupt;

   if (core_system_is_triforce())
   {
      if (am_mediaboard_execute(
                dvdi->command, &dvdi->immediate, dvdi->dma_address, dvdi->dma_length))
      {
         /* Transfer is done */
         dvdi->control &= ~DI_CONTROL_TSTART;
         dvdi->dma_address += dvdi->dma_length;
         dvdi->dma_length = 0;
         generate_interrupt(dvdi, DVD_INTERRUPT_TRANSFER_COMPLETE);
         dvdi->error = DVD_ERROR_NONE;
         return;
      }
      /* Normal read command pass on to normal handling */
      dvdi->command[0] <<= 24;
   }

   /* It needs access to the error code set by the previous command */
   if (dvdi->command[0] >> 24 != DI_REQUEST_ERROR)
      dvdi->error = DVD_ERROR_NONE;

   /* DMA Read from Disc. Only used through direct access on GC; direct use is prohibited by IOS
    * (which uses it internally) */
   if (dvdi->command[0] >> 24 == DI_READ && (dvdi->command[0] & 0xFF) == 0x00)
   {
      common_log(DI_LOG(COMMON_LOG_LINFO),
            "Read: DVDOffset=%08x * 4, DMABuffer = %08x, SrcLength = %08x, DMALength = %08x",
            (unsigned)dvdi->command[1], (unsigned)dvdi->dma_address, (unsigned)dvdi->command[2],
            (unsigned)dvdi->dma_length);
      note_read(dvdi);
      execute_read(dvdi, (u64)dvdi->command[1] << 2, dvdi->dma_address, dvdi->command[2],
            dvdi->dma_length, DISC_PARTITION_NONE, reply);
      return;
   }
   if (dvdi->command[0] >> 24 == DI_READ && (dvdi->command[0] & 0xFF) == 0x40)
   {
      common_log(DI_LOG(COMMON_LOG_LINFO), "Read DiscID: buffer %08x",
            (unsigned)dvdi->dma_address);
      /* The first disc ID reading is required before DTK can be configured. If the disc ID is read
       * again (or any other read occurs), it no longer can be configured. */
      if (dvdi->drive_state == DVD_DRIVE_DISC_ID_NOT_READ)
         dvdi->drive_state = DVD_DRIVE_READY_NO_READS_MADE;
      else
         note_read(dvdi);
      execute_read(
            dvdi, 0, dvdi->dma_address, 0x20, dvdi->dma_length, DISC_PARTITION_NONE, reply);
      return;
   }

   interrupt = execute_plain_command(dvdi);
   schedule_finish_soon(dvdi, reply, interrupt);
}

/* ---- */

void dvdi_construct(dvd_interface_t *dvdi, core_system_t *system)
{
   memset(dvdi, 0, sizeof(*dvdi));
   stream_adpcm_reset_filter(&dvdi->adpcm_decoder);
   path_list_init(&dvdi->disc_path_to_insert);
   path_list_init(&dvdi->auto_disc_change_paths);
   dvdi->system = system;
}

void dvdi_destroy(dvd_interface_t *dvdi)
{
   path_list_free(&dvdi->disc_path_to_insert);
   path_list_free(&dvdi->auto_disc_change_paths);
}

void dvdi_init(dvd_interface_t *dvdi)
{
   core_timing_t *const timing = core_system_timing(dvdi->system);

   dvdt_start(core_system_dvd_thread(dvdi->system));

   dvdi->status      = 0;
   dvdi->cover       = 1; /* Disc Channel relies on cover being open when no disc is inserted */
   dvdi->command[0]  = 0;
   dvdi->command[1]  = 0;
   dvdi->command[2]  = 0;
   dvdi->dma_address = 0;
   dvdi->dma_length  = 0;
   dvdi->control     = 0;
   dvdi->immediate   = 0;
   dvdi->config      = 1; /* Disable bootrom descrambler */

   dvdi_reset_drive(dvdi, false);

   dvdi->event_auto_change_disc =
         ct_register_event(timing, "AutoChangeDisc", auto_change_disc_callback);
   dvdi->event_eject_disc  = ct_register_event(timing, "EjectDisc", eject_disc_callback);
   dvdi->event_insert_disc = ct_register_event(timing, "InsertDisc", insert_disc_callback);
   dvdi->event_finish_executing_command =
         ct_register_event(timing, "FinishExecutingCommand", finish_executing_command_callback);

   schedule_finish(dvdi, 0, DVD_REPLY_DTK, DVD_INTERRUPT_TRANSFER_COMPLETE);

   if (core_system_is_triforce())
   {
      am_mediaboard_init(dvdi->system);

      /* The Triforce IPL expects the cover to be closed */
      dvdi->cover = 0;
      /* The Triforce IPL checks this bit to set the physical memory to either 50MB(unset) or
       * 24MB(set) */
      dvdi->config |= 8;
   }
}

void dvdi_shutdown(dvd_interface_t *dvdi)
{
   dvdt_stop(core_system_dvd_thread(dvdi->system));
   if (core_system_is_triforce())
      am_mediaboard_shutdown();
}

/* As a string was: its length, then its characters. */
static void do_path_to_insert(path_list_t *list, pointer_wrap_t *p)
{
   u32 length = 0;

   if (pointer_wrap_is_read(p))
   {
      const u8 *const path = pointer_wrap_do_external(p, &length);
      path_list_clear(list);
      if (pointer_wrap_is_read(p) && length)
         path_list_add_len(list, (const char*)path, length);
      return;
   }

   if (list->count)
      length = (u32)strlen(path_list_get(list, 0));
   POINTER_WRAP_DO(p, length);
   /* Only read from when writing or measuring */
   if (length)
      pointer_wrap_do(p, (void*)path_list_get(list, 0), length);
}

void dvdi_do_state(dvd_interface_t *dvdi, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, dvdi->status);
   POINTER_WRAP_DO(p, dvdi->cover);
   POINTER_WRAP_DO(p, dvdi->command);
   POINTER_WRAP_DO(p, dvdi->dma_address);
   POINTER_WRAP_DO(p, dvdi->dma_length);
   POINTER_WRAP_DO(p, dvdi->control);
   POINTER_WRAP_DO(p, dvdi->immediate);
   POINTER_WRAP_DO(p, dvdi->config);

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
   POINTER_WRAP_DO(p, dvdi->error);

   POINTER_WRAP_DO(p, dvdi->read_buffer_start_time);
   POINTER_WRAP_DO(p, dvdi->read_buffer_end_time);
   POINTER_WRAP_DO(p, dvdi->read_buffer_start_offset);
   POINTER_WRAP_DO(p, dvdi->read_buffer_end_offset);

   do_path_to_insert(&dvdi->disc_path_to_insert, p);

   dvdt_do_state(core_system_dvd_thread(dvdi->system), p);

   POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histl1);
   POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histl2);
   POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histr1);
   POINTER_WRAP_DO(p, dvdi->adpcm_decoder.histr2);

   if (core_system_is_triforce())
   {
      am_mediaboard_do_state(p);
      pointer_wrap_do_marker(p, "AMMediaboard");
   }
}
