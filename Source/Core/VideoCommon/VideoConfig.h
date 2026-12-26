/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_CONFIG_H
#define VIDEOCOMMON_VIDEO_CONFIG_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

/* Around the time the game runs */
void video_config_init(void);
void video_config_shutdown(void);

/* g_ActiveConfig is g_Config's copy from here on. Otherwise it only follows it after a frame. */
void video_config_activate(void);

RETRO_END_DECLS

#endif
