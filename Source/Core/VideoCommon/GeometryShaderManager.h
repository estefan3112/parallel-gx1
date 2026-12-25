/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_GEOMETRY_SHADER_MANAGER_H
#define VIDEOCOMMON_GEOMETRY_SHADER_MANAGER_H

/* The geometry shader's constants, made from XF and BP as they change; dirty while the backend
 * has yet to upload them. A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

typedef struct geometry_shader_manager
{
   GeometryShaderConstants constants;
   bool dirty;

   /* set where XF's projection or viewport is written, taken by gsm_set_constants */
   bool projection_changed;
   bool viewport_changed;
} geometry_shader_manager_t;

void gsm_init(geometry_shader_manager_t *gsm);
void gsm_do_state(geometry_shader_manager_t *gsm, struct pointer_wrap *p);

/* Before a draw of @prim */
void gsm_set_constants(geometry_shader_manager_t *gsm, PrimitiveType prim);
/* BP's line and point width, and a texture's coordinate offsets, written */
void gsm_set_line_pt_width_changed(geometry_shader_manager_t *gsm);
void gsm_set_tex_coord_changed(geometry_shader_manager_t *gsm, u8 texmapid);

RETRO_END_DECLS

#endif
