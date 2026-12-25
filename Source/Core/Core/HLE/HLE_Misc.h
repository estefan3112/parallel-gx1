/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HLE_HLE_MISC_H
#define CORE_HLE_HLE_MISC_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

void hle_unimplemented_function(void);
void hle_hb_reload(void);
void hle_gecko_code_handler(void);
void hle_gecko_return(void);
/* The Patch Manager's trap: a read a patch has the core do at once (the game's trap address) */
void hle_patch_manager_trap(void);

RETRO_END_DECLS

#endif
