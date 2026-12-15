// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "Common/BitField.h"
#include "Common/CommonTypes.h"
#include "Common/PathList.h"

#include "Core/HW/StreamADPCM.h"

class PointerWrap;
namespace Core
{
class System;
}  // namespace Core
typedef struct ct_event_type ct_event_type_t;
namespace DiscIO
{
class VolumeDisc;
struct Partition;
}  // namespace DiscIO
typedef struct mmio_mapping mmio_mapping_t;

namespace DVD
{
enum class DICommand : u8
{
  Inquiry = 0x12,
  ReportKey = 0xa4,
  Read = 0xa8,
  Seek = 0xab,
  ReadDVDMetadata = 0xad,
  ReadDVD = 0xd0,
  ReadDVDConfig = 0xd1,
  StopLaser = 0xd2,
  Offset = 0xd9,
  ReadBCA = 0xda,
  RequestDiscStatus = 0xdb,
  RequestRetryNumber = 0xdc,
  SetMaximumRotation = 0xdd,
  SerMeasControl = 0xdf,
  RequestError = 0xe0,
  AudioStream = 0xe1,
  RequestAudioStatus = 0xe2,
  StopMotor = 0xe3,
  AudioBufferConfig = 0xe4,
  Debug = 0xfe,
  DebugUnlock = 0xff,
  Unknown55 = 0x55,
  UnknownEE = 0xee,
};

// Disc drive state.
// Reported in error codes as 0 for Ready, and value-1 for the rest
// (i.e. Ready and ReadyNoReadsMade are both reported as 0)
enum class DriveState : u8
{
  Ready = 0,
  ReadyNoReadsMade = 1,
  CoverOpened = 2,
  DiscChangeDetected = 3,
  NoMediumPresent = 4,
  MotorStopped = 5,
  DiscIdNotRead = 6
};

// Actual drive error codes, which fill the remaining 3 bytes
// Numbers more or less match a SCSI sense key (1 nybble) followed by SCSI ASC/ASCQ (2 bytes).
enum class DriveError : u32
{
  None = 0x00000,                  // No error.
  MotorStopped = 0x20400,          // Motor stopped.
  NoDiscID = 0x20401,              // Disk ID not read.
  MediumNotPresent = 0x23a00,      // Medium not present / Cover opened.
  SeekNotDone = 0x30200,           // No seek complete.
  ReadError = 0x31100,             // Unrecovered read error.
  ProtocolError = 0x40800,         // Transfer protocol error.
  InvalidCommand = 0x52000,        // Invalid command operation code.
  NoAudioBuf = 0x52001,            // Audio Buffer not set.
  BlockOOB = 0x52100,              // Logical block address out of bounds.
  InvalidField = 0x52400,          // Invalid field in command packet.
  InvalidAudioCommand = 0x52401,   // Invalid audio command.
  InvalidPeriod = 0x52402,         // Configuration out of permitted period.
  EndOfUserArea = 0x56300,         // End of user area encountered on this track.
  MediumChanged = 0x62800,         // Medium may have changed.
  MediumRemovalRequest = 0xb5a01,  // Operator medium removal request.
};

enum class DIInterruptType : int
{
  DEINT = 0,
  TCINT = 1,
  BRKINT = 2,
  CVRINT = 3,
};

enum class ReplyType : u32
{
  NoReply,
  Interrupt,
  IOS,
  DTK,
  /* dvdt_read_now's: read straight into the caller's buffer, which it waits for */
  Direct,
};

enum class EjectCause
{
  User,
  Software,
};

// The registers, as the hardware has them
// DI Status Register
union UDISR
{
  u32 Hex = 0;

  BitField<0, 1, u32> BREAK;      // Stop the Device + Interrupt
  BitField<1, 1, u32> DEINTMASK;  // Access Device Error Int Mask
  BitField<2, 1, u32> DEINT;      // Access Device Error Int
  BitField<3, 1, u32> TCINTMASK;  // Transfer Complete Int Mask
  BitField<4, 1, u32> TCINT;      // Transfer Complete Int
  BitField<5, 1, u32> BRKINTMASK;
  BitField<6, 1, u32> BRKINT;  // w 1: clear brkint
  BitField<7, 25, u32> reserved;

  UDISR() = default;
  explicit UDISR(u32 hex) : Hex{hex} {}
};

// DI Cover Register
union UDICVR
{
  u32 Hex = 0;

  BitField<0, 1, u32> CVR;         // 0: Cover closed  1: Cover open
  BitField<1, 1, u32> CVRINTMASK;  // 1: Interrupt enabled
  BitField<2, 1, u32> CVRINT;      // r 1: Interrupt requested w 1: Interrupt clear
  BitField<3, 29, u32> reserved;

  UDICVR() = default;
  explicit UDICVR(u32 hex) : Hex{hex} {}
};

// DI DMA Control Register
union UDICR
{
  u32 Hex = 0;

