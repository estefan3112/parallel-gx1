/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_CONFIG_C_H
#define VIDEOCOMMON_VIDEO_CONFIG_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* AspectMode and StereoMode values C sets, the same numbers (VideoConfig.cpp checks them) */
#define VIDEO_ASPECT_STRETCH 3
#define VIDEO_STEREO_OFF 0
#define VIDEO_STEREO_SIDE_BY_SIDE 1

/* Whether the active video settings draw both eyes side by side */
bool video_config_active_side_by_side(void);

RETRO_END_DECLS

#endif
