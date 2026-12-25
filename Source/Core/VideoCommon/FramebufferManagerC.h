/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The EFB, for C */

#ifndef VIDEOCOMMON_FRAMEBUFFER_MANAGER_C_H
#define VIDEOCOMMON_FRAMEBUFFER_MANAGER_C_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct gfx_pipeline;

void fbm_bind_efb(void);
void fbm_efb_size(uint32_t *width, uint32_t *height);
const struct gfx_pipeline *fbm_clear_pipeline(bool color, bool alpha, bool z);

RETRO_END_DECLS

#endif
