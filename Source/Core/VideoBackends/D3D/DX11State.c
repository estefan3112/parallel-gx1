/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <float.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "VideoBackends/D3D/DX11State.h"

#include "Common/AtomicMap.h"
#include "Common/Logging/LogC.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

#define CTX     (g_dx11.context)
#define CALL(f) CTX->lpVtbl->f

struct dx11_state g_dx11_state;

/* Filled on the video thread and by the shader compilers' alike; each slot holds one reference
 * to its state object. Keyed by the states' words. */
static atomic_slot_map_t *s_depth_states;
static atomic_slot_map_t *s_rasterizer_states;
static atomic_slot_map_t *s_blend_states;
static atomic_slot_map_t *s_sampler_states;

void dx11_state_reset(void)
{
   memset(&g_dx11_state, 0, sizeof(g_dx11_state));
   g_dx11_state.active = true;
}

void dx11_state_shutdown(void)
{
   memset(&g_dx11_state, 0, sizeof(g_dx11_state));
}

void dx11_state_forget_framebuffer(const dx11_framebuffer_t *framebuffer)
{
   if (g_dx11_state.current.framebuffer == framebuffer)
      g_dx11_state.current.framebuffer = NULL;
   if (g_dx11_state.pending.framebuffer == framebuffer)
      g_dx11_state.pending.framebuffer = NULL;
}

void dx11_state_unbind_input_buffers(void)
{
   struct dx11_resources *current = &g_dx11_state.current;
   struct dx11_resources *pending = &g_dx11_state.pending;
   ID3D11Buffer *no_buffer        = NULL;
   const UINT zero                = 0;
   if (current->vertex_buffer)
      CALL(IASetVertexBuffers)(CTX, 0, 1, &no_buffer, &zero, &zero);
   if (current->index_buffer)
      CALL(IASetIndexBuffer)(CTX, NULL, DXGI_FORMAT_R16_UINT, 0);
   current->vertex_buffer = NULL;
   current->vertex_stride = 0;
   current->vertex_offset = 0;
   current->index_buffer  = NULL;
   pending->vertex_buffer = NULL;
   pending->vertex_stride = 0;
   pending->vertex_offset = 0;
   pending->index_buffer  = NULL;
}

/* The render target, with the bounding box's view beside it where there are bounding boxes */
static void framebuffer_bind(const struct dx11_resources *res)
{
   const dx11_framebuffer_t *fb = res->framebuffer;
   ID3D11RenderTargetView *const *rtv = res->integer_rtv ? &fb->integer_rtv : &fb->rtv;
   if (g_backend_info.bSupportsBBox)
      CALL(OMSetRenderTargetsAndUnorderedAccessViews)(CTX, 1, rtv, fb->dsv, 2, 1,
            (ID3D11UnorderedAccessView *const*)&res->uav, NULL);
   else
      CALL(OMSetRenderTargets)(CTX, 1, rtv, fb->dsv);
}

void dx11_state_apply_textures(void)
{
   struct dx11_resources *current = &g_dx11_state.current;
   struct dx11_resources *pending = &g_dx11_state.pending;
   uint64_t dirty                 = g_dx11_state.dirty & DX11_DIRTY_TEXTURES;
   uint32_t i;
   if (!dirty)
      return;

   for (i = 0; i < DX11_PIXEL_SAMPLERS; i++)
   {
      if ((dirty & DX11_DIRTY_TEXTURE(i)) && current->textures[i] != pending->textures[i])
      {
         CALL(PSSetShaderResources)(CTX, i, 1, &pending->textures[i]);
         current->textures[i] = pending->textures[i];
      }
   }
   for (i = 0; i < DX11_PIXEL_SAMPLERS; i++)
   {
      if ((dirty & DX11_DIRTY_SAMPLER(i)) && current->samplers[i] != pending->samplers[i])
      {
         CALL(PSSetSamplers)(CTX, i, 1, &pending->samplers[i]);
         current->samplers[i] = pending->samplers[i];
      }
   }
   g_dx11_state.dirty &= ~DX11_DIRTY_TEXTURES;
}

