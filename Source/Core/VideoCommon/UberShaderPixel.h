/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The pixel ubershader: the pixel pipeline's settings read as it runs, for draws whose own shader
 * is not compiled yet. */
#ifndef VIDEOCOMMON_UBER_SHADER_PIXEL_H
#define VIDEOCOMMON_UBER_SHADER_PIXEL_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

#pragma pack(1)
struct pixel_ubershader_uid_data
{
   u32 num_texgens : 4;
   u32 early_depth : 1;
   u32 per_pixel_depth : 1;
   u32 uint_output : 1;
   u32 no_dual_src : 1;
};
#pragma pack()

/* What uber_pixel_shader_build builds the stage for */
struct uber_pixel_shader_args
{
   const ShaderHostConfig *host_config;
   const struct pixel_ubershader_uid_data *uid_data;
   api_type_t api_type;
};
/* The stage built by calls: for create_shader_from_build */
bool uber_pixel_shader_build(struct shader_build *sb, const void *arg);

/* What a draw takes now, into uid_data, zeroed before */
void uber_pixel_shader_uid_get(struct pixel_ubershader_uid_data *uid_data);
/* What api_type's shaders do not differ by, out */
void uber_pixel_shader_uid_clear_unused(struct pixel_ubershader_uid_data *uid_data,
      api_type_t api_type, const ShaderHostConfig *host_config);
/* Every uid there is, into uids: returns how many. */
#define PIXEL_UBERSHADER_UIDS 108
u32 uber_pixel_shader_uids(struct pixel_ubershader_uid_data *uids);

RETRO_END_DECLS

#endif
