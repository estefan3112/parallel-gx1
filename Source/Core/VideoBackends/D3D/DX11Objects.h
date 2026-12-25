/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 11 backend's shaders, vertex formats and pipelines. */
#ifndef VIDEOBACKENDS_D3D_DX11OBJECTS_H
#define VIDEOBACKENDS_D3D_DX11OBJECTS_H

#include <retro_atomic.h>

#include "VideoBackends/D3D/DX11Context.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderBinary.h"

RETRO_BEGIN_DECLS

typedef struct dx11_shader
{
   struct gfx_shader  base;
   shader_binary_t    bytecode;
   /* the stage's own interface */
   ID3D11DeviceChild *shader;
} dx11_shader_t;

/* A pipeline holds a reference to each of what it is drawn with */
typedef struct dx11_pipeline
{
   struct gfx_pipeline      base;
   ID3D11InputLayout       *input_layout;
   ID3D11VertexShader      *vertex_shader;
   ID3D11GeometryShader    *geometry_shader;
   ID3D11PixelShader       *pixel_shader;
   ID3D11RasterizerState   *rasterizer;
   ID3D11DepthStencilState *depth;
   ID3D11BlendState        *blend;
   D3D11_PRIMITIVE_TOPOLOGY topology;
   /* drawn through the colour as integers */
   bool                     logic_op;
} dx11_pipeline_t;

void dx11_objects_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
