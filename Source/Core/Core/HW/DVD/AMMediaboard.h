/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_AM_MEDIABOARD_H
#define CORE_HW_DVD_AM_MEDIABOARD_H

/* The Triforce's media board, which is where a GameCube has its disc drive: the game in its DIMM
 * memory, its firmware and settings, and its network. There is one, on the CPU thread. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"
#include "DiscIO/BlobC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

typedef enum am_game_type
{
   AM_GAME_F_ZERO_AX = 1,
   AM_GAME_F_ZERO_AX_MONSTER,
   AM_GAME_MARIO_KART_GP,
   AM_GAME_MARIO_KART_GP2,
   AM_GAME_VIRTUA_STRIKER_3,
   AM_GAME_VIRTUA_STRIKER_4,
   AM_GAME_VIRTUA_STRIKER_4_2006,
   AM_GAME_GEKITOU_PRO_YAKYUU,
   AM_GAME_KEY_OF_AVALON,
   AM_GAME_FIRMWARE_UPDATE
} am_game_type_t;

/* The running game's, by its ID */
am_game_type_t am_mediaboard_game_type(void);
/* Whether there is a SegaBoot, which the test menu is part of */
bool am_mediaboard_has_test_menu(void);

void am_mediaboard_init(core_system_t *system);
void am_mediaboard_shutdown(void);
void am_mediaboard_do_state(struct pointer_wrap *p);

/* The game goes into the DIMM memory; takes disc */
void am_mediaboard_insert_dimm(disc_blob_t *disc);
/* What the commands are obfuscated with from the next one on */
void am_mediaboard_set_keys(u32 key_a, u32 key_b, u32 key_c);
/* Whether the disc's place in what can be read has the firmware */
void am_mediaboard_map_firmware(bool is_mapped);

/* The command in the disc interface's registers; false where that is to do it */
bool am_mediaboard_execute(u32 *command_buffer, u32 *immediate_buffer, u32 address, u32 length);

RETRO_END_DECLS

#endif