  BitField<0, 1, u32> TSTART;  // w:1 start   r:0 ready
  BitField<1, 1, u32> DMA;     // 1: DMA Mode
                               // 0: Immediate Mode (can only do Access Register Command)
  BitField<2, 1, u32> RW;      // 0: Read Command (DVD to Memory)  1: Write Command (Memory to DVD)
  BitField<3, 29, u32> reserved;
};

// DI Config Register
union UDICFG
{
  u32 Hex = 0;

  BitField<0, 8, u32> CONFIG;
  BitField<8, 24, u32> reserved;

  UDICFG() = default;
  explicit UDICFG(u32 hex) : Hex{hex} {}
};
}  // namespace DVD

/* The disc interface and the drive behind it. A plain struct and functions on it, as everything
 * here is to be. */
typedef struct dvd_interface
{
  /* Hardware registers */
  DVD::UDISR DISR;
  DVD::UDICVR DICVR;
  u32 DICMDBUF[3];
  u32 DIMAR;
  u32 DILENGTH;
  DVD::UDICR DICR;
  u32 DIIMMBUF;
  DVD::UDICFG DICFG;

  stream_adpcm_t adpcm_decoder;

  /* DTK */
  bool stream;
  bool stop_at_track_end;
  u64 audio_position;
  u64 current_start;
  u32 current_length;
  u64 next_start;
  u32 next_length;
  u32 pending_blocks;
  bool enable_dtk;
  u8 dtk_buffer_length; /* TODO: figure out how this affects the regular buffer */

  /* Disc drive state */
  DVD::DriveState drive_state;
  DVD::DriveError error_code;
  u64 disc_end_offset;

  /* Disc drive timing */
  u64 read_buffer_start_time;
  u64 read_buffer_end_time;
  u64 read_buffer_start_offset;
  u64 read_buffer_end_offset;

  /* Disc changing; the path to insert is a list of none or one, keeping its storage */
  path_list_t disc_path_to_insert;
  path_list_t auto_disc_change_paths;
  unsigned auto_disc_change_index;

  /* Events */
  ct_event_type_t* event_finish_executing_command;
  ct_event_type_t* event_auto_change_disc;
  ct_event_type_t* event_eject_disc;
  ct_event_type_t* event_insert_disc;

  Core::System* system;
} dvd_interface_t;

void dvdi_construct(dvd_interface_t* dvdi, Core::System* system);
void dvdi_destroy(dvd_interface_t* dvdi);

void dvdi_init(dvd_interface_t* dvdi);
void dvdi_reset_drive(dvd_interface_t* dvdi, bool spinup);
void dvdi_shutdown(dvd_interface_t* dvdi);
void dvdi_do_state(dvd_interface_t* dvdi, PointerWrap& p);

void dvdi_register_mmio(dvd_interface_t* dvdi, mmio_mapping_t* mmio, u32 base, bool is_wii);

/* takes disc; the auto disc change paths are kept when NULL */
void dvdi_set_disc(dvd_interface_t* dvdi, DiscIO::VolumeDisc* disc,
                   const path_list_t* auto_disc_change_paths);
bool dvdi_is_disc_inside(const dvd_interface_t* dvdi);
void dvdi_eject_disc(dvd_interface_t* dvdi, DVD::EjectCause cause);
void dvdi_change_disc(dvd_interface_t* dvdi, const char* new_path);
bool dvdi_auto_change_disc(dvd_interface_t* dvdi);

/* Returns true and calls SConfig::SetRunningGameMetadata(Volume&, Partition&) if both of the
 * following conditions are true:
 * - A disc is inserted
 * - title_id is NULL, or the disc's title ID */
bool dvdi_update_running_game_metadata(dvd_interface_t* dvdi, const u64* title_id);

/* Direct access to DI for IOS HLE (simpler to implement than how real IOS accesses DI, and lets
 * us skip encrypting/decrypting in some cases) */
void dvdi_execute_command(dvd_interface_t* dvdi, DVD::ReplyType reply_type);
void dvdi_perform_decrypting_read(dvd_interface_t* dvdi, u32 position, u32 length,
                                  u32 output_address, const DiscIO::Partition& partition,
                                  DVD::ReplyType reply_type);

/* For circumventing Error #001 in DirectoryBlobs, which may have data in the offsets being
 * checked. */
void dvdi_force_out_of_bounds_read(dvd_interface_t* dvdi, DVD::ReplyType reply_type);

/* Exposed for use by emulated BS2; does not perform any checks on drive state */
void dvdi_audio_buffer_config(dvd_interface_t* dvdi, bool enable_dtk, u8 dtk_buffer_length);

void dvdi_set_drive_state(dvd_interface_t* dvdi, DVD::DriveState state);
void dvdi_set_drive_error(dvd_interface_t* dvdi, DVD::DriveError error);

/* Used by DVDThread */
void dvdi_finish_executing_command(dvd_interface_t* dvdi, DVD::ReplyType reply_type,
                                   DVD::DIInterruptType interrupt_type, s64 cycles_late,
                                   const u8* data, size_t size);

/* Used by IOS HLE */
void dvdi_set_interrupt_enabled(dvd_interface_t* dvdi, DVD::DIInterruptType interrupt,
                                bool enabled);
void dvdi_clear_interrupt(dvd_interface_t* dvdi, DVD::DIInterruptType interrupt);
