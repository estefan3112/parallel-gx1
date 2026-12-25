/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_DVD_INTERFACE_C_H
#define CORE_HW_DVD_DVD_INTERFACE_C_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct es_blob;

/* The disc interface (DVDInterface.h) and the thread that reads the disc (DVDThread.h), for C: what
 * IOS and the registers use of them */
typedef struct dvd_interface dvd_interface_t;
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

void dvdi_init(dvd_interface_t *dvdi);
void dvdi_shutdown(dvd_interface_t *dvdi);
void dvdi_do_state(dvd_interface_t *dvdi, struct pointer_wrap *p);
void dvdi_register_mmio(dvd_interface_t *dvdi, struct mmio_mapping *mmio, uint32_t base,
      bool is_wii);

void dvdi_reset_drive(dvd_interface_t *dvdi, bool spinup);
void dvdi_eject_disc(dvd_interface_t *dvdi, dvd_eject_cause_t cause);

bool dvdi_is_disc_inside(const dvd_interface_t *dvdi);
/* Returns true and calls boot_set_running_game if both of the
 * following conditions are true:
 * - A disc is inserted
 * - title_id is NULL, or the disc's title ID */
bool dvdi_update_running_game_metadata(dvd_interface_t *dvdi, const uint64_t *title_id);
void dvdi_set_interrupt_enabled(dvd_interface_t *dvdi, dvd_interrupt_t interrupt, bool enabled);
void dvdi_clear_interrupt(dvd_interface_t *dvdi, dvd_interrupt_t interrupt);

/* The command in the registers, for IOS simpler than how it is done on hardware */
void dvdi_execute_command(dvd_interface_t *dvdi, dvd_reply_t reply);
/* Reads from a partition, which is its offset, to emulated memory, decrypted only where the image
 * is encrypted; position is a quarter of the offset in it */
void dvdi_perform_decrypting_read(dvd_interface_t *dvdi, uint32_t position, uint32_t length,
      uint32_t output_address, uint64_t partition, dvd_reply_t reply);
/* As a read past the end of the disc, for Error #001 checks of images that have data there */
void dvdi_force_out_of_bounds_read(dvd_interface_t *dvdi, dvd_reply_t reply);

bool dvdt_has_disc(const dvd_thread_t *dvdt);
/* Length bytes from offset of a GameCube disc into to, on the CPU thread, done when it returns:
 * lent from the image where it can be, else read by the DVD thread straight into to while the
 * CPU thread waits for it, as it waits for any read that is due. No emulated time passes and the
 * drive is not told. False when there is no disc or the read fails. */
bool dvdt_read_now(dvd_thread_t *dvdt, uint8_t *to, uint64_t dvd_offset, uint32_t length);
/* The TMD and the ticket of the partition at that offset, lent by the disc that is in the drive */
const struct es_blob *dvdt_tmd(dvd_thread_t *dvdt, uint64_t partition);
const struct es_blob *dvdt_ticket(dvd_thread_t *dvdt, uint64_t partition);

RETRO_END_DECLS

#endif
