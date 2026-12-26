/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* The video code that is C++ still, for C */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct common_mat44;
struct gfx_vertex_format;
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

/* The format of the vertices being loaded, NULL before any */
const struct gfx_vertex_format *vertex_loader_current_format(void);

/* The graphics mods' changes to XF's projection, for what draws with textures (their names):
 * whether there are any, and made to matrix */
bool graphics_mods_have_projection(const char *const *textures, u32 num_textures);
void graphics_mods_on_projection(const char *const *textures, u32 num_textures,
      struct common_mat44 *matrix);

/* Those changes to a copy of the EFB that is about to be made, as large as the console sees it:
 * whether it is left out, and the size it is drawn in */
bool graphics_mods_before_efb(u32 width, u32 height, TextureFormat format, u32 *scaled_width,
      u32 *scaled_height);
/* A draw with textures of these names is about to be made: whether it is left out */
bool graphics_mods_skip_draw(const char *const *textures, u32 num_textures);
/* A texture of a name is loaded */
void graphics_mods_on_texture_load(const char *name);

/* The frames the game showed */
int presenter_frame_count(void);
/* How many times the native EFB's size fits the picture's */
u32 presenter_auto_integral_scale(void);

RETRO_END_DECLS

#endif
