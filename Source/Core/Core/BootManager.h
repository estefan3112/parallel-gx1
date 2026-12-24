/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_BOOT_MANAGER_H
#define CORE_BOOT_MANAGER_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct boot_parameters;

/* Boots a game: its settings here, then core_init, and boot_up once the emulation thread runs.
 * Takes boot; NULL fails. */
bool boot_manager_start(struct boot_parameters *boot);

/* Takes the SYSCONF back, which may have changed during emulation, and drops the settings that
 * were the game's */
void boot_manager_restore_config(void);

RETRO_END_DECLS

#endif
