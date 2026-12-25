/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the Direct3D 11 backend has bound on the context, and what the next draw is to have:
 * the difference is applied before a draw. And the state objects, one of each state there is.
 * The bindings are the context's thread's; the state objects are made on any thread. */
#ifndef VIDEOBACKENDS_D3D_DX11STATE_H
#define VIDEOBACKENDS_D3D_DX11STATE_H

#include <retro_inline.h>

#include "VideoBackends/D3D/DX11Context.h"
#include "VideoBackends/D3D/DX11Texture.h"

RETRO_BEGIN_DECLS

/* VideoCommon::MAX_PIXEL_SHADER_SAMPLERS, MAX_COMPUTE_SHADER_SAMPLERS */
#define DX11_PIXEL_SAMPLERS   16
#define DX11_COMPUTE_SAMPLERS 8

/* What changed since it was applied: a bit for each texture, then each sampler, then these */
#define DX11_DIRTY_TEXTURE(i)        ((uint64_t)1 << (i))
#define DX11_DIRTY_SAMPLER(i)        ((uint64_t)1 << (DX11_PIXEL_SAMPLERS + (i)))
#define DX11_DIRTY_TEXTURES          (((uint64_t)1 << (2 * DX11_PIXEL_SAMPLERS)) - 1)
#define DX11_DIRTY_PIXEL_CONSTANTS   ((uint64_t)1 << 32)
#define DX11_DIRTY_VERTEX_CONSTANTS  ((uint64_t)1 << 33)
#define DX11_DIRTY_GEOMETRY_CONSTANTS ((uint64_t)1 << 34)
#define DX11_DIRTY_VERTEX_BUFFER     ((uint64_t)1 << 35)
#define DX11_DIRTY_INDEX_BUFFER      ((uint64_t)1 << 36)
#define DX11_DIRTY_PIXEL_SHADER      ((uint64_t)1 << 37)
#define DX11_DIRTY_VERTEX_SHADER     ((uint64_t)1 << 38)
#define DX11_DIRTY_GEOMETRY_SHADER   ((uint64_t)1 << 39)
#define DX11_DIRTY_INPUT_ASSEMBLER   ((uint64_t)1 << 40)
#define DX11_DIRTY_BLEND             ((uint64_t)1 << 41)
#define DX11_DIRTY_DEPTH             ((uint64_t)1 << 42)
#define DX11_DIRTY_RASTERIZER        ((uint64_t)1 << 43)
#define DX11_DIRTY_FRAMEBUFFER       ((uint64_t)1 << 44)

struct dx11_resources
{
   ID3D11ShaderResourceView  *textures[DX11_PIXEL_SAMPLERS];
   ID3D11SamplerState        *samplers[DX11_PIXEL_SAMPLERS];
   ID3D11Buffer              *pixel_constants[2];
   ID3D11Buffer              *vertex_constants;
   ID3D11Buffer              *geometry_constants;
   ID3D11Buffer              *vertex_buffer;
   ID3D11Buffer              *index_buffer;
   UINT                       vertex_stride;
   UINT                       vertex_offset;
   D3D11_PRIMITIVE_TOPOLOGY   topology;
   ID3D11InputLayout         *input_layout;
   ID3D11PixelShader         *pixel_shader;
   ID3D11VertexShader        *vertex_shader;
   ID3D11GeometryShader      *geometry_shader;
   ID3D11BlendState          *blend;
   ID3D11DepthStencilState   *depth;
   ID3D11RasterizerState     *rasterizer;
   const dx11_framebuffer_t  *framebuffer;
   ID3D11UnorderedAccessView *uav;  /* the bounding box's, beside the render target */
   bool                       integer_rtv;
};

struct dx11_state
{
   struct dx11_resources pending;
   struct dx11_resources current;
   uint64_t              dirty;
   /* the compute stage's, brought up to the graphics stages' when it runs */
   ID3D11Buffer              *compute_constants;
   ID3D11ShaderResourceView  *compute_textures[DX11_COMPUTE_SAMPLERS];
   ID3D11SamplerState        *compute_samplers[DX11_COMPUTE_SAMPLERS];
   ID3D11UnorderedAccessView *compute_images[DX11_COMPUTE_SAMPLERS];
   ID3D11ComputeShader       *compute_shader;
   bool                       active;
};
extern struct dx11_state g_dx11_state;

