/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_STATE_H
#define VIDEOCOMMON_VIDEO_STATE_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The video side's part of a savestate, on the video thread */
void video_state_do(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
