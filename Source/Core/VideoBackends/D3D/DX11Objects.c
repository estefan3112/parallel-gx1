/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/D3D/DX11Objects.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D/DX11State.h"
#include "VideoBackends/D3DCommon/D3DShader.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

#define DEV (g_dx11.device)

/* a position, three normals, two colours, eight texture coordinates and a matrix index */
#define MAX_ELEMENTS 15

typedef struct dx11_vertex_format
{
   struct gfx_vertex_format base;
   D3D11_INPUT_ELEMENT_DESC elements[MAX_ELEMENTS];
   UINT                     count;
   /* made by the first pipeline of the format, on whichever thread compiles it */
   retro_atomic_ptr_t       layout;
} dx11_vertex_format_t;

/* ---- shaders */

/* Takes the bytecode's block: the shader keeps it, or it is freed */
static struct gfx_shader *shader_from_bytecode(uint32_t stage, shader_binary_t *bytecode,
      const char *name, size_t name_len)
{
   dx11_shader_t *shader = (dx11_shader_t*)calloc(1, sizeof(*shader));
   HRESULT hr            = E_FAIL;
   const char *what      = "Failed to create shader";
   if (!shader)
   {
      shader_binary_free(bytecode);
      return NULL;
   }

   switch (stage)
   {
      case GFX_STAGE_VERTEX:
         what = "Failed to create vertex shader";
         hr   = DEV->lpVtbl->CreateVertexShader(DEV, bytecode->code, bytecode->size, NULL,
               (ID3D11VertexShader**)&shader->shader);
         break;
      case GFX_STAGE_GEOMETRY:
         what = "Failed to create geometry shader";
         hr   = DEV->lpVtbl->CreateGeometryShader(DEV, bytecode->code, bytecode->size, NULL,
               (ID3D11GeometryShader**)&shader->shader);
         break;
      case GFX_STAGE_PIXEL:
         what = "Failed to create pixel shader";
         hr   = DEV->lpVtbl->CreatePixelShader(DEV, bytecode->code, bytecode->size, NULL,
               (ID3D11PixelShader**)&shader->shader);
         break;
      case GFX_STAGE_COMPUTE:
         what = "Failed to create compute shader";
         hr   = DEV->lpVtbl->CreateComputeShader(DEV, bytecode->code, bytecode->size, NULL,
               (ID3D11ComputeShader**)&shader->shader);
         break;
      default:
         shader_binary_free(bytecode);
         free(shader);
         return NULL;
   }
   if (DX11_FAILED(hr, what))
   {
      shader_binary_free(bytecode);
      free(shader);
      return NULL;
   }

   shader->base.stage = stage;
   shader->bytecode   = *bytecode;
   /* Direct3D copies the name */
   dx11_set_name(shader->shader, name, name_len);
   return &shader->base;
}

static struct gfx_shader *dx11_create_shader_from_source(struct gfx_device *self,
      uint32_t stage, struct shader_code *source, const char *name, size_t name_len)
{
   shader_binary_t bytecode;
   (void)self;
   if (!d3d_shader_compile(D3D_SHADER_MODEL(g_dx11.feature_level), stage,
            (struct shader_text*)source, &bytecode))
      return NULL;
   return shader_from_bytecode(stage, &bytecode, name, name_len);
}

static struct gfx_shader *dx11_create_shader_from_build(struct gfx_device *self,
      uint32_t stage, shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   shader_binary_t bytecode;
   (void)self;
   if (!d3d_shader_compile_build(D3D_SHADER_MODEL(g_dx11.feature_level), stage, fn, arg,
            &bytecode))
      return NULL;
   return shader_from_bytecode(stage, &bytecode, name, name_len);
}

static struct gfx_shader *dx11_create_shader_from_binary(struct gfx_device *self,
      uint32_t stage, const void *data, size_t length, const char *name, size_t name_len)
{
   shader_binary_t bytecode;
   (void)self;
   if (!shader_binary_copy(&bytecode, data, length))
      return NULL;
   return shader_from_bytecode(stage, &bytecode, name, name_len);
}

static void dx11_shader_delete(struct gfx_shader *base)
{
   dx11_shader_t *shader = (dx11_shader_t*)base;
   if (!shader)
      return;
   DX11_RELEASE(shader->shader);
   shader_binary_free(&shader->bytecode);
   free(shader);
}

