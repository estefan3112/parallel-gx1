/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLPIPELINE_H
#define VIDEOBACKENDS_OGL_OGLPIPELINE_H

/* The backend's pipelines, the programs they share and its vertex formats */

#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Common/GL/GLExtensions/GLExtensions.h"
#include "Common/Quiesce.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

typedef struct ogl_vertex_format
{
   struct gfx_vertex_format base;
   GLuint vao;
} ogl_vertex_format_t;

/* The stages of a pipeline, linked: one for all the pipelines of the same stages */
typedef struct ogl_program
{
   quiesce_node_t node; /* first: freeing it casts it back */
   uint64_t key[3];     /* the vertex, geometry and pixel shaders' ids */
   retro_atomic_int_t refs;
   GLuint id;
   bool binary_retrieved;
   /* linked on the driver's threads: checked, and its variables set, once done */
   bool link_pending;
   bool link_failed;
} ogl_program_t;

typedef struct ogl_pipeline
{
   struct gfx_pipeline base;
   ogl_program_t *program;
   GLenum primitive;
} ogl_pipeline_t;

/* The table of programs, and the vertex array of draws with no vertices */
void ogl_pipelines_init(void);
void ogl_pipelines_shutdown(void);

/* A program linked on the driver's threads, checked once its link is done: true when it can be
 * drawn with. With wait, waits for the link; without, false while it runs. */
bool ogl_program_finish_link(ogl_program_t *program, bool wait);

/* The vertex array of format, or of none for NULL, bound where it is not */
void ogl_bind_vertex_format(const struct gfx_vertex_format *format);
/* Whether a format's is bound, which the index buffer is part of */
bool ogl_is_vertex_format_bound(void);

void ogl_pipeline_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
