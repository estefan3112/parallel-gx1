/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's shaders, pipelines and vertex formats
 * (DX12Objects.h). */

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "VideoBackends/D3D12/DX12Objects.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"

/* IID_ID3D12PipelineState, without dxguid */
static const GUID s_iid_pipeline_state =
   {0x765a30f3, 0xf624, 0x4c6f, {0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45}};

static void dx12_objects_failed(const char *what, HRESULT hr)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__, "%s failed: 0x%08lX",
         what, (unsigned long)hr);
}

static void dx12_binary_free(struct dx12_shader_binary *binary)
{
   if (binary->release)
      binary->release(binary->block);
   else
      free(binary->block);
   binary->block = NULL;
}

/* A compute stage's pipeline, named name (debug layers show it) */
static bool dx12_shader_make_compute(struct dx12_shader *shader, const char *name,
      size_t name_len)
{
   D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
   ID3D12Device *device = dx12_device();
   HRESULT hr;
   desc.pRootSignature                 = dx12_root_signature(DX12_ROOT_COMPUTE);
   desc.CS.pShaderBytecode             = shader->bytecode.code;
   desc.CS.BytecodeLength              = shader->bytecode.size;
   desc.NodeMask                       = 1;
   desc.CachedPSO.pCachedBlob          = NULL;
   desc.CachedPSO.CachedBlobSizeInBytes = 0;
   desc.Flags                          = D3D12_PIPELINE_STATE_FLAG_NONE;
   hr = device->lpVtbl->CreateComputePipelineState(device, &desc, &s_iid_pipeline_state,
         (void**)&shader->compute_pipeline);
   if (FAILED(hr))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Creating compute pipeline failed: 0x%08lX", (unsigned long)hr);
      shader->compute_pipeline = NULL;
      return false;
   }
   if (name_len)
   {
      wchar_t wide_name[256];
      common_utf8_to_wchar(wide_name, sizeof(wide_name) / sizeof(wide_name[0]), name, name_len);
      shader->compute_pipeline->lpVtbl->SetName(shader->compute_pipeline, wide_name);
   }
   return true;
}

struct gfx_shader *dx12_shader_from_bytecode(uint32_t stage,
      struct dx12_shader_binary *bytecode, const char *name, size_t name_len)
{
   struct dx12_shader *shader = (struct dx12_shader*)malloc(sizeof(*shader));
   if (!shader)
   {
      dx12_binary_free(bytecode);
      return NULL;
   }
   shader->base.stage       = stage;
   shader->bytecode         = *bytecode;
   shader->compute_pipeline = NULL;
   if (stage == GFX_STAGE_COMPUTE && !dx12_shader_make_compute(shader, name, name_len))
   {
      dx12_shader_delete(&shader->base);
      return NULL;
   }
   return &shader->base;
}

struct gfx_shader *dx12_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   struct dx12_shader_binary binary;
   (void)self;
   binary.block   = malloc(length ? length : 1);
   binary.release = NULL;
   if (!binary.block)
      return NULL;
   if (length)
      memcpy(binary.block, data, length);
   binary.code = (const uint8_t*)binary.block;
   binary.size = length;
   return dx12_shader_from_bytecode(stage, &binary, name, name_len);
}

void dx12_shader_delete(struct gfx_shader *shader)
{
   struct dx12_shader *s = (struct dx12_shader*)shader;
   if (!s)
      return;
   if (s->compute_pipeline)
      s->compute_pipeline->lpVtbl->Release(s->compute_pipeline);
   dx12_binary_free(&s->bytecode);
   free(s);
}

const uint8_t *dx12_shader_get_binary(const struct gfx_shader *shader, size_t *size)
{
   const struct dx12_shader *s = (const struct dx12_shader*)shader;
   *size = s->bytecode.size;
   return s->bytecode.code;
}

/* A stage's code for a pipeline; none for no stage */
static D3D12_SHADER_BYTECODE dx12_stage_code(const struct gfx_shader *shader)
{
   D3D12_SHADER_BYTECODE code;
   code.pShaderBytecode = shader ? ((const struct dx12_shader*)shader)->bytecode.code : NULL;
   code.BytecodeLength  = shader ? ((const struct dx12_shader*)shader)->bytecode.size : 0;
   return code;
}

