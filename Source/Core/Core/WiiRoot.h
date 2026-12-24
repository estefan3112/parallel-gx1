/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_WII_ROOT_H
#define CORE_WII_ROOT_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"

RETRO_BEGIN_DECLS

/* The emulated NAND's directory, and the files in it that the emulator changes at boot */

void wii_root_init(void);
void wii_root_shutdown(void);
bool wii_root_is_initialized(void);

void wii_root_backup_settings(void);
/* crashed: emulation did not end by itself */
void wii_root_restore_settings(bool crashed);

/* Copies in the files that the system menu would have made */
void wii_root_fill(nand_fs_t *fs);

RETRO_END_DECLS

#endif
