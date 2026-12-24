/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_JVSIO_H
#define CORE_HW_TRIFORCE_JVSIO_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/Triforce/IOPorts.h"
#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

typedef enum jvs_io_model
{
   JVS_IO_NAMCO_FCA,     /* Mario Kart GP and GP2 */
   JVS_IO_SEGA_837_13551, /* Virtua Striker 4 and others */
   JVS_IO_SEGA_837_13844 /* F-Zero AX (Deluxe) */
} jvs_io_model_t;

/* A frame is at most 3 header bytes, 255 more and a checksum; the rest is room for a frame that
 * overflows, which is cut back to its header. */
#define JVS_MAX_RESPONSE_SIZE 1024u

/* A "JAMMA Video Standard" I/O board */
typedef struct jvs_io_board
{
   tri_serial_t base; /* first */
   jvs_io_model_t model;
   tri_ports_t *ports; /* lent */
   u8 address;         /* 0 == not yet assigned. */

   /* The last response, without the byte before it and unescaped */
   u32 response_size;
   u8 response[JVS_MAX_RESPONSE_SIZE];

   u16 coin_counts[TRI_COIN_SLOTS];
   bool coin_states[TRI_COIN_SLOTS]; /* as of the last update */
} jvs_io_board_t;

/* Freed with tri_serial_free */
jvs_io_board_t *jvs_io_board_new(jvs_io_model_t model, tri_ports_t *ports);
void jvs_io_board_update(jvs_io_board_t *board);
void jvs_io_board_do_state(jvs_io_board_t *board, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
