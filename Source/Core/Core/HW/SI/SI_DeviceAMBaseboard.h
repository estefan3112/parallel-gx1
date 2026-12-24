/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_AM_BASEBOARD_H
#define CORE_HW_SI_SI_DEVICE_AM_BASEBOARD_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The Triforce's (GC-AM) baseboard on a controller port, with what is connected to it: the JVS I/O
 * board, and the devices on its serial ports, by the running game */
typedef struct am_baseboard am_baseboard_t;

am_baseboard_t *am_baseboard_new(void);
/* NULL is let be */
void am_baseboard_free(am_baseboard_t *board);
void am_baseboard_do_state(am_baseboard_t *board, struct pointer_wrap *p);

/* The request in buffer, which is of SI_BUFFER_SIZE, is answered there: the size of the response, 0
 * where it is not ready, or -1 for none. Bit n of baseboards is whether port n has a baseboard. */
int am_baseboard_run_buffer(am_baseboard_t *board, u8 *buffer, int request_length,
      u32 baseboards);

RETRO_END_DECLS

#endif