/* The render states' words (VideoCommon/RenderState.h) */
#define RS_CULL(w)          ((w) & 3)
#define RS_PRIMITIVE(w)     (((w) >> 3) & 3)
#define FB_COLOR_FORMAT(w)  ((w) & 0xff)
#define FB_DEPTH_FORMAT(w)  (((w) >> 8) & 0xff)
#define FB_SAMPLES(w)       (((w) >> 16) & 0xff)
#define FB_MOTION(w)        (((w) >> 25) & 1)
#define DS_TEST(w)          ((w) & 1)
#define DS_UPDATE(w)        (((w) >> 1) & 1)
#define DS_FUNC(w)          (((w) >> 2) & 7)
#define BS_BLEND(w)         ((w) & 1)
#define BS_LOGIC_OP(w)      (((w) >> 1) & 1)
#define BS_COLOR_UPDATE(w)  (((w) >> 3) & 1)
#define BS_ALPHA_UPDATE(w)  (((w) >> 4) & 1)
#define BS_SUBTRACT(w)      (((w) >> 5) & 1)
#define BS_SUBTRACT_A(w)    (((w) >> 6) & 1)
#define BS_DUAL_SRC(w)      (((w) >> 7) & 1)
#define BS_DST(w)           (((w) >> 8) & 7)
#define BS_SRC(w)           (((w) >> 11) & 7)
#define BS_DST_A(w)         (((w) >> 14) & 7)
#define BS_SRC_A(w)         (((w) >> 17) & 7)
#define BS_LOGIC_MODE(w)    (((w) >> 20) & 0xf)

/* PrimitiveType: points, lines, triangles, strips */
static const D3D12_PRIMITIVE_TOPOLOGY s_topologies[4] = {
   D3D_PRIMITIVE_TOPOLOGY_POINTLIST, D3D_PRIMITIVE_TOPOLOGY_LINELIST,
   D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
};
static const D3D12_PRIMITIVE_TOPOLOGY_TYPE s_topology_types[4] = {
   D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,
   D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
};

static void dx12_rasterizer_desc(D3D12_RASTERIZER_DESC *desc, uint32_t rs, uint32_t fb)
{
   /* no cull-all: all is front */
   static const D3D12_CULL_MODE cull_modes[4] = {
      D3D12_CULL_MODE_NONE, D3D12_CULL_MODE_BACK, D3D12_CULL_MODE_FRONT, D3D12_CULL_MODE_FRONT
   };
   desc->FillMode              = D3D12_FILL_MODE_SOLID;
   desc->CullMode              = cull_modes[RS_CULL(rs)];
   desc->FrontCounterClockwise = FALSE;
   desc->DepthBias             = 0;
   desc->DepthBiasClamp        = 0.f;
   desc->SlopeScaledDepthBias  = 0.f;
   desc->DepthClipEnable       = FALSE;
   desc->MultisampleEnable     = FB_SAMPLES(fb) > 1;
   desc->AntialiasedLineEnable = FALSE;
   desc->ForcedSampleCount     = 0;
   desc->ConservativeRaster    = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
}

static void dx12_stencil_op_off(D3D12_DEPTH_STENCILOP_DESC *op)
{
   op->StencilFailOp      = (D3D12_STENCIL_OP)0;
   op->StencilDepthFailOp = (D3D12_STENCIL_OP)0;
   op->StencilPassOp      = (D3D12_STENCIL_OP)0;
   op->StencilFunc        = (D3D12_COMPARISON_FUNC)0;
}

