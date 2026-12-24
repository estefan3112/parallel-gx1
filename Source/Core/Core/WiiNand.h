/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_WII_NAND_H
#define CORE_WII_NAND_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"
#include "Core/SysConf.h"

RETRO_BEGIN_DECLS

/* What the system's own software keeps on a Wii's NAND */

/* The system menu's title, and the owner of its files */
#define WII_SYSTEM_MENU_TITLE 0x0000000100000002ULL
#define WII_SYSTEM_MENU_UID 0x1000
#define WII_SYSTEM_MENU_GID 1

/* The NAND while no game has it, its directories made: one at a time. NULL when out of memory. */
nand_fs_t *wii_nand_open(void);

/* What IOS does with it when it starts: /tmp is emptied, and its directories made */
void wii_nand_clear_tmp(nand_fs_t *fs);
void wii_nand_create_directories(nand_fs_t *fs);

/* Its SYSCONF. False when it has no valid one: conf then has what a new one does, and it is for
 * the caller to save it. sysconf_free afterwards in either case. */
bool wii_nand_load_sysconf(nand_fs_t *fs, sysconf_t *conf);
bool wii_nand_save_sysconf(nand_fs_t *fs, const sysconf_t *conf);

/* Two files the Wii Shop channel makes as a game is bought, without which some games do not load
 * their DLC */
bool wii_nand_create_shop_logs(nand_fs_t *fs);

RETRO_END_DECLS

#endif
