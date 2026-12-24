/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/GL/GLUtil.h"

#define PRIMITIVE_RESTART_INDEX 65535

void common_gl_enable_primitive_restart(const gl_context_t *context)
{
   if (context->is_gles)
      glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
   else if (common_gl_extensions_version() >= 310)
   {
      glEnable(GL_PRIMITIVE_RESTART);
      glPrimitiveRestartIndex(PRIMITIVE_RESTART_INDEX);
   }
   else
   {
      glEnableClientState(GL_PRIMITIVE_RESTART_NV);
      glPrimitiveRestartIndexNV(PRIMITIVE_RESTART_INDEX);
   }
}