/* Nothing bound, on a context just taken; and none to bind on */
void dx11_state_reset(void);
void dx11_state_shutdown(void);

static INLINE void dx11_state_set_blend(ID3D11BlendState *state)
{
   if (g_dx11_state.current.blend != state)
      g_dx11_state.dirty |= DX11_DIRTY_BLEND;
   g_dx11_state.pending.blend = state;
}

static INLINE void dx11_state_set_depth(ID3D11DepthStencilState *state)
{
   if (g_dx11_state.current.depth != state)
      g_dx11_state.dirty |= DX11_DIRTY_DEPTH;
   g_dx11_state.pending.depth = state;
}

static INLINE void dx11_state_set_rasterizer(ID3D11RasterizerState *state)
{
   if (g_dx11_state.current.rasterizer != state)
      g_dx11_state.dirty |= DX11_DIRTY_RASTERIZER;
   g_dx11_state.pending.rasterizer = state;
}

static INLINE void dx11_state_set_texture(uint32_t index, ID3D11ShaderResourceView *texture)
{
   if (g_dx11_state.current.textures[index] != texture)
      g_dx11_state.dirty |= DX11_DIRTY_TEXTURE(index);
   g_dx11_state.pending.textures[index] = texture;
}

static INLINE void dx11_state_set_sampler(uint32_t index, ID3D11SamplerState *sampler)
{
   if (g_dx11_state.current.samplers[index] != sampler)
      g_dx11_state.dirty |= DX11_DIRTY_SAMPLER(index);
   g_dx11_state.pending.samplers[index] = sampler;
}

static INLINE void dx11_state_set_pixel_constants(ID3D11Buffer *buffer0, ID3D11Buffer *buffer1)
{
   if (g_dx11_state.current.pixel_constants[0] != buffer0
         || g_dx11_state.current.pixel_constants[1] != buffer1)
      g_dx11_state.dirty |= DX11_DIRTY_PIXEL_CONSTANTS;
   g_dx11_state.pending.pixel_constants[0] = buffer0;
   g_dx11_state.pending.pixel_constants[1] = buffer1;
}

static INLINE void dx11_state_set_vertex_constants(ID3D11Buffer *buffer)
{
   if (g_dx11_state.current.vertex_constants != buffer)
      g_dx11_state.dirty |= DX11_DIRTY_VERTEX_CONSTANTS;
   g_dx11_state.pending.vertex_constants = buffer;
}

static INLINE void dx11_state_set_geometry_constants(ID3D11Buffer *buffer)
{
   if (g_dx11_state.current.geometry_constants != buffer)
      g_dx11_state.dirty |= DX11_DIRTY_GEOMETRY_CONSTANTS;
   g_dx11_state.pending.geometry_constants = buffer;
}

static INLINE void dx11_state_set_vertex_buffer(ID3D11Buffer *buffer, UINT stride, UINT offset)
{
   if (g_dx11_state.current.vertex_buffer != buffer
         || g_dx11_state.current.vertex_stride != stride
         || g_dx11_state.current.vertex_offset != offset)
      g_dx11_state.dirty |= DX11_DIRTY_VERTEX_BUFFER;
   g_dx11_state.pending.vertex_buffer = buffer;
   g_dx11_state.pending.vertex_stride = stride;
   g_dx11_state.pending.vertex_offset = offset;
}

static INLINE void dx11_state_set_index_buffer(ID3D11Buffer *buffer)
{
   if (g_dx11_state.current.index_buffer != buffer)
      g_dx11_state.dirty |= DX11_DIRTY_INDEX_BUFFER;
   g_dx11_state.pending.index_buffer = buffer;
}

