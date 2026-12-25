/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_EVENTS_H
#define VIDEOCOMMON_VIDEO_EVENTS_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/HookableEvent.h"

RETRO_BEGIN_DECLS

/* Where the presentation of a frame was triggered from */
enum present_reason
{
   /* the FIFO presents the XFB immediately, straight after the XFB copy */
   PRESENT_REASON_IMMEDIATE,
   /* the video interface has a new frame */
   PRESENT_REASON_VIDEO_INTERFACE,
   /* the video interface has the frame before again */
   PRESENT_REASON_VIDEO_INTERFACE_DUPLICATE
};

struct present_info
{
   /* The number of (unique) frames since the emulated console booted */
   u64 frame_count;
   /* The number of presents since the video backend was initialized; never goes backwards. */
   u64 present_count;
   /* The exact emulated time of the when real hardware would have presented this frame */
   u64 emulated_timestamp;
   enum present_reason reason;
   u32 frame_buffer_width;
   u32 frame_buffer_height;
};

typedef struct video_events
{
   /* Video config settings changed: the changed bits, a const u32* */
   hookable_event_t config_changed_event;

   /* An event called after the frame XFB copy begins processing on the host GPU.
    * Useful for "once per frame" usecases.
    * Note: In a few rare cases, games do multiple XFB copies per frame and join them while
    * presenting. If this matters to your usecase, you should use after_present_event instead. */
   hookable_event_t after_frame_event;

   /* A frame was presented: its const struct present_info*
    * The exact timing of this event depends on backend/driver support. */
   hookable_event_t after_present_event;

   /* An end of frame event that runs on the CPU thread */
   hookable_event_t vi_end_field_event;
} video_events_t;

/* The system's */
video_events_t *video_events_get(void);

RETRO_END_DECLS

#endif
