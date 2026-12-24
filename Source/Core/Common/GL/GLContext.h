/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_GL_CONTEXT_H
#define COMMON_GL_CONTEXT_H

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* The frontend's OpenGL context, as the renderer sees it: whoever takes the frontend's context
 * fills it in. */
typedef struct gl_context
{
   /* Looks up a GL function by name */
   retro_hw_get_proc_address_t get_proc_address;
   /* Presents what was drawn to the frontend's framebuffer */
   retro_video_refresh_t video_cb;
   uint32_t backbuffer_width;
   uint32_t backbuffer_height;
   bool is_gles;
} gl_context_t;

#define common_gl_context_get_func_address(context, name) \
   ((void *)(context)->get_proc_address(name))

static INLINE void common_gl_context_swap(const gl_context_t *context)
{
   context->video_cb(RETRO_HW_FRAME_BUFFER_VALID, context->backbuffer_width,
                     context->backbuffer_height, 0);
}

RETRO_END_DECLS

#endif
