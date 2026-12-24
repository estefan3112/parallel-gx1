/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_SYSTEM_C_H
#define CORE_SYSTEM_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct boot_parameters;

/* What the emulated console is */
bool core_system_is_wii(void);
bool core_system_is_triforce(void);
void core_system_set_is_wii(bool is_wii);
void core_system_set_is_triforce(bool is_triforce);
void core_system_set_is_mios(bool is_mios);
/* The settings a system takes when it starts */
void core_system_initialize(void);

/* Gets the core ready to run boot, which it takes, on the emulation thread */
bool core_init(struct boot_parameters *boot);
/* Whether the caller is the CPU thread */
bool core_is_cpu_thread(void);

RETRO_END_DECLS

#endif
