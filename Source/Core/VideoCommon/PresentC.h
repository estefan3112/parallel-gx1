/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_PRESENT_C_H
#define VIDEOCOMMON_PRESENT_C_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The presenter's backbuffer size; 0 by 0 when there is no presenter */
void video_present_backbuffer_size(unsigned *width, unsigned *height);

RETRO_END_DECLS

#endif
