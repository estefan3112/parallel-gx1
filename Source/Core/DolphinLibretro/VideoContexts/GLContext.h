/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_GL_CONTEXT_H
#define DOLPHIN_LIBRETRO_GL_CONTEXT_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLContext.h"

RETRO_BEGIN_DECLS

/* The frontend's OpenGL context (Video.cpp), with a picture of the size the frontend was told of;
 * false until it is ready */
bool libretro_gl_context(gl_context_t *context);

RETRO_END_DECLS

#endif