void dx11_state_apply(void)
{
   struct dx11_resources *current = &g_dx11_state.current;
   struct dx11_resources *pending = &g_dx11_state.pending;
   const uint64_t dirty           = g_dx11_state.dirty;
   if (!dirty)
      return;

   /* The framebuffer before the textures: the runtime unbinds a texture that would be read and
    * drawn into. */
   if ((dirty & DX11_DIRTY_FRAMEBUFFER) && pending->framebuffer)
   {
      framebuffer_bind(pending);
      current->framebuffer = pending->framebuffer;
      current->uav         = pending->uav;
      current->integer_rtv = pending->integer_rtv;
   }

   if (dirty & (DX11_DIRTY_PIXEL_CONSTANTS | DX11_DIRTY_VERTEX_CONSTANTS
            | DX11_DIRTY_GEOMETRY_CONSTANTS))
   {
      if (current->pixel_constants[0] != pending->pixel_constants[0]
            || current->pixel_constants[1] != pending->pixel_constants[1])
      {
         CALL(PSSetConstantBuffers)(CTX, 0, 1, &pending->pixel_constants[0]);
         CALL(PSSetConstantBuffers)(CTX, 1, 1, &pending->pixel_constants[1]);
         current->pixel_constants[0] = pending->pixel_constants[0];
         current->pixel_constants[1] = pending->pixel_constants[1];
      }
      if (current->vertex_constants != pending->vertex_constants)
      {
         CALL(VSSetConstantBuffers)(CTX, 0, 1, &pending->vertex_constants);
         CALL(VSSetConstantBuffers)(CTX, 1, 1, &pending->vertex_constants);
         current->vertex_constants = pending->vertex_constants;
      }
      if (current->geometry_constants != pending->geometry_constants)
      {
         CALL(GSSetConstantBuffers)(CTX, 0, 1, &pending->geometry_constants);
         current->geometry_constants = pending->geometry_constants;
      }
   }

   if (dirty & (DX11_DIRTY_VERTEX_BUFFER | DX11_DIRTY_INDEX_BUFFER
            | DX11_DIRTY_INPUT_ASSEMBLER))
   {
      if (current->vertex_buffer != pending->vertex_buffer
            || current->vertex_stride != pending->vertex_stride
            || current->vertex_offset != pending->vertex_offset)
      {
         CALL(IASetVertexBuffers)(CTX, 0, 1, &pending->vertex_buffer, &pending->vertex_stride,
               &pending->vertex_offset);
         current->vertex_buffer = pending->vertex_buffer;
         current->vertex_stride = pending->vertex_stride;
         current->vertex_offset = pending->vertex_offset;
      }
      if (current->index_buffer != pending->index_buffer)
      {
         CALL(IASetIndexBuffer)(CTX, pending->index_buffer, DXGI_FORMAT_R16_UINT, 0);
         current->index_buffer = pending->index_buffer;
      }
      if (current->topology != pending->topology)
      {
         CALL(IASetPrimitiveTopology)(CTX, pending->topology);
         current->topology = pending->topology;
      }
      if (current->input_layout != pending->input_layout)
      {
         CALL(IASetInputLayout)(CTX, pending->input_layout);
         current->input_layout = pending->input_layout;
      }
   }

   if (dirty & (DX11_DIRTY_PIXEL_SHADER | DX11_DIRTY_VERTEX_SHADER
            | DX11_DIRTY_GEOMETRY_SHADER))
   {
      if (current->pixel_shader != pending->pixel_shader)
      {
         CALL(PSSetShader)(CTX, pending->pixel_shader, NULL, 0);
         current->pixel_shader = pending->pixel_shader;
      }
      if (current->vertex_shader != pending->vertex_shader)
      {
         CALL(VSSetShader)(CTX, pending->vertex_shader, NULL, 0);
         current->vertex_shader = pending->vertex_shader;
      }
      if (current->geometry_shader != pending->geometry_shader)
      {
         CALL(GSSetShader)(CTX, pending->geometry_shader, NULL, 0);
         current->geometry_shader = pending->geometry_shader;
      }
   }

   if (dirty & DX11_DIRTY_BLEND)
   {
      CALL(OMSetBlendState)(CTX, pending->blend, NULL, 0xFFFFFFFF);
      current->blend = pending->blend;
   }
   if (dirty & DX11_DIRTY_DEPTH)
   {
      CALL(OMSetDepthStencilState)(CTX, pending->depth, 0);
      current->depth = pending->depth;
   }
   if (dirty & DX11_DIRTY_RASTERIZER)
   {
      CALL(RSSetState)(CTX, pending->rasterizer);
      current->rasterizer = pending->rasterizer;
   }

   dx11_state_apply_textures();
   g_dx11_state.dirty = 0;
}