static void dx12_depth_desc(D3D12_DEPTH_STENCIL_DESC *desc, uint32_t ds)
{
   /* less and greater swapped: depth is inverted */
   static const D3D12_COMPARISON_FUNC compare_funcs[8] = {
      D3D12_COMPARISON_FUNC_NEVER,      D3D12_COMPARISON_FUNC_GREATER,
      D3D12_COMPARISON_FUNC_EQUAL,      D3D12_COMPARISON_FUNC_GREATER_EQUAL,
      D3D12_COMPARISON_FUNC_LESS,       D3D12_COMPARISON_FUNC_NOT_EQUAL,
      D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_COMPARISON_FUNC_ALWAYS
   };
   desc->DepthEnable      = DS_TEST(ds);
   desc->DepthWriteMask   = DS_UPDATE(ds) ? D3D12_DEPTH_WRITE_MASK_ALL
      : D3D12_DEPTH_WRITE_MASK_ZERO;
   desc->DepthFunc        = compare_funcs[DS_FUNC(ds)];
   desc->StencilEnable    = FALSE;
   desc->StencilReadMask  = 0;
   desc->StencilWriteMask = 0;
   dx12_stencil_op_off(&desc->FrontFace);
   dx12_stencil_op_off(&desc->BackFace);
}

/* The motion vectors, the second target, where the pipeline writes them
 * (mv_target): written by the specialized GX shaders (gx) where the colour
 * is, unblended; else kept */
static void dx12_blend_desc(D3D12_BLEND_DESC *desc, uint32_t bs, bool mv_target, bool gx)
{
   static const D3D12_BLEND src_dual_src_factors[8] = {
      D3D12_BLEND_ZERO,           D3D12_BLEND_ONE,           D3D12_BLEND_DEST_COLOR,
      D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_SRC1_ALPHA,    D3D12_BLEND_INV_SRC1_ALPHA,
      D3D12_BLEND_DEST_ALPHA,     D3D12_BLEND_INV_DEST_ALPHA
   };
   static const D3D12_BLEND dst_dual_src_factors[8] = {
      D3D12_BLEND_ZERO,          D3D12_BLEND_ONE,           D3D12_BLEND_SRC_COLOR,
      D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_SRC1_ALPHA,    D3D12_BLEND_INV_SRC1_ALPHA,
      D3D12_BLEND_DEST_ALPHA,    D3D12_BLEND_INV_DEST_ALPHA
   };
   static const D3D12_BLEND src_factors[8] = {
      D3D12_BLEND_ZERO,           D3D12_BLEND_ONE,           D3D12_BLEND_DEST_COLOR,
      D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_SRC_ALPHA,     D3D12_BLEND_INV_SRC_ALPHA,
      D3D12_BLEND_DEST_ALPHA,     D3D12_BLEND_INV_DEST_ALPHA
   };
   static const D3D12_BLEND dst_factors[8] = {
      D3D12_BLEND_ZERO,          D3D12_BLEND_ONE,           D3D12_BLEND_SRC_COLOR,
      D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_SRC_ALPHA,     D3D12_BLEND_INV_SRC_ALPHA,
      D3D12_BLEND_DEST_ALPHA,    D3D12_BLEND_INV_DEST_ALPHA
   };
   static const D3D12_LOGIC_OP logic_ops[16] = {
      D3D12_LOGIC_OP_CLEAR,         D3D12_LOGIC_OP_AND,
      D3D12_LOGIC_OP_AND_REVERSE,   D3D12_LOGIC_OP_COPY,
      D3D12_LOGIC_OP_AND_INVERTED,  D3D12_LOGIC_OP_NOOP,
      D3D12_LOGIC_OP_XOR,           D3D12_LOGIC_OP_OR,
      D3D12_LOGIC_OP_NOR,           D3D12_LOGIC_OP_EQUIV,
      D3D12_LOGIC_OP_INVERT,        D3D12_LOGIC_OP_OR_REVERSE,
      D3D12_LOGIC_OP_COPY_INVERTED, D3D12_LOGIC_OP_OR_INVERTED,
      D3D12_LOGIC_OP_NAND,          D3D12_LOGIC_OP_SET
   };
   const D3D12_BLEND *src;
   const D3D12_BLEND *dst;
   unsigned i;
   desc->AlphaToCoverageEnable  = FALSE;
   desc->IndependentBlendEnable = FALSE;
   for (i = 0; i < 8; i++)
   {
      D3D12_RENDER_TARGET_BLEND_DESC *rt = &desc->RenderTarget[i];
      rt->BlendEnable           = FALSE;
      rt->LogicOpEnable         = FALSE;
      rt->SrcBlend              = (D3D12_BLEND)0;
      rt->DestBlend             = (D3D12_BLEND)0;
      rt->BlendOp               = (D3D12_BLEND_OP)0;
      rt->SrcBlendAlpha         = (D3D12_BLEND)0;
      rt->DestBlendAlpha        = (D3D12_BLEND)0;
      rt->BlendOpAlpha          = (D3D12_BLEND_OP)0;
      rt->LogicOp               = (D3D12_LOGIC_OP)0;
      rt->RenderTargetWriteMask = 0;
   }

   /* the one target */
   if (BS_COLOR_UPDATE(bs))
      desc->RenderTarget[0].RenderTargetWriteMask |= D3D12_COLOR_WRITE_ENABLE_RED
         | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
   if (BS_ALPHA_UPDATE(bs))
      desc->RenderTarget[0].RenderTargetWriteMask |= D3D12_COLOR_WRITE_ENABLE_ALPHA;

   if (mv_target)
   {
      desc->IndependentBlendEnable = TRUE;
      if (gx && !BS_BLEND(bs) && BS_COLOR_UPDATE(bs))
         desc->RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED
            | D3D12_COLOR_WRITE_ENABLE_GREEN;
   }

   /* blending before the logic op */
   desc->RenderTarget[0].BlendEnable = BS_BLEND(bs);
   if (!BS_BLEND(bs))
   {
      desc->RenderTarget[0].LogicOpEnable = BS_LOGIC_OP(bs);
      if (BS_LOGIC_OP(bs))
         desc->RenderTarget[0].LogicOp = logic_ops[BS_LOGIC_MODE(bs)];
      return;
   }
   src = BS_DUAL_SRC(bs) ? src_dual_src_factors : src_factors;
   dst = BS_DUAL_SRC(bs) ? dst_dual_src_factors : dst_factors;
   desc->RenderTarget[0].BlendOp        = BS_SUBTRACT(bs) ? D3D12_BLEND_OP_REV_SUBTRACT
      : D3D12_BLEND_OP_ADD;
   desc->RenderTarget[0].BlendOpAlpha   = BS_SUBTRACT_A(bs) ? D3D12_BLEND_OP_REV_SUBTRACT
      : D3D12_BLEND_OP_ADD;
   desc->RenderTarget[0].SrcBlend       = src[BS_SRC(bs)];
   desc->RenderTarget[0].SrcBlendAlpha  = src[BS_SRC_A(bs)];
   desc->RenderTarget[0].DestBlend      = dst[BS_DST(bs)];
   desc->RenderTarget[0].DestBlendAlpha = dst[BS_DST_A(bs)];
}

