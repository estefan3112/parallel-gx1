/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_BP_STRUCTS_H
#define VIDEOCOMMON_BP_STRUCTS_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

void bp_init(void);
/* The backend follows the registers again, after they were loaded */
void bp_reload(void);

RETRO_END_DECLS

#endif
