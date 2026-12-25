/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the Direct3D backends compile their shaders with: rslc, from the GLSL the generators
 * write, to the bytecode of a shader model. */
#ifndef VIDEOBACKENDS_D3DCOMMON_D3DSHADER_H
#define VIDEOBACKENDS_D3DCOMMON_D3DSHADER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/ShaderBinary.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/ShaderText.h"

RETRO_BEGIN_DECLS

/* The DXBC shader model a Direct3D 11 feature level runs: 40, 41 or 50 */
#define D3D_SHADER_MODEL(feature_level) \
   ((feature_level) == D3D_FEATURE_LEVEL_10_0 ? 40u : \
    (feature_level) == D3D_FEATURE_LEVEL_10_1 ? 41u : 50u)

/* Compiles a stage (enum gfx_shader_stage) to shader model shader_model (40, 41 or 50 as DXBC,
 * 60 as DXIL) into *bytecode, which owns rslc's result block then. The backend's header is
 * written in front of the source's text. False, with the failure logged and the text kept in
 * the dump directory with the reason, if rslc refused it. */
bool d3d_shader_compile(unsigned shader_model, uint32_t stage, struct shader_text *source,
      shader_binary_t *bytecode);
/* The same for a stage fn builds by calls */
bool d3d_shader_compile_build(unsigned shader_model, uint32_t stage, shader_build_fn fn,
      const void *arg, shader_binary_t *bytecode);

RETRO_END_DECLS

#endif
