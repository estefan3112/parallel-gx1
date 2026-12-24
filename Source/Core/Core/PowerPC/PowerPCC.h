/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_POWERPC_C_H
#define CORE_POWERPC_POWERPC_C_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The emulated CPU (PowerPC.h), for C */
typedef struct power_pc power_pc_t;

void ppc_reset(power_pc_t *ppc);
/* Where it goes on from */
void ppc_set_pc(power_pc_t *ppc, uint32_t pc);

RETRO_END_DECLS

#endif
