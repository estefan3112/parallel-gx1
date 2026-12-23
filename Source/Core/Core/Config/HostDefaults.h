/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_HOST_DEFAULTS_H
#define CORE_CONFIG_HOST_DEFAULTS_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Gives the settings whose default is the host's own that default: the Wii's language and country,
 * the region of what has none, and whether the CPU has FMA. Before any of them is read. */
void config_set_host_defaults(void);

RETRO_END_DECLS

#endif
