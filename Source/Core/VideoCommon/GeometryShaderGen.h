/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The geometry shader: lines and points made wide, stereo, the wireframe. */
#ifndef VIDEOCOMMON_GEOMETRY_SHADER_GEN_H
#define VIDEOCOMMON_GEOMETRY_SHADER_GEN_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/ShaderGenCommon.h"

RETRO_BEGIN_DECLS

#pragma pack(1)
struct geometry_shader_uid_data
{
   u32 numTexGens : 4;
   u32 primitive_type : 2;
};
#pragma pack()

/* What geometry_shader_build builds the stage for */
struct geometry_shader_args
{
   const ShaderHostConfig *host_config;
   const struct geometry_shader_uid_data *uid_data;
   api_type_t api_type;
};
/* The stage built by calls: for create_shader_from_build */
bool geometry_shader_build(struct shader_build *sb, const void *arg);

/* What a draw of primitive_type takes now, into uid_data, zeroed before */
void geometry_shader_uid_get(
      struct geometry_shader_uid_data *uid_data, PrimitiveType primitive_type);
/* Whether it would change nothing: the stage is left out then */
bool geometry_shader_is_passthrough(const struct geometry_shader_uid_data *uid_data);
/* Every uid there is, into uids: returns how many. */
#define GEOMETRY_SHADER_UIDS 27
u32 geometry_shader_uids(struct geometry_shader_uid_data *uids);

RETRO_END_DECLS

#endif
