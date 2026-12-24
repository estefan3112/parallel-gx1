/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Based on: https://github.com/GXTX/YACardEmu
 * Copyright (C) 2020-2023 wutno (https://github.com/GXTX)
 * Copyright (C) 2022-2023 tugpoat (https://github.com/tugpoat)
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_MAGCARD_MAGNETIC_CARD_READER_H
#define CORE_HW_MAGCARD_MAGNETIC_CARD_READER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

#define MAG_CARD_TRACK_SIZE 69u /* A nice amount of data. */
#define MAG_CARD_TRACKS 3u

/* A packet's size is a byte, so neither its parameters nor a response's data are longer. */
#define MAG_CARD_MAX_DATA 256u

typedef struct mag_card_track
{
   bool is_present;
   u8 data[MAG_CARD_TRACK_SIZE];
} mag_card_track_t;

/* The magnetic card readers. Their kinds are the models: CRP-1231BR-10, which has a shutter, of
 * F-Zero AX, and CRP-1231LR-10NAB of Mario Kart Arcade GP and GP2. */
typedef struct mag_card_reader
{
   tri_serial_t base; /* first */

   /* Not part of the reader's state */
   bool inserts_card;            /* once it can be */
   bool reports_empty_dispenser;

   /* Sent in every response to an enquiry: where the card is, the error, and what of the job */
   u8 position;
   u8 error;
   u8 job;
   /* TODO: What's the default value on just powered up hardware ? */
   u8 command;
   u32 response_size;
   u8 response[MAG_CARD_MAX_DATA];

   /* The command being processed: its parameters, and how far it is. 0 == not running a command.
    * TODO: Change this to emulated milliseconds or something. */
   s32 step;
   u32 parameters_size;
   u8 parameters[MAG_CARD_MAX_DATA];

   /* The card's data in memory */
   mag_card_track_t tracks[MAG_CARD_TRACKS];

   /* Used to delay re-insertion of cards after ejection.
    * This avoids having to expose card "Take"/"Insert" actions. */
   DT time_since_machine_moved_card;
   DT time_since_person_moved_card;

   bool is_shutter_open; /* the BR's */

   char path[PATH_MAX_LENGTH]; /* the card's file */
} mag_card_reader_t;

/* One of the two kinds. Freed with tri_serial_free. */
mag_card_reader_t *mag_card_reader_new(tri_serial_kind_t kind);
void mag_card_reader_deinit(mag_card_reader_t *reader);
void mag_card_reader_update(mag_card_reader_t *reader);
void mag_card_reader_do_state(mag_card_reader_t *reader, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
