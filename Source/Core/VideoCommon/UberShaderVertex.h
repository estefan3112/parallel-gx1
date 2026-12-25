/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The vertex ubershader: the transform unit's settings read as it runs, for draws whose own
 * shader is not compiled yet. */
#ifndef VIDEOCOMMON_UBER_SHADER_VERTEX_H
#define VIDEOCOMMON_UBER_SHADER_VERTEX_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

#pragma pack(1)
struct vertex_ubershader_uid_data
{
   u32 num_texgens : 4;
};
#pragma pack()

/* What uber_vertex_shader_build builds the stage for */
struct uber_vertex_shader_args
{
   const ShaderHostConfig *host_config;
   const struct vertex_ubershader_uid_data *uid_data;
   api_type_t api_type;
};
/* The stage built by calls: for create_shader_from_build */
bool uber_vertex_shader_build(struct shader_build *sb, const void *arg);

/* What a draw takes now, into uid_data, zeroed before */
void uber_vertex_shader_uid_get(struct vertex_ubershader_uid_data *uid_data);
/* Every uid there is, into uids: returns how many. */
#define VERTEX_UBERSHADER_UIDS 9
u32 uber_vertex_shader_uids(struct vertex_ubershader_uid_data *uids);

RETRO_END_DECLS

#endif