uint32_t dx11_state_unset_texture(ID3D11ShaderResourceView *srv)
{
   uint32_t mask = 0;
   uint32_t i;
   for (i = 0; i < DX11_PIXEL_SAMPLERS; i++)
   {
      if (g_dx11_state.current.textures[i] == srv)
      {
         dx11_state_set_texture(i, NULL);
         mask |= 1u << i;
      }
   }
   return mask;
}

void dx11_state_set_compute_uav(uint32_t index, ID3D11UnorderedAccessView *uav)
{
   if (g_dx11_state.compute_images[index] == uav)
      return;
   g_dx11_state.compute_images[index] = uav;
   CALL(CSSetUnorderedAccessViews)(CTX, 0, DX11_COMPUTE_SAMPLERS, g_dx11_state.compute_images,
         NULL);
}

void dx11_state_set_compute_shader(ID3D11ComputeShader *shader)
{
   if (g_dx11_state.compute_shader == shader)
      return;
   g_dx11_state.compute_shader = shader;
   CALL(CSSetShader)(CTX, shader, NULL, 0);
}

void dx11_state_sync_compute(void)
{
   struct dx11_state *s                 = &g_dx11_state;
   const struct dx11_resources *pending = &s->pending;
   uint32_t start;
   uint32_t end;

   if (s->compute_constants != pending->pixel_constants[0])
   {
      s->compute_constants = pending->pixel_constants[0];
      CALL(CSSetConstantBuffers)(CTX, 0, 1, &s->compute_constants);
   }

   /* each run of slots that differ in one call */
   for (start = 0; start < DX11_COMPUTE_SAMPLERS;)
   {
      if (s->compute_textures[start] == pending->textures[start])
      {
         start++;
         continue;
      }
      s->compute_textures[start] = pending->textures[start];
      for (end = start + 1; end < DX11_COMPUTE_SAMPLERS; end++)
      {
         if (s->compute_textures[end] == pending->textures[end])
            break;
         s->compute_textures[end] = pending->textures[end];
      }
      CALL(CSSetShaderResources)(CTX, start, end - start, &s->compute_textures[start]);
      start = end;
   }

   for (start = 0; start < DX11_COMPUTE_SAMPLERS;)
   {
      if (s->compute_samplers[start] == pending->samplers[start])
      {
         start++;
         continue;
      }
      s->compute_samplers[start] = pending->samplers[start];
      for (end = start + 1; end < DX11_COMPUTE_SAMPLERS; end++)
      {
         if (s->compute_samplers[end] == pending->samplers[end])
            break;
         s->compute_samplers[end] = pending->samplers[end];
      }
      CALL(CSSetSamplers)(CTX, start, end - start, &s->compute_samplers[start]);
      start = end;
   }
}

/* What dx11_state_apply binds, all of it: the frontend's shader passes write over constant
 * buffer slots that are recorded as bound here still, which turned the picture black with a
 * preset. */