static const uint8_t *dx11_shader_get_binary(const struct gfx_shader *base, size_t *size)
{
   const dx11_shader_t *shader = (const dx11_shader_t*)base;
   *size = shader->bytecode.size;
   return shader->bytecode.code;
}

/* ---- vertex formats */

/* An attribute's format, by its components less one and its ComponentFormat */
static DXGI_FORMAT attribute_format(const struct gfx_attribute *attribute)
{
   static const DXGI_FORMAT float_formats[4][8] = {
      {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R16_UNORM,
       DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT,
       DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT},
      {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_SNORM, DXGI_FORMAT_R16G16_UNORM,
       DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
       DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT},
      {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN,
       DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT,
       DXGI_FORMAT_R32G32B32_FLOAT},
      {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R16G16B16A16_UNORM,
       DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R32G32B32A32_FLOAT,
       DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT,
       DXGI_FORMAT_R32G32B32A32_FLOAT}
   };
   static const DXGI_FORMAT integer_formats[4][4] = {
      {DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT},
      {DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT, DXGI_FORMAT_R16G16_UINT,
       DXGI_FORMAT_R16G16_SINT},
      {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN},
      {DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R16G16B16A16_UINT,
       DXGI_FORMAT_R16G16B16A16_SINT}
   };
   const uint32_t type   = attribute->type & 7;
   const int row         = (attribute->components - 1) & 3;
   DXGI_FORMAT format    = DXGI_FORMAT_UNKNOWN;
   if (!attribute->integer)
      format = float_formats[row][type];
   else if (type < 4)
      format = integer_formats[row][type];

   if (format == DXGI_FORMAT_UNKNOWN)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "VarToD3D: Invalid type/size combo %u, %d, %s", (unsigned)attribute->type,
            attribute->components, attribute->integer ? "true" : "false");
   return format;
}

static void format_add(dx11_vertex_format_t *format, const struct gfx_attribute *attribute,
      uint32_t semantic_index)
{
   D3D11_INPUT_ELEMENT_DESC *element;
   if (!attribute->enable)
      return;
   element = &format->elements[format->count++];
   element->SemanticName         = "TEXCOORD";
   element->SemanticIndex        = semantic_index;
   element->Format               = attribute_format(attribute);
   element->InputSlot            = 0;
   element->AlignedByteOffset    = (UINT)attribute->offset;
   element->InputSlotClass       = D3D11_INPUT_PER_VERTEX_DATA;
   element->InstanceDataStepRate = 0;
}

static struct gfx_vertex_format *dx11_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   dx11_vertex_format_t *format = (dx11_vertex_format_t*)calloc(1, sizeof(*format));
   uint32_t i;
   (void)self;
   if (!format)
      return NULL;
   format->base.decl = *decl;
   retro_atomic_ptr_init(&format->layout, NULL);

   format_add(format, &decl->position, GFX_ATTRIB_POSITION);
   for (i = 0; i < 3; i++)
      format_add(format, &decl->normals[i], GFX_ATTRIB_NORMAL + i);
   for (i = 0; i < 2; i++)
      format_add(format, &decl->colors[i], GFX_ATTRIB_COLOR0 + i);
   for (i = 0; i < 8; i++)
      format_add(format, &decl->texcoords[i], GFX_ATTRIB_TEXCOORD0 + i);
   format_add(format, &decl->posmtx, GFX_ATTRIB_POSITION_MATRIX);
   return &format->base;
}

static void dx11_vertex_format_delete(struct gfx_vertex_format *base)
{
   dx11_vertex_format_t *format = (dx11_vertex_format_t*)base;
   ID3D11InputLayout *layout;
   if (!format)
      return;
   layout = (ID3D11InputLayout*)retro_atomic_load_acquire_ptr(&format->layout);
   DX11_RELEASE(layout);
   free(format);
}

/* The format's input layout. Making one takes a vertex shader, of which only the signature is
 * read: the first one's does for every shader the format is drawn with. */