struct gfx_pipeline *dx12_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length)
{
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
   struct dx12_pipeline *pipeline;
   ID3D12PipelineState *pso = NULL;
   ID3D12Device *device;
   const uint32_t fb  = config->framebuffer;
   const uint32_t rs  = config->rasterization;
   const uint32_t bs  = config->blending;
   /* a second target where the framebuffer has one, but for a second blend source or a logic
    * op, which take the one target alone */
   const bool mv_target = FB_MOTION(fb) && !(BS_BLEND(bs) && BS_DUAL_SRC(bs)) && !BS_LOGIC_OP(bs);
   HRESULT hr;
   unsigned i;
   (void)self;

   switch (config->usage)
   {
      case GFX_PIPELINE_GX:
      case GFX_PIPELINE_GX_UBER:
         desc.pRootSignature = dx12_root_signature(DX12_ROOT_GX);
         break;
      case GFX_PIPELINE_UTILITY:
         desc.pRootSignature = dx12_root_signature(DX12_ROOT_UTILITY);
         break;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Unknown pipeline layout.");
         return NULL;
   }

   desc.VS                            = dx12_stage_code(config->vertex_shader);
   desc.PS                            = dx12_stage_code(config->pixel_shader);
   desc.DS                            = dx12_stage_code(NULL);
   desc.HS                            = dx12_stage_code(NULL);
   desc.GS                            = dx12_stage_code(config->geometry_shader);
   desc.StreamOutput.pSODeclaration   = NULL;
   desc.StreamOutput.NumEntries       = 0;
   desc.StreamOutput.pBufferStrides   = NULL;
   desc.StreamOutput.NumStrides       = 0;
   desc.StreamOutput.RasterizedStream = 0;
   dx12_blend_desc(&desc.BlendState, bs, mv_target, config->usage == GFX_PIPELINE_GX);
   desc.SampleMask                    = 0xFFFFFFFF;
   dx12_rasterizer_desc(&desc.RasterizerState, rs, fb);
   dx12_depth_desc(&desc.DepthStencilState, config->depth);
   if (config->vertex_format)
   {
      const struct dx12_vertex_format *vf = (const struct dx12_vertex_format*)config->vertex_format;
      desc.InputLayout.pInputElementDescs = vf->attributes;
      desc.InputLayout.NumElements        = vf->num_attributes;
   }
   else
   {
      desc.InputLayout.pInputElementDescs = NULL;
      desc.InputLayout.NumElements        = 0;
   }
   desc.IBStripCutValue       = RS_PRIMITIVE(rs) == 3 ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF
      : D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   desc.PrimitiveTopologyType = s_topology_types[RS_PRIMITIVE(rs)];
   desc.NumRenderTargets      = 0;
   for (i = 0; i < 8; i++)
      desc.RTVFormats[i] = DXGI_FORMAT_UNKNOWN;
   desc.DSVFormat             = DXGI_FORMAT_UNKNOWN;
   if (FB_COLOR_FORMAT(fb) != GFX_TEXFMT_UNDEFINED)
   {
      desc.NumRenderTargets = 1;
      desc.RTVFormats[0]    = d3d_rtv_format(FB_COLOR_FORMAT(fb), BS_LOGIC_OP(bs));
      if (mv_target)
      {
         desc.NumRenderTargets = 2;
         desc.RTVFormats[1]    = DXGI_FORMAT_R16G16_FLOAT;
      }
   }
   if (FB_DEPTH_FORMAT(fb) != GFX_TEXFMT_UNDEFINED)
      desc.DSVFormat = d3d_dsv_format(FB_DEPTH_FORMAT(fb));
   desc.SampleDesc.Count                = FB_SAMPLES(fb);
   desc.SampleDesc.Quality              = 0;
   desc.NodeMask                        = 1;
   desc.CachedPSO.pCachedBlob           = cache_data;
   desc.CachedPSO.CachedBlobSizeInBytes = cache_data_length;
   desc.Flags                           = D3D12_PIPELINE_STATE_FLAG_NONE;

