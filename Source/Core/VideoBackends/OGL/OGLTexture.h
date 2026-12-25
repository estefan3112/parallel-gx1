/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLTEXTURE_H
#define VIDEOBACKENDS_OGL_OGLTEXTURE_H

/* The backend's textures, staging textures and framebuffers, the interface's with what GL
 * knows them by after (VideoCommon/GfxBackend.h) */

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLExtensions/GLExtensions.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

typedef struct ogl_texture
{
   struct gfx_texture base;
   GLuint id;
   GLenum target;
} ogl_texture_t;

typedef struct ogl_staging_texture
{
   struct gfx_staging_texture base;
   size_t buffer_size;
   GLenum target;
   GLuint buffer;
} ogl_staging_texture_t;

typedef struct ogl_framebuffer
{
   struct gfx_framebuffer base;
   GLuint fbo;
} ogl_framebuffer_t;

/* What a format is to GL, sized where storage is made of it */
GLenum ogl_texture_internal_format(uint32_t format, bool storage);

/* The stream textures lend for loads written in place: gone before the context */
void ogl_texture_destroy_upload_buffer(void);

/* Whether the GPU passed a staging copy's sync object; never waits */
bool ogl_sync_done(void *sync);

void ogl_texture_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
