/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_GL_UTIL_H
#define COMMON_GL_UTIL_H

#include <retro_common_api.h>

#include "Common/GL/GLContext.h"
#include "Common/GL/GLExtensions/GLExtensions.h"

RETRO_BEGIN_DECLS

/* The texture unit for textures the renderer writes to */
#define GL_MUTABLE_TEXTURE_INDEX GL_TEXTURE10

/* Restarts primitives at index 65535 */
void common_gl_enable_primitive_restart(const gl_context_t *context);

RETRO_END_DECLS

#endif