void dx11_state_restore(void)
{
   struct dx11_state *s                 = &g_dx11_state;
   const struct dx11_resources *pending = &s->pending;

   if (pending->framebuffer)
      framebuffer_bind(pending);

   CALL(PSSetConstantBuffers)(CTX, 0, 2, pending->pixel_constants);
   CALL(VSSetConstantBuffers)(CTX, 0, 1, &pending->vertex_constants);
   CALL(VSSetConstantBuffers)(CTX, 1, 1, &pending->vertex_constants);
   CALL(GSSetConstantBuffers)(CTX, 0, 1, &pending->geometry_constants);

   CALL(IASetVertexBuffers)(CTX, 0, 1, &pending->vertex_buffer, &pending->vertex_stride,
         &pending->vertex_offset);
   CALL(IASetIndexBuffer)(CTX, pending->index_buffer, DXGI_FORMAT_R16_UINT, 0);
   CALL(IASetPrimitiveTopology)(CTX, pending->topology);
   CALL(IASetInputLayout)(CTX, pending->input_layout);

   CALL(PSSetShaderResources)(CTX, 0, 8, pending->textures);
   CALL(PSSetSamplers)(CTX, 0, 8, pending->samplers);

   CALL(PSSetShader)(CTX, pending->pixel_shader, NULL, 0);
   CALL(VSSetShader)(CTX, pending->vertex_shader, NULL, 0);
   CALL(GSSetShader)(CTX, pending->geometry_shader, NULL, 0);

   CALL(OMSetBlendState)(CTX, pending->blend, NULL, 0xFFFFFFFF);
   CALL(OMSetDepthStencilState)(CTX, pending->depth, 0);
   CALL(RSSetState)(CTX, pending->rasterizer);

   /* the compute stage's, as last set */
   CALL(CSSetShader)(CTX, s->compute_shader, NULL, 0);
   CALL(CSSetConstantBuffers)(CTX, 0, 1, &s->compute_constants);
   CALL(CSSetShaderResources)(CTX, 0, DX11_COMPUTE_SAMPLERS, s->compute_textures);
   CALL(CSSetSamplers)(CTX, 0, DX11_COMPUTE_SAMPLERS, s->compute_samplers);
   CALL(CSSetUnorderedAccessViews)(CTX, 0, DX11_COMPUTE_SAMPLERS, s->compute_images, NULL);

   s->current = s->pending;
   s->dirty   = 0;
}

/* ---- the state objects */

bool dx11_state_cache_create(void)
{
   s_depth_states      = atomic_slot_map_new(1024);
   s_rasterizer_states = atomic_slot_map_new(1024);
   s_blend_states      = atomic_slot_map_new(1024);
   s_sampler_states    = atomic_slot_map_new(1024);
   return s_depth_states && s_rasterizer_states && s_blend_states && s_sampler_states;
}

static void slot_release(retro_atomic_ptr_t *slot, void *ctx)
{
   IUnknown *state = (IUnknown*)retro_atomic_exchange_ptr(slot, NULL);
   (void)ctx;
   if (state)
      state->lpVtbl->Release(state);
}

void dx11_state_cache_destroy(void)
{
   atomic_slot_map_t **maps[4];
   int i;
   maps[0] = &s_sampler_states;
   maps[1] = &s_blend_states;
   maps[2] = &s_rasterizer_states;
   maps[3] = &s_depth_states;
   for (i = 0; i < 4; i++)
   {
      if (!*maps[i])
         continue;
      atomic_slot_map_for_each(*maps[i], slot_release, NULL);
      atomic_slot_map_free(*maps[i]);
      *maps[i] = NULL;
   }
}

/* Making a state twice does no harm (Direct3D 11 hands back the same object): the thread that
 * comes second releases its own and takes the one that is there. */