static INLINE void dx11_state_set_topology(D3D11_PRIMITIVE_TOPOLOGY topology)
{
   if (g_dx11_state.current.topology != topology)
      g_dx11_state.dirty |= DX11_DIRTY_INPUT_ASSEMBLER;
   g_dx11_state.pending.topology = topology;
}

static INLINE void dx11_state_set_input_layout(ID3D11InputLayout *layout)
{
   if (g_dx11_state.current.input_layout != layout)
      g_dx11_state.dirty |= DX11_DIRTY_INPUT_ASSEMBLER;
   g_dx11_state.pending.input_layout = layout;
}

static INLINE void dx11_state_set_pixel_shader(ID3D11PixelShader *shader)
{
   if (g_dx11_state.current.pixel_shader != shader)
      g_dx11_state.dirty |= DX11_DIRTY_PIXEL_SHADER;
   g_dx11_state.pending.pixel_shader = shader;
}

static INLINE void dx11_state_set_vertex_shader(ID3D11VertexShader *shader)
{
   if (g_dx11_state.current.vertex_shader != shader)
      g_dx11_state.dirty |= DX11_DIRTY_VERTEX_SHADER;
   g_dx11_state.pending.vertex_shader = shader;
}

static INLINE void dx11_state_set_geometry_shader(ID3D11GeometryShader *shader)
{
   if (g_dx11_state.current.geometry_shader != shader)
      g_dx11_state.dirty |= DX11_DIRTY_GEOMETRY_SHADER;
   g_dx11_state.pending.geometry_shader = shader;
}

static INLINE void dx11_state_set_framebuffer(const dx11_framebuffer_t *framebuffer)
{
   if (g_dx11_state.current.framebuffer != framebuffer)
      g_dx11_state.dirty |= DX11_DIRTY_FRAMEBUFFER;
   g_dx11_state.pending.framebuffer = framebuffer;
}

static INLINE void dx11_state_set_om_uav(ID3D11UnorderedAccessView *uav)
{
   if (g_dx11_state.current.uav != uav)
      g_dx11_state.dirty |= DX11_DIRTY_FRAMEBUFFER;
   g_dx11_state.pending.uav = uav;
}

static INLINE void dx11_state_set_integer_rtv(bool enable)
{
   if (g_dx11_state.current.integer_rtv != enable)
      g_dx11_state.dirty |= DX11_DIRTY_FRAMEBUFFER;
   g_dx11_state.pending.integer_rtv = enable;
}

/* A framebuffer that goes is the one drawn into no longer: another made where it was is not
 * it */
void dx11_state_forget_framebuffer(const dx11_framebuffer_t *framebuffer);
/* Takes the vertex and index buffers off the input assembler now, so that they can stay mapped
 * through draws that use neither */
void dx11_state_unbind_input_buffers(void);
/* A texture off every slot it is in; the slots it was in, as a mask */
uint32_t dx11_state_unset_texture(ID3D11ShaderResourceView *srv);
/* The textures and samplers alone */
void dx11_state_apply_textures(void);
/* Before a draw: what changed is bound */
void dx11_state_apply(void);
/* Everything bound again, after someone else used the context */
void dx11_state_restore(void);

/* The compute stage's, which is not kept track of beyond these: seldom used */
void dx11_state_set_compute_uav(uint32_t index, ID3D11UnorderedAccessView *uav);
void dx11_state_set_compute_shader(ID3D11ComputeShader *shader);
void dx11_state_sync_compute(void);

/* The state objects, owned here: not for the caller to release. Their words are the render
 * states' (VideoCommon/GfxState.h). */
bool dx11_state_cache_create(void);
void dx11_state_cache_destroy(void);
ID3D11SamplerState *dx11_sampler_state(const struct gfx_sampler_state *state);
ID3D11BlendState *dx11_blend_state(uint32_t state);
ID3D11RasterizerState *dx11_rasterizer_state(uint32_t state);
ID3D11DepthStencilState *dx11_depth_state(uint32_t state);
D3D11_PRIMITIVE_TOPOLOGY dx11_topology(uint32_t rasterization_state);

RETRO_END_DECLS

#endif
