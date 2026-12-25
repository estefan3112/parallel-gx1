/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLGFX_H
#define VIDEOBACKENDS_OGL_OGLGFX_H

/* The backend's part of VideoCommon's device and vertex manager, of which there is one each
 * (VideoCommon/GfxBackend.h). Called on the thread the context is current on. */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLContext.h"
#include "Common/GL/GLExtensions/GLExtensions.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Makes self the device in use (g_gfx_ops), drawing into the frontend's framebuffer of
 * context, at backbuffer_scale */
void ogl_gfx_install(struct gfx_device *self, const gl_context_t *context,
      float backbuffer_scale);
/* What the objects are made with: the programs' table, the constants' stream, the samplers */
void ogl_gfx_create_caches(void);
void ogl_gfx_destroy_caches(void);

/* The frontend's framebuffer, which can be another each frame */
void ogl_set_system_framebuffer(GLuint fbo);

bool ogl_is_gles(void);
/* The EFB drawn into */
void ogl_efb_size(uint32_t *width, uint32_t *height);

/* A texture is unbound where it is bound, as one that goes is */
void ogl_unbind_texture(const struct gfx_texture *texture);
/* A pipeline that goes is the one set no longer */
void ogl_forget_pipeline(const struct gfx_pipeline *pipeline);

/* The shared framebuffers, which textures are copied through where the extensions for it are
 * not there: slower, and the only way then */
void ogl_bind_shared_read_framebuffer(void);
void ogl_bind_shared_draw_framebuffer(void);
/* The framebuffer drawn into bound again, after another was */
void ogl_restore_framebuffer_binding(void);
/* A framebuffer that goes is drawn into no longer: GL draws into none then */
void ogl_forget_framebuffer(GLuint fbo);

/* The buffers vertices and indices are streamed through, which a vertex array is made of */
GLuint ogl_vertex_buffer_id(void);
GLuint ogl_index_buffer_id(void);

RETRO_END_DECLS

#endif
