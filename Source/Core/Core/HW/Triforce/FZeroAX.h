/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_F_ZERO_AX_H
#define CORE_HW_TRIFORCE_F_ZERO_AX_H

#include <retro_common_api.h>

#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

struct GCPadStatus;
struct tri_ports;

/* The FFB wheel of F-Zero AX and F-Zero AX Monster */
typedef struct f_zero_wheel
{
   tri_serial_t base; /* first */
   u8 init_state;
   s8 servo_position;
} f_zero_wheel_t;

/* Freed with tri_serial_free */
f_zero_wheel_t *f_zero_wheel_new(void);
void f_zero_wheel_update(f_zero_wheel_t *wheel);
void f_zero_wheel_do_state(f_zero_wheel_t *wheel, struct pointer_wrap *p);

/* The inputs both games have, then each one's own: of the seat's motion, and of the Monster's */
void f_zero_update_ports(struct tri_ports *ports, const struct GCPadStatus *pad);
void f_zero_update_seat(struct tri_ports *ports);
void f_zero_update_monster(struct tri_ports *ports);
void f_zero_outputs_changed(const u8 *bits_set, const u8 *bits_cleared);

RETRO_END_DECLS

#endif
