/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_BOOT_WII_BOOT_H
#define CORE_BOOT_WII_BOOT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/SettingsHandler.h"
#include "Core/HW/MemmapC.h"
#include "DiscIO/Enums.h"

RETRO_BEGIN_DECLS

/* What a Wii's system menu leaves for the title it starts */

/* Its state file */
typedef struct wii_state_flags
{
   uint32_t checksum;
   uint8_t flags;
   uint8_t type;
   uint8_t disc_state;
   uint8_t return_to;
   uint32_t unknown[6];
} wii_state_flags_t;

/* The state it starts a disc with, or a title of the NAND */
void wii_state_flags_set(wii_state_flags_t *state, bool disc);

/* A setting.txt for the region. What old has, the one there was or NULL, is kept where it is for
 * the region too, or with any_region whatever it is for. */
void wii_setting_make(settings_writer_t *writer, const uint8_t *old, disc_region_t region,
      bool any_region);

/* The values the start of memory has, setting.txt among them */
void wii_memory_init(memory_manager_t *memory, const settings_buffer_t setting, bool is_devkit,
      disc_region_t region);

RETRO_END_DECLS

#endif
