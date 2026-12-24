/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_USER_ID_H
#define CORE_IOS_NETWORK_KD_KD_USER_ID_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Wii Number of the console with that ID, the generation-th there is of it, for the AREA and
 * the MODEL its setting.txt has. False when it has more digits than there can be. */
bool kd_make_user_id(uint32_t console_id, uint32_t generation, const char *area, const char *model,
      uint64_t *user_id);

RETRO_END_DECLS

#endif