static void *slot_publish(retro_atomic_ptr_t *slot, void *state)
{
   IUnknown *created = (IUnknown*)state;
   if (!created || retro_atomic_cas_ptr(slot, NULL, created))
      return created;
   created->lpVtbl->Release(created);
   return retro_atomic_load_acquire_ptr(slot);
}

ID3D11SamplerState *dx11_sampler_state(const struct gfx_sampler_state *state)
{
   static const D3D11_TEXTURE_ADDRESS_MODE address_modes[4] = {
      D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR,
      D3D11_TEXTURE_ADDRESS_CLAMP
   };
   /* by the mipmap, minification and magnification filters being linear */
   static const D3D11_FILTER filters[8] = {
      D3D11_FILTER_MIN_MAG_MIP_POINT,
      D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT,
      D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT,
      D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
      D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR,
      D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR,
      D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR,
      D3D11_FILTER_MIN_MAG_MIP_LINEAR
   };
   const uint32_t tm0             = state->tm0;
   const uint32_t tm1             = state->tm1;
   retro_atomic_ptr_t *const slot = atomic_slot_map_slot(s_sampler_states, state,
         sizeof(*state));
   ID3D11SamplerState *sampler    = NULL;
   D3D11_SAMPLER_DESC desc;
   HRESULT hr;
   if (!slot)
      return NULL;
   sampler = (ID3D11SamplerState*)retro_atomic_load_acquire_ptr(slot);
   if (sampler)
      return sampler;

   desc.Filter         = filters[(TM0_MIP_LINEAR(tm0) << 2) | (TM0_MAG_LINEAR(tm0) << 1)
      | TM0_MIN_LINEAR(tm0)];
   desc.AddressU       = address_modes[TM0_WRAP_U(tm0)];
   desc.AddressV       = address_modes[TM0_WRAP_V(tm0)];
   desc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
   desc.MipLODBias     = TM0_LOD_BIAS(tm0);
   desc.MaxAnisotropy  = 1;
   desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
   desc.BorderColor[0] = 1.0f;
   desc.BorderColor[1] = 1.0f;
   desc.BorderColor[2] = 1.0f;
   desc.BorderColor[3] = 1.0f;
   desc.MinLOD         = TM1_MIN_LOD(tm1);
   desc.MaxLOD         = TM1_MAX_LOD(tm1);
   if (TM0_ANISOTROPY(tm0) != 0)
   {
      desc.Filter        = D3D11_FILTER_ANISOTROPIC;
      desc.MaxAnisotropy = 1u << TM0_ANISOTROPY(tm0);
   }

   hr = g_dx11.device->lpVtbl->CreateSamplerState(g_dx11.device, &desc, &sampler);
   if (DX11_FAILED(hr, "Creating D3D sampler state failed"))
      sampler = NULL;
   return (ID3D11SamplerState*)slot_publish(slot, sampler);
}

static UINT8 write_mask(uint32_t state)
{
   UINT8 mask = 0;
   if (BS_COLOR_UPDATE(state))
      mask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN
         | D3D11_COLOR_WRITE_ENABLE_BLUE;
   if (BS_ALPHA_UPDATE(state))
      mask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
   return mask;
}

