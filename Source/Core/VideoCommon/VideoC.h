/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* What the CPU asks of the video code */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct gfx_vertex_format;
struct pointer_wrap;

/* The CPU thread: a field to show at @ticks. @fb_width in pixels, @fb_stride in bytes */
void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);

/* The CPU thread: a performance counter (GFX_QUERY_*), and a side of the bounding box */
u32 video_query_result(u32 type);
u16 video_bounding_box(u32 side);

/* The CPU thread, or with it parked: in dual core the GPU's thread does it, and this waits */
void video_do_state(struct pointer_wrap *p);

/* The format of the vertices being loaded, NULL before any */
const struct gfx_vertex_format *vertex_loader_current_format(void);

RETRO_END_DECLS

#endif
