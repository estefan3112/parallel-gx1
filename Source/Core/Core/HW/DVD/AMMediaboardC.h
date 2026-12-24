/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_AM_MEDIABOARD_C_H
#define CORE_HW_DVD_AM_MEDIABOARD_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whether the running Triforce game wants a higher version of the baseboard's firmware than its
 * backup memory starts with: Virtua Striker 4 and Gekitou Pro Yakyuu */
bool am_mediaboard_game_wants_newer_firmware(void);

RETRO_END_DECLS

#endif
