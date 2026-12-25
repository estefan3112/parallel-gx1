/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* What the ubershaders share: the lighting, its settings read as the shader runs. */
#ifndef VIDEOCOMMON_UBER_SHADER_COMMON_H
#define VIDEOCOMMON_UBER_SHADER_COMMON_H

#include <stdint.h>

#include <retro_common_api.h>

#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/ShaderGenCommon.h"

RETRO_BEGIN_DECLS

/* A variable, one of its members (-1 for none) and a swizzle of it (NULL for none),
 * made afresh as an expression each time it is read or written. */
struct sb_access
{
   struct rslc_var *var;
   int member;
   const char *swizzle;
};
uint32_t sb_access_ref(const struct shader_build *sb, const struct sb_access *a);

/* CalculateLighting(index, attnfunc, diffusefunc, pos, normal); lights is the uniforms'
 * clights */
struct rslc_func *uber_lighting_function_build(
      const struct shader_build *sb, struct rslc_var *lights);
/* Each color channel's lighting; uniforms is the vertex uniforms' members by enum
 * shader_uniform */
struct uber_lighting
{
   struct rslc_var *const *uniforms;
   const struct sb_bitfield *bitfield;
   struct rslc_func *calculate_lighting;
   struct sb_access world_pos, normal, in_color[2], out_color[2];
};
void uber_vertex_lighting_build(const struct shader_build *sb, const struct uber_lighting *l);

RETRO_END_DECLS

#endif
