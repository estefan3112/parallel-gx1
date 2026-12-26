/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_DVD_INTERFACE_H
#define CORE_HW_DVD_DVD_INTERFACE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/PathList.h"
#include "Core/HW/StreamADPCM.h"
#include "Core/SystemC.h"
#include "DiscIO/VolumeC.h"

RETRO_BEGIN_DECLS

/* The disc interface and the drive behind it; the thread that reads the disc is in DVDThread.h.
 * All of it is the CPU thread's. */

struct ct_event_type;
struct mmio_mapping;
struct pointer_wrap;
typedef struct dvd_thread dvd_thread_t;

/* What the interface interrupts for */
typedef enum dvd_interrupt
{
   DVD_INTERRUPT_ERROR = 0,
   DVD_INTERRUPT_TRANSFER_COMPLETE = 1,
   DVD_INTERRUPT_BREAK = 2,
   DVD_INTERRUPT_COVER = 3
} dvd_interrupt_t;

/* Whom a command is for, as savestates have it */
typedef uint32_t dvd_reply_t;
#define DVD_REPLY_NONE 0u
#define DVD_REPLY_INTERRUPT 1u
#define DVD_REPLY_IOS 2u
#define DVD_REPLY_DTK 3u
/* dvdt_read_now's: read straight into the caller's buffer, which it waits for */
#define DVD_REPLY_DIRECT 4u

typedef enum dvd_eject_cause
{
   DVD_EJECT_USER,
   DVD_EJECT_SOFTWARE
} dvd_eject_cause_t;

/* Disc drive state. Reported in error codes as 0 for DVD_DRIVE_READY, and value-1 for the rest
 * (i.e. READY and READY_NO_READS_MADE are both reported as 0) */
typedef u8 dvd_drive_state_t;
#define DVD_DRIVE_READY                0
#define DVD_DRIVE_READY_NO_READS_MADE  1
#define DVD_DRIVE_COVER_OPENED         2
#define DVD_DRIVE_DISC_CHANGE_DETECTED 3
#define DVD_DRIVE_NO_MEDIUM_PRESENT    4
#define DVD_DRIVE_MOTOR_STOPPED        5
#define DVD_DRIVE_DISC_ID_NOT_READ     6

/* Actual drive error codes, which fill the remaining 3 bytes. Numbers more or less match a SCSI
 * sense key (1 nybble) followed by SCSI ASC/ASCQ (2 bytes). */
typedef u32 dvd_drive_error_t;
#define DVD_ERROR_NONE                  0x00000u
#define DVD_ERROR_MOTOR_STOPPED         0x20400u
#define DVD_ERROR_NO_DISC_ID            0x20401u /* Disk ID not read. */
#define DVD_ERROR_MEDIUM_NOT_PRESENT    0x23a00u /* Medium not present / Cover opened. */
#define DVD_ERROR_SEEK_NOT_DONE         0x30200u /* No seek complete. */
#define DVD_ERROR_READ                  0x31100u /* Unrecovered read error. */
#define DVD_ERROR_PROTOCOL              0x40800u /* Transfer protocol error. */
#define DVD_ERROR_INVALID_COMMAND       0x52000u /* Invalid command operation code. */
#define DVD_ERROR_NO_AUDIO_BUF          0x52001u /* Audio Buffer not set. */
#define DVD_ERROR_BLOCK_OOB             0x52100u /* Logical block address out of bounds. */
#define DVD_ERROR_INVALID_FIELD         0x52400u /* Invalid field in command packet. */
#define DVD_ERROR_INVALID_AUDIO_COMMAND 0x52401u
#define DVD_ERROR_INVALID_PERIOD        0x52402u /* Configuration out of permitted period. */
#define DVD_ERROR_END_OF_USER_AREA      0x56300u /* End of user area encountered on this track. */
#define DVD_ERROR_MEDIUM_CHANGED        0x62800u /* Medium may have changed. */
#define DVD_ERROR_MEDIUM_REMOVAL        0xb5a01u /* Operator medium removal request. */

