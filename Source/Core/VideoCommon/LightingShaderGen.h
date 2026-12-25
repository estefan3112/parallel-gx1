/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The lighting the vertex and pixel shaders share. */
#ifndef VIDEOCOMMON_LIGHTING_SHADER_GEN_H
#define VIDEOCOMMON_LIGHTING_SHADER_GEN_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ShaderBuild.h"

RETRO_BEGIN_DECLS

/* What a shader that lights is told apart by; packed, as the pixel shader's uid holds it at an odd
 * address */
#pragma pack(1)
typedef struct LightingUidData
{
   u32 matsource : 4;      /* 4x1 bit */
   u32 enablelighting : 4; /* 4x1 bit */
   u32 ambsource : 4;      /* 4x1 bit */
   u32 diffusefunc : 8;    /* 4x2 bits */
   u32 attnfunc : 8;       /* 4x2 bits */
   u32 pad : 4;
   u32 light_mask : 32; /* 4x8 bits */
} LightingUidData;
#pragma pack()

/* The lighting functions dolphin_calculate_lighting_chn0 and _chn1, into chn; materials and
 * lights the uniforms' members */
void lighting_functions_build(const struct shader_build *sb, const LightingUidData *uid_data,
      struct rslc_var *materials, struct rslc_var *lights, struct rslc_func **chn);
/* What the registers light with now, into uid_data, zeroed before */
void lighting_uid_get(LightingUidData *uid_data);

RETRO_END_DECLS

#endif