   device = dx12_device();
   hr     = device->lpVtbl->CreateGraphicsPipelineState(device, &desc, &s_iid_pipeline_state,
         (void**)&pso);
   if (FAILED(hr))
   {
      dx12_objects_failed(cache_data ? "CreateGraphicsPipelineState() with cache data"
            : "CreateGraphicsPipelineState()", hr);
      return NULL;
   }

   pipeline = (struct dx12_pipeline*)malloc(sizeof(*pipeline));
   if (!pipeline)
   {
      pso->lpVtbl->Release(pso);
      return NULL;
   }
   pipeline->base.config         = *config;
   pipeline->pipeline            = pso;
   pipeline->root_signature      = desc.pRootSignature;
   pipeline->primitive_topology  = s_topologies[RS_PRIMITIVE(rs)];
   pipeline->use_integer_rtv     = !BS_BLEND(bs) && BS_LOGIC_OP(bs);
   pipeline->use_mv_target       = mv_target && FB_COLOR_FORMAT(fb) != GFX_TEXFMT_UNDEFINED;
   return &pipeline->base;
}

void dx12_pipeline_delete(struct gfx_pipeline *pipeline)
{
   struct dx12_pipeline *p = (struct dx12_pipeline*)pipeline;
   if (!p)
      return;
   p->pipeline->lpVtbl->Release(p->pipeline);
   free(p);
}

