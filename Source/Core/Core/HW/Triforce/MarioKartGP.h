/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_MARIO_KART_GP_H
#define CORE_HW_TRIFORCE_MARIO_KART_GP_H

#include <retro_common_api.h>

#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

struct GCPadStatus;
struct tri_ports;

/* The FFB wheel of Mario Kart GP and GP2 */
typedef struct mario_kart_wheel
{
   tri_serial_t base; /* first */
   u8 init_state;
} mario_kart_wheel_t;

/* Freed with tri_serial_free */
mario_kart_wheel_t *mario_kart_wheel_new(void);
void mario_kart_wheel_update(mario_kart_wheel_t *wheel);
void mario_kart_wheel_do_state(mario_kart_wheel_t *wheel, struct pointer_wrap *p);

/* The game's inputs, and its outputs with the bits that were set and cleared in them */
void mario_kart_update_ports(struct tri_ports *ports, const struct GCPadStatus *pad);
void mario_kart_outputs_changed(mario_kart_wheel_t *wheel, const u8 *bits_set,
      const u8 *bits_cleared);

RETRO_END_DECLS

#endif