typedef struct dvd_interface
{
   /* Hardware registers, in the order states have them */
   u32 status;       /* DISR */
   u32 cover;        /* DICVR */
   u32 command[3];   /* DICMDBUF */
   u32 dma_address;  /* DIMAR */
   u32 dma_length;   /* DILENGTH */
   u32 control;      /* DICR */
   u32 immediate;    /* DIIMMBUF */
   u32 config;       /* DICFG */

   stream_adpcm_t adpcm_decoder;

   /* The disc's streamed audio (DTK) */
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
   dvd_drive_state_t drive_state;
   dvd_drive_error_t error;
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
   struct ct_event_type *event_finish_executing_command;
   struct ct_event_type *event_auto_change_disc;
   struct ct_event_type *event_eject_disc;
   struct ct_event_type *event_insert_disc;

   core_system_t *system;
} dvd_interface_t;

void dvdi_construct(dvd_interface_t *dvdi, core_system_t *system);
void dvdi_destroy(dvd_interface_t *dvdi);
void dvdi_init(dvd_interface_t *dvdi);
void dvdi_shutdown(dvd_interface_t *dvdi);
void dvdi_do_state(dvd_interface_t *dvdi, struct pointer_wrap *p);
void dvdi_register_mmio(dvd_interface_t *dvdi, struct mmio_mapping *mmio, u32 base, bool is_wii);

/* Resets state on the MN102 chip in the drive itself, but not the DI registers exposed on the
 * emulated device, or any inserted disc. */
void dvdi_reset_drive(dvd_interface_t *dvdi, bool spinup);

/* Takes disc, NULL for none; the auto disc change paths are kept when NULL */
void dvdi_set_disc(dvd_interface_t *dvdi, disc_volume_t *disc,
      const path_list_t *auto_disc_change_paths);
void dvdi_eject_disc(dvd_interface_t *dvdi, dvd_eject_cause_t cause);
/* Ejects the one there is, and inserts the other a second later */
void dvdi_change_disc(dvd_interface_t *dvdi, const char *new_path);
bool dvdi_is_disc_inside(const dvd_interface_t *dvdi);
/* Returns true and tells the settings which game runs if both of the following conditions are
 * true:
 * - A disc is inserted
 * - title_id is NULL, or the disc's title ID */
bool dvdi_update_running_game_metadata(dvd_interface_t *dvdi, const u64 *title_id);

void dvdi_set_interrupt_enabled(dvd_interface_t *dvdi, dvd_interrupt_t interrupt, bool enabled);
void dvdi_clear_interrupt(dvd_interface_t *dvdi, dvd_interrupt_t interrupt);

/* Exposed for use by emulated BS2; does not perform any checks on drive state */
void dvdi_audio_buffer_config(dvd_interface_t *dvdi, bool enable_dtk, u8 dtk_buffer_length);
void dvdi_set_drive_state(dvd_interface_t *dvdi, dvd_drive_state_t state);
void dvdi_set_drive_error(dvd_interface_t *dvdi, dvd_drive_error_t error);

/* The command in the registers, for IOS simpler than how it is done on hardware */
void dvdi_execute_command(dvd_interface_t *dvdi, dvd_reply_t reply);
/* Reads from a partition, which is its offset, to emulated memory, decrypted only where the image
 * is encrypted; position is a quarter of the offset in it */
void dvdi_perform_decrypting_read(dvd_interface_t *dvdi, u32 position, u32 length,
      u32 output_address, u64 partition, dvd_reply_t reply);
/* As a read past the end of the disc, for Error #001 checks of images that have data there */
void dvdi_force_out_of_bounds_read(dvd_interface_t *dvdi, dvd_reply_t reply);

/* Used by DVDThread, with what was read. It is the only one with DVD_REPLY_NONE, and with data for
 * DVD_REPLY_DTK. */
void dvdi_finish_executing_command(dvd_interface_t *dvdi, dvd_reply_t reply,
      dvd_interrupt_t interrupt, s64 cycles_late, const u8 *data, size_t size);

RETRO_END_DECLS

#endif
