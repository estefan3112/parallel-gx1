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

/* What the CPU thread asks of the settings: it cannot look at g_ActiveConfig, which the video
 * thread changes. Any thread. */
enum
{
   VIDEO_CPU_IMMEDIATE_XFB = 1 << 0,
   VIDEO_CPU_PERF_QUERIES  = 1 << 1,
   VIDEO_CPU_BBOX          = 1 << 2,
   VIDEO_CPU_EFB_ACCESS    = 1 << 3
};
bool video_config_cpu_has(int setting);

/* The frontend's thread: the EFB scale the temporal upscaler wants, with motion vectors and without
 * multisampling, 0 when it wants none. g_Config has it after the next frame, over the settings. */
void video_config_set_upscaler_scale(int scale);

/* g_ActiveConfig is g_Config's copy from here on. Otherwise it only follows it after a frame. */
void video_config_activate(void);

RETRO_END_DECLS

#endif