size_t dx12_pipeline_write_cache_data(const struct gfx_pipeline *pipeline,
      gfx_cache_reserve_fn reserve, void *ctx)
{
   const struct dx12_pipeline *p = (const struct dx12_pipeline*)pipeline;
   ID3DBlob *blob                = NULL;
   size_t size                   = 0;
   uint8_t *out;
   HRESULT hr = p->pipeline->lpVtbl->GetCachedBlob(p->pipeline, &blob);
   if (FAILED(hr))
   {
      dx12_objects_failed("ID3D12Pipeline::GetCachedBlob()", hr);
      return 0;
   }
   /* the driver's blob, gone with it: copied once, into the store */
   out = reserve(ctx, blob->lpVtbl->GetBufferSize(blob));
   if (out)
   {
      size = blob->lpVtbl->GetBufferSize(blob);
      memcpy(out, blob->lpVtbl->GetBufferPointer(blob), size);
   }
   blob->lpVtbl->Release(blob);
   return size;
}

/* A vertex attribute's DXGI format: by its ComponentFormat (UByte, Byte,
 * UShort, Short, Float, then three read as float) and component count */
static DXGI_FORMAT dx12_attribute_format(const struct gfx_attribute *attr)
{
   static const DXGI_FORMAT float_formats[5][4] = {
      {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
         DXGI_FORMAT_R8G8B8A8_UNORM},
      {DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8G8_SNORM, DXGI_FORMAT_R8G8B8A8_SNORM,
         DXGI_FORMAT_R8G8B8A8_SNORM},
      {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM,
         DXGI_FORMAT_R16G16B16A16_UNORM},
      {DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R16G16B16A16_SNORM,
         DXGI_FORMAT_R16G16B16A16_SNORM},
      {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT,
         DXGI_FORMAT_R32G32B32A32_FLOAT}
   };
   static const DXGI_FORMAT integer_formats[5][4] = {
      {DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8B8A8_UINT,
         DXGI_FORMAT_R8G8B8A8_UINT},
      {DXGI_FORMAT_R8_SINT, DXGI_FORMAT_R8G8_SINT, DXGI_FORMAT_R8G8B8A8_SINT,
         DXGI_FORMAT_R8G8B8A8_SINT},
      {DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16B16A16_UINT,
         DXGI_FORMAT_R16G16B16A16_UINT},
      {DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R16G16_SINT, DXGI_FORMAT_R16G16B16A16_SINT,
         DXGI_FORMAT_R16G16B16A16_SINT},
      {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT,
         DXGI_FORMAT_R32G32B32A32_FLOAT}
   };
   const uint32_t type = attr->type < 4 ? attr->type : 4;
   const int index     = attr->components - 1;
   return attr->integer ? integer_formats[type][index] : float_formats[type][index];
}

/* An attribute, if enabled, at semantic index index (ShaderAttrib) */
static void dx12_add_attribute(struct dx12_vertex_format *vf, const struct gfx_attribute *attr,
      uint32_t index)
{
   D3D12_INPUT_ELEMENT_DESC *d;
   if (!attr->enable || vf->num_attributes == DX12_MAX_VERTEX_ATTRIBUTES)
      return;
   d = &vf->attributes[vf->num_attributes++];
   d->SemanticName         = "TEXCOORD";
   d->SemanticIndex        = index;
   d->Format               = dx12_attribute_format(attr);
   d->InputSlot            = 0;
   d->AlignedByteOffset    = (UINT)attr->offset;
   d->InputSlotClass       = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
   d->InstanceDataStepRate = 0;
}

struct gfx_vertex_format *dx12_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   /* ShaderAttrib: position 0, position matrix 1, normals 2, colours 5,
    * texture coordinates 8 */
   struct dx12_vertex_format *vf = (struct dx12_vertex_format*)malloc(sizeof(*vf));
   uint32_t i;
   (void)self;
   if (!vf)
      return NULL;
   vf->base.decl      = *decl;
   vf->num_attributes = 0;
   dx12_add_attribute(vf, &decl->position, 0);
   for (i = 0; i < 3; i++)
      dx12_add_attribute(vf, &decl->normals[i], 2 + i);
   for (i = 0; i < 2; i++)
      dx12_add_attribute(vf, &decl->colors[i], 5 + i);
   for (i = 0; i < 8; i++)
      dx12_add_attribute(vf, &decl->texcoords[i], 8 + i);
   dx12_add_attribute(vf, &decl->posmtx, 1);
   return &vf->base;
}

void dx12_vertex_format_delete(struct gfx_vertex_format *format)
{
   free(format);
}