ID3D11BlendState *dx11_blend_state(uint32_t state)
{
   /* by SrcBlendFactor and DstBlendFactor; the source alpha's are the second source's with
    * dual source blending */
   static const D3D11_BLEND src_factors[2][8] = {
      {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
       D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
       D3D11_BLEND_INV_DEST_ALPHA},
      {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
       D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_DEST_ALPHA,
       D3D11_BLEND_INV_DEST_ALPHA}
   };
   static const D3D11_BLEND dst_factors[2][8] = {
      {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR,
       D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
       D3D11_BLEND_INV_DEST_ALPHA},
      {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR,
       D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_DEST_ALPHA,
       D3D11_BLEND_INV_DEST_ALPHA}
   };
   retro_atomic_ptr_t *const slot = atomic_slot_map_slot(s_blend_states, &state,
         sizeof(state));
   const uint32_t dual            = BS_DUAL_SRC(state);
   ID3D11BlendState *blend        = NULL;
   D3D11_BLEND_DESC desc;
   D3D11_RENDER_TARGET_BLEND_DESC *target = &desc.RenderTarget[0];
   HRESULT hr;
   if (!slot)
      return NULL;
   blend = (ID3D11BlendState*)retro_atomic_load_acquire_ptr(slot);
   if (blend)
      return blend;

   if (BS_LOGIC_OP(state) && g_backend_info.bSupportsLogicOp)
   {
      /* by LogicOp */
      static const D3D11_LOGIC_OP logic_ops[16] = {
         D3D11_LOGIC_OP_CLEAR,         D3D11_LOGIC_OP_AND,
         D3D11_LOGIC_OP_AND_REVERSE,   D3D11_LOGIC_OP_COPY,
         D3D11_LOGIC_OP_AND_INVERTED,  D3D11_LOGIC_OP_NOOP,
         D3D11_LOGIC_OP_XOR,           D3D11_LOGIC_OP_OR,
         D3D11_LOGIC_OP_NOR,           D3D11_LOGIC_OP_EQUIV,
         D3D11_LOGIC_OP_INVERT,        D3D11_LOGIC_OP_OR_REVERSE,
         D3D11_LOGIC_OP_COPY_INVERTED, D3D11_LOGIC_OP_OR_INVERTED,
         D3D11_LOGIC_OP_NAND,          D3D11_LOGIC_OP_SET
      };
      ID3D11BlendState1 *blend1 = NULL;
      D3D11_BLEND_DESC1 desc1;
      memset(&desc1, 0, sizeof(desc1));
      desc1.RenderTarget[0].RenderTargetWriteMask = write_mask(state);
      desc1.RenderTarget[0].LogicOpEnable         = TRUE;
      desc1.RenderTarget[0].LogicOp               = logic_ops[BS_LOGIC_MODE(state)];
      hr = g_dx11.device1->lpVtbl->CreateBlendState1(g_dx11.device1, &desc1, &blend1);
      if (SUCCEEDED(hr))
         return (ID3D11BlendState*)slot_publish(slot, blend1);
      {
         const common_hresult_text_t text = dx11_hr_text(hr);
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Creating D3D blend state failed with an error: %s", text.text);
      }
   }

   memset(&desc, 0, sizeof(desc));
   desc.AlphaToCoverageEnable    = FALSE;
   desc.IndependentBlendEnable   = FALSE;
   target->BlendEnable           = BS_BLEND(state);
   target->RenderTargetWriteMask = write_mask(state);
   target->SrcBlend              = src_factors[dual][BS_SRC(state)];
   target->SrcBlendAlpha         = src_factors[dual][BS_SRC_A(state)];
   target->DestBlend             = dst_factors[dual][BS_DST(state)];
   target->DestBlendAlpha        = dst_factors[dual][BS_DST_A(state)];
   target->BlendOp      = BS_SUBTRACT(state) ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
   target->BlendOpAlpha = BS_SUBTRACT_A(state) ? D3D11_BLEND_OP_REV_SUBTRACT :
      D3D11_BLEND_OP_ADD;

   hr = g_dx11.device->lpVtbl->CreateBlendState(g_dx11.device, &desc, &blend);
   if (DX11_FAILED(hr, "Creating D3D blend state failed"))
      blend = NULL;
   return (ID3D11BlendState*)slot_publish(slot, blend);
}

