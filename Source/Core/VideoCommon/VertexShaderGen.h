/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The vertex shader of a draw. */
#ifndef VIDEOCOMMON_VERTEX_SHADER_GEN_H
#define VIDEOCOMMON_VERTEX_SHADER_GEN_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/LightingShaderGen.h"
#include "VideoCommon/ShaderGenCommon.h"

RETRO_BEGIN_DECLS

/* A texgen, in 16 bits: it did require a union for that */
struct vertex_shader_texgen
{
   u8 texcoord_elem_count : 2;
   TexInputForm inputform : 1;
   SourceRow sourcerow : 4;
   u8 is_regular_texgen : 1; /* union tag */
   union
   {
      struct
      {
         u8 postmtx_index : 6;
         u8 postmtx_normalize : 1;
         TexSize projection : 1;
      } regular;
      struct
      {
         TexGenType texgentype : 2;
         /* these are only used by EmbossMap texgen. */
         u8 emboss_sourceshift : 3;
         u8 emboss_lightshift : 3;
      } other;
   };
};

/* Currently optimized to 28 bytes (with 8 bits spare)
 * The smaller (and less redundant) this is, the better.
 * Though, it probably does like to be somewhat aligned. */
struct vertex_shader_uid_data
{
   u32 components : 14;
   u32 position_has_3_elems : 1;
   u32 dualTexTrans_enabled : 1;
   /* if more bits are needed, this could be eliminated by somehow marking the first unused
    * texGen as empty */
   u32 numTexGens : 4;
   u32 numColorChans : 2; /* Output color channels. */
   VSExpand vs_expand : 2;

   u32 pad : 8;

   struct vertex_shader_texgen texGenInfo[8];

   LightingUidData lighting;
};

/* What vertex_shader_build builds the stage for */
struct vertex_shader_args
{
   const ShaderHostConfig *host_config;
   const struct vertex_shader_uid_data *uid_data;
   api_type_t api_type;
};
/* The stage built by calls: for create_shader_from_build */
bool vertex_shader_build(struct shader_build *sb, const void *arg);

/* What a draw of vertices with components (VB_HAS_*) takes now, into uid_data, zeroed before */
void vertex_shader_uid_get(struct vertex_shader_uid_data *uid_data, u32 components);

RETRO_END_DECLS

#endif
