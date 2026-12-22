/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_INPUT_C_H
#define DOLPHIN_LIBRETRO_INPUT_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whether the port's Wiimote takes its motion and pointer from the VR controller */
bool libretro_input_uses_vr_motion(unsigned port);
/* The VR controller's motion for the port's Wiimote: acceleration in m/s^2 and rotation in rad/s
 * in the Wiimote's axes, and the pointer within -1 to 1 */
void libretro_input_set_vr_motion(unsigned port, const float accel[3], const float gyro[3],
                                  const float point[2]);

RETRO_END_DECLS

#endif