ID3D11RasterizerState *dx11_rasterizer_state(uint32_t state)
{
   /* by CullMode */
   static const D3D11_CULL_MODE cull_modes[4] = {
      D3D11_CULL_NONE, D3D11_CULL_BACK, D3D11_CULL_FRONT, D3D11_CULL_BACK
   };
   retro_atomic_ptr_t *const slot    = atomic_slot_map_slot(s_rasterizer_states, &state,
         sizeof(state));
   ID3D11RasterizerState *rasterizer = NULL;
   D3D11_RASTERIZER_DESC desc;
   HRESULT hr;
   if (!slot)
      return NULL;
   rasterizer = (ID3D11RasterizerState*)retro_atomic_load_acquire_ptr(slot);
   if (rasterizer)
      return rasterizer;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode      = D3D11_FILL_SOLID;
   desc.CullMode      = cull_modes[RS_CULL(state)];
   desc.ScissorEnable = TRUE;

   hr = g_dx11.device->lpVtbl->CreateRasterizerState(g_dx11.device, &desc, &rasterizer);
   if (DX11_FAILED(hr, "Creating D3D rasterizer state failed"))
      rasterizer = NULL;
   return (ID3D11RasterizerState*)slot_publish(slot, rasterizer);
}

ID3D11DepthStencilState *dx11_depth_state(uint32_t state)
{
   /* by CompareMode; less and greater change places, the depth being inverted */
   static const D3D11_COMPARISON_FUNC compare_funcs[8] = {
      D3D11_COMPARISON_NEVER,         D3D11_COMPARISON_GREATER, D3D11_COMPARISON_EQUAL,
      D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_LESS,    D3D11_COMPARISON_NOT_EQUAL,
      D3D11_COMPARISON_LESS_EQUAL,    D3D11_COMPARISON_ALWAYS
   };
   retro_atomic_ptr_t *const slot = atomic_slot_map_slot(s_depth_states, &state,
         sizeof(state));
   ID3D11DepthStencilState *depth = NULL;
   D3D11_DEPTH_STENCIL_DESC desc;
   HRESULT hr;
   if (!slot)
      return NULL;
   depth = (ID3D11DepthStencilState*)retro_atomic_load_acquire_ptr(slot);
   if (depth)
      return depth;

   desc.StencilEnable                = FALSE;
   desc.StencilReadMask              = D3D11_DEFAULT_STENCIL_READ_MASK;
   desc.StencilWriteMask             = D3D11_DEFAULT_STENCIL_WRITE_MASK;
   desc.FrontFace.StencilFailOp      = D3D11_STENCIL_OP_KEEP;
   desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
   desc.FrontFace.StencilPassOp      = D3D11_STENCIL_OP_KEEP;
   desc.FrontFace.StencilFunc        = D3D11_COMPARISON_ALWAYS;
   desc.BackFace                     = desc.FrontFace;
   if (DS_TEST(state))
   {
      desc.DepthEnable    = TRUE;
      desc.DepthWriteMask = DS_UPDATE(state) ? D3D11_DEPTH_WRITE_MASK_ALL :
         D3D11_DEPTH_WRITE_MASK_ZERO;
      desc.DepthFunc      = compare_funcs[DS_FUNC(state)];
   }
   else
   {
      /* nothing is written where nothing is tested */
      desc.DepthEnable    = FALSE;
      desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
      desc.DepthFunc      = D3D11_COMPARISON_GREATER;
   }

   hr = g_dx11.device->lpVtbl->CreateDepthStencilState(g_dx11.device, &desc, &depth);
   if (DX11_FAILED(hr, "Creating D3D depth stencil state failed"))
      depth = NULL;
   return (ID3D11DepthStencilState*)slot_publish(slot, depth);
}

D3D11_PRIMITIVE_TOPOLOGY dx11_topology(uint32_t rasterization_state)
{
   /* by PrimitiveType */
   static const D3D11_PRIMITIVE_TOPOLOGY topologies[4] = {
      D3D11_PRIMITIVE_TOPOLOGY_POINTLIST, D3D11_PRIMITIVE_TOPOLOGY_LINELIST,
      D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
   };
   return topologies[RS_PRIMITIVE(rasterization_state)];
}
