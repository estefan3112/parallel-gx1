/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_BOOT_H
#define CORE_BOOT_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/Boot/BootParameters.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* The emulation thread's part of a boot: brings the emulated console to where the title starts.
 * Takes boot. */
bool boot_up(core_system_t *system, boot_parameters_t *boot);

/* The steps of it, in BootBS2.c: the CPU's registers and the start of memory as the console's
 * own software leaves them, and that software's part in starting a disc or a title of the NAND */

void boot_setup_msr(core_system_t *system);
void boot_setup_hid(core_system_t *system, bool is_wii);
void boot_setup_bat(core_system_t *system, bool is_wii);
void boot_setup_gc_memory(core_system_t *system);
bool boot_setup_wii_memory(core_system_t *system, bool is_devkit);

/* The disc is the one in the emulated disc drive */
bool boot_disc_gc(core_system_t *system, const disc_volume_t *disc);
bool boot_disc_wii(core_system_t *system, const disc_volume_t *disc);
bool boot_nand_title(core_system_t *system, u64 title_id);
/* Installed for as long as it runs */
bool boot_wad(core_system_t *system, const disc_volume_t *wad);

RETRO_END_DECLS

#endif
