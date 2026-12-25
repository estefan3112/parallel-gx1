/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The shaders the EFB is cleared, copied, resolved and converted with. */
#ifndef VIDEOCOMMON_FRAMEBUFFER_SHADER_GEN_H
#define VIDEOCOMMON_FRAMEBUFFER_SHADER_GEN_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/ShaderBuild.h"

RETRO_BEGIN_DECLS

/* Stages built by calls: for create_shader_from_build. */
bool fb_screen_quad_vertex_build(struct shader_build *sb, const void *arg);
/* arg: u32[2], the texture and color varyings */
bool fb_passthrough_geometry_build(struct shader_build *sb, const void *arg);
bool fb_texture_copy_vertex_build(struct shader_build *sb, const void *arg);
bool fb_texture_copy_pixel_build(struct shader_build *sb, const void *arg);
/* arg: u32, the samples */
bool fb_resolve_color_pixel_build(struct shader_build *sb, const void *arg);
bool fb_resolve_depth_pixel_build(struct shader_build *sb, const void *arg);
bool fb_clear_vertex_build(struct shader_build *sb, const void *arg);
bool fb_efb_poke_vertex_build(struct shader_build *sb, const void *arg);
bool fb_color_pixel_build(struct shader_build *sb, const void *arg);
struct fb_format_conversion_args
{
   EFBReinterpretType convtype;
   u32 samples;
};
bool fb_format_conversion_build(struct shader_build *sb, const void *arg);
/* arg: TextureFormat[2], from and to; false for a pair there is no shader for */
bool fb_texture_reinterpret_build(struct shader_build *sb, const void *arg);
bool fb_efb_restore_pixel_build(struct shader_build *sb, const void *arg);

RETRO_END_DECLS

#endif
