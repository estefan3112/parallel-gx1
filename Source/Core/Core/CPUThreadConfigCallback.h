/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CPU_THREAD_CONFIG_CALLBACK_H
#define CORE_CPU_THREAD_CONFIG_CALLBACK_H

#include <stddef.h>

#include <retro_common_api.h>

#include "Common/Config/Config.h"

RETRO_BEGIN_DECLS

/* Callbacks for a change of the settings, like those of Common/Config/Config.h, but always run on
 * the CPU thread, so perhaps a little later. */

/* An id for cpu_config_remove_callback, never COMMON_CONFIG_NO_CALLBACK */
size_t cpu_config_add_callback(void (*func)(void *user), void *user);
void cpu_config_remove_callback(size_t id);
/* From the CPU thread, regularly: runs them when something changed */
void cpu_config_check_for_changes(void);

RETRO_END_DECLS

#endif
