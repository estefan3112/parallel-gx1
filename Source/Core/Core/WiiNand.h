/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_WII_NAND_H
#define CORE_WII_NAND_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SysConf.h"

RETRO_BEGIN_DECLS

/* The Wii's NAND while no game has it (WiiUtils.cpp): one at a time */
typedef struct wii_nand wii_nand_t;

wii_nand_t* wii_nand_open(void);
void wii_nand_close(wii_nand_t* nand);
/* The SYSCONF there. False when there is no valid one: conf then has what a new one does, and it
 * is for the caller to save it. sysconf_free afterwards in either case. */
bool wii_nand_load_sysconf(wii_nand_t* nand, sysconf_t* conf);
bool wii_nand_save_sysconf(wii_nand_t* nand, const sysconf_t* conf);

RETRO_END_DECLS

#endif