static ID3D11InputLayout *format_input_layout(dx11_vertex_format_t *format,
      const dx11_shader_t *vertex_shader)
{
   ID3D11InputLayout *layout =
      (ID3D11InputLayout*)retro_atomic_load_acquire_ptr(&format->layout);
   HRESULT hr;
   if (layout)
      return layout;

   hr = DEV->lpVtbl->CreateInputLayout(DEV, format->elements, format->count,
         vertex_shader->bytecode.code, vertex_shader->bytecode.size, &layout);
   if (DX11_FAILED(hr, "Failed to create input layout"))
      layout = NULL;

   /* asked for on several threads: the first one's is kept */
   if (!retro_atomic_cas_ptr(&format->layout, NULL, layout))
   {
      DX11_RELEASE(layout);
      layout = (ID3D11InputLayout*)retro_atomic_load_acquire_ptr(&format->layout);
   }
   return layout;
}

/* ---- pipelines */

#define ADD_REF(object) \
   do \
   { \
      if (object) \
         (object)->lpVtbl->AddRef(object); \
   } while (0)

static struct gfx_pipeline *dx11_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length)
{
   ID3D11RasterizerState *rasterizer = dx11_rasterizer_state(config->rasterization);
   ID3D11DepthStencilState *depth    = dx11_depth_state(config->depth);
   ID3D11BlendState *blend           = dx11_blend_state(config->blending);
   const dx11_shader_t *vs           = (const dx11_shader_t*)config->vertex_shader;
   const dx11_shader_t *gs           = (const dx11_shader_t*)config->geometry_shader;
   const dx11_shader_t *ps           = (const dx11_shader_t*)config->pixel_shader;
   dx11_pipeline_t *pipeline;
   (void)self;
   (void)cache_data;
   (void)cache_data_length;
   if (!rasterizer || !depth || !blend || !vs || !ps)
      return NULL;
   pipeline = (dx11_pipeline_t*)calloc(1, sizeof(*pipeline));
   if (!pipeline)
      return NULL;

   pipeline->base.config     = *config;
   pipeline->input_layout    = config->vertex_format ?
      format_input_layout((dx11_vertex_format_t*)config->vertex_format, vs) : NULL;
   pipeline->vertex_shader   = (ID3D11VertexShader*)vs->shader;
   pipeline->geometry_shader = gs ? (ID3D11GeometryShader*)gs->shader : NULL;
   pipeline->pixel_shader    = (ID3D11PixelShader*)ps->shader;
   pipeline->rasterizer      = rasterizer;
   pipeline->depth           = depth;
   pipeline->blend           = blend;
   pipeline->topology        = dx11_topology(config->rasterization);
   /* the colour as integers only where logic operations are there, and asked for */
   pipeline->logic_op        = BS_LOGIC_OP(config->blending)
      && g_backend_info.bSupportsLogicOp;

   ADD_REF(pipeline->input_layout);
   ADD_REF(pipeline->vertex_shader);
   ADD_REF(pipeline->geometry_shader);
   ADD_REF(pipeline->pixel_shader);
   ADD_REF(pipeline->rasterizer);
   ADD_REF(pipeline->depth);
   ADD_REF(pipeline->blend);
   return &pipeline->base;
}

static void dx11_pipeline_delete(struct gfx_pipeline *base)
{
   dx11_pipeline_t *pipeline = (dx11_pipeline_t*)base;
   if (!pipeline)
      return;
   DX11_RELEASE(pipeline->blend);
   DX11_RELEASE(pipeline->depth);
   DX11_RELEASE(pipeline->rasterizer);
   DX11_RELEASE(pipeline->pixel_shader);
   DX11_RELEASE(pipeline->geometry_shader);
   DX11_RELEASE(pipeline->vertex_shader);
   DX11_RELEASE(pipeline->input_layout);
   free(pipeline);
}

void dx11_objects_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_shader_from_source = dx11_create_shader_from_source;
   ops->create_shader_from_build  = dx11_create_shader_from_build;
   ops->create_shader_from_binary = dx11_create_shader_from_binary;
   ops->create_vertex_format      = dx11_create_vertex_format;
   ops->create_pipeline           = dx11_create_pipeline;
   ops->shader_delete             = dx11_shader_delete;
   ops->shader_get_binary         = dx11_shader_get_binary;
   ops->pipeline_delete           = dx11_pipeline_delete;
   ops->vertex_format_delete      = dx11_vertex_format_delete;
}
