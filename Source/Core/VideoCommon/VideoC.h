/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* The video code that is C++ still, for C */

#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* Runs the commands from @src up to @end, as far as whole ones go; @cycles, where given, the
 * GPU's time they took. Returns where the first one not run starts. */
u8 *opcode_decoder_run_fifo(u8 *src, u8 *end, u32 *cycles);
/* The deterministic GPU thread's preprocessing pass over them */
u8 *opcode_decoder_preprocess_fifo(u8 *src, u8 *end);
/* The preprocessing pass starts from the state the GPU is in */
void opcode_decoder_start_preprocessing(void);

/* The FIFO is empty, and more is unlikely soon: what was gathered is drawn, and the EFB copies
 * the CPU reads are renewed */
void video_fifo_ran_dry(void);

/* The CPU thread: a field to show at @ticks. @fb_width in pixels, @fb_stride in bytes */
void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);

/* The CPU thread, or with it parked: in dual core the GPU's thread does it, and this waits */
void video_do_state(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
