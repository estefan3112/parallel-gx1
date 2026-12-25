/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLSHADER_H
#define VIDEOBACKENDS_OGL_OGLSHADER_H

/* The backend's shaders, and what is done to a program of them whichever its kind */

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLExtensions/GLExtensions.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderText.h"

RETRO_BEGIN_DECLS

typedef struct ogl_shader
{
   struct gfx_shader base;
   /* One of its own for as long as the core runs, which a program's key is made of: a shader
    * can be gone before a pipeline of it is, and its address or GL's name be another's then */
   uint64_t id;
   struct shader_text source; /* kept for its link's messages */
   GLenum type;
   GLuint gl_id;           /* a stage's */
   GLuint compute_program; /* a compute stage is a program by itself */
} ogl_shader_t;

/* The text every stage begins with, of what the context has */
void ogl_shaders_create_header(void);

/* The program drawn with, bound where it is not yet */
void ogl_program_use(GLuint id);
/* Something else bound one: the next is bound whichever it is */
void ogl_program_forget(void);
/* Deletes a program, which is in use no longer where it was: GL gives its name to another */
void ogl_program_delete(GLuint id);
/* Attributes and outputs by name, as the layouts say where the shader has them: before it links */
void ogl_program_set_bindings(GLuint id, bool is_compute);
/* Blocks and samplers by name, where the layouts do not give them: once it linked */
void ogl_program_set_variables(GLuint id);
/* Whether a program linked, with what the driver said logged, and kept with the stages' text
 * where it did not; a stage may be NULL */
bool ogl_program_check_link(GLuint id, const ogl_shader_t *vertex, const ogl_shader_t *geometry,
      const ogl_shader_t *pixel);

void ogl_shader_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
