/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's device and vertex manager (DKGfx.h). */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/Deko3D/DKGfx.h"

#include "Common/Logging/LogC.h"
#include "VideoBackends/Deko3D/DKContext.h"
#include "VideoBackends/Deko3D/DKObjects.h"
#include "VideoCommon/VideoBackendKind.h"

/* The pixel stage's textures: VideoCommon's eight, then the texel
 * buffers' two (MaxwellCompiler.h) */
#define DEKO_SAMPLERS     8
#define DEKO_TEXEL_BUFFER 8
#define DEKO_TEXTURES     10
/* TexelBufferFormat: R8, R16, RGBA8, R32G32 */
#define DEKO_TEXEL_FORMATS      4
#define DEKO_TEXEL_SIZE(format) (1u << (format))
/* The frontend's sync indices are the bits of a word */
#define DEKO_MAX_OUTPUTS 32

/* Uniform buffers: the pixel shaders' block (and the utility shaders' in
 * both stages), the vertex shaders', the custom shaders', and the block
 * lines and points are widened by */
enum
{
   DEKO_UNIFORM_PIXEL = 0,
   DEKO_UNIFORM_VERTEX,
   DEKO_UNIFORM_CUSTOM,
   DEKO_UNIFORM_GEOMETRY,
   DEKO_UNIFORM_COUNT
};
/* Storage buffers: the bounding box, and the vertices of the shaders that
 * fetch them themselves */
#define DEKO_STORAGE_BBOX     0
#define DEKO_STORAGE_VERTICES 1

/* What is to be bound again before the next draw. The queue keeps what
 * one command list bound for the next. */
enum
{
   DIRTY_FRAMEBUFFER   = 1 << 0,
   DIRTY_SHADERS       = 1 << 1,
   DIRTY_STATE         = 1 << 2,
   DIRTY_VERTEX_FORMAT = 1 << 3,
   DIRTY_VERTEX_STRIDE = 1 << 4,
   DIRTY_TEXTURES      = 1 << 5,
   DIRTY_VIEWPORT      = 1 << 6,
   DIRTY_SCISSOR       = 1 << 7,
   DIRTY_UNIFORMS      = 1 << 8,  /* and the next, by index */
   DIRTY_FIXED         = 1 << 12, /* what stays where it is */
   DIRTY_TARGETS       = 1 << 13, /* bound still, but copied from or to */
   DIRTY_ALL           = (1 << 14) - 1
};

/* Occlusion queries in flight */
#define DEKO_QUERIES 512u
/* The native EFB the counts are scaled to */
#define DEKO_EFB_WIDTH  640u
#define DEKO_EFB_HEIGHT 528u
/* PerfQueryGroup and PerfQueryType */
#define PQG_ZCOMP_ZCOMPLOC       0
#define PQG_ZCOMP                1
#define PQG_EFB_COPY_CLOCKS      2
#define PQ_ZCOMP_INPUT_ZCOMPLOC  0
#define PQ_ZCOMP_OUTPUT_ZCOMPLOC 1
#define PQ_ZCOMP_INPUT           2
#define PQ_ZCOMP_OUTPUT          3
#define PQ_BLEND_INPUT           4
#define PQ_EFB_COPY_CLOCKS       5

#define DEKO_BBOX_VALUES 4u
#define DEKO_BBOX_SIZE   (DEKO_BBOX_VALUES * 4u)

/* A counter as the GPU reports it */
struct deko_report
{
   uint64_t value;
   uint64_t timestamp;
};

struct deko_query
{
   uint64_t list;   /* the command list that ends it */
   uint32_t group;
};

static struct
{
   struct deko_gfx_links       links;
   struct gfx_framebuffer    **framebuffer;  /* VideoCommon's slots */
   const struct gfx_pipeline **pipeline;
   uint32_t                    dirty;
   /* the render states bound, and the words of the ones to bind */
   struct deko_draw_state      state;
   struct deko_draw_state      wanted;
   uint32_t                    rasterization;
   uint32_t                    depth;
   uint32_t                    blending;
   DkPrimitive                 restart;  /* what primitive restart is set for */
   const struct gfx_shader    *vertex_shader;
   const struct gfx_shader    *pixel_shader;
   const struct gfx_vertex_format *vertex_format;
   struct deko_texture        *textures[DEKO_SAMPLERS];
   DkResHandle                 handles[DEKO_TEXTURES];
   struct gfx_sampler_state    samplers[DEKO_SAMPLERS];
   DkBufExtents                uniforms[DEKO_UNIFORM_COUNT];
   DkBufExtents                bbox;
   uint32_t                    vertex_stride;
   DkViewport                  viewport;
   DkScissor                   scissor;
   struct gfx_texture         *null_texture; /* black: image descriptor 0 */
   uint32_t                    texel_ids[DEKO_TEXEL_FORMATS];
   DkImage                     texel_images[DEKO_TEXEL_FORMATS];
} s_gfx;

/* Where the picture goes: an image per sync index of the frontend's, and
 * the texture the frontend reads under each */
static struct
{
   const struct retro_hw_render_interface_deko3d *iface;
   struct gfx_texture       *textures[DEKO_MAX_OUTPUTS];
   struct gfx_framebuffer   *framebuffers[DEKO_MAX_OUTPUTS];
   const struct deko_texture *held[DEKO_MAX_OUTPUTS];
   uint32_t                  width;
   uint32_t                  height;
   float                     scale;
   uint32_t                  index;
} s_out;

static struct
{
   struct deko_alloc         mem;
   struct deko_report       *reports;  /* two a query: its start and end */
   struct deko_query         queries[DEKO_QUERIES];
   uint32_t                  first;
   uint32_t                  next;
} s_pq;

static struct
{
   struct deko_alloc mem;
   int32_t          *values;
} s_bbox;

/* ---- the state */

bool deko_texture_is_bound(const struct deko_texture *tex)
{
   unsigned i;
   for (i = 0; i < DEKO_SAMPLERS; i++)
      if (s_gfx.textures[i] == tex)
         return true;
   return false;
}

void deko_texture_forget(const struct deko_texture *tex)
{
   unsigned i;
   for (i = 0; i < DEKO_SAMPLERS; i++)
   {
      if (s_gfx.textures[i] != tex)
         continue;
      s_gfx.textures[i] = NULL;
      s_gfx.handles[i]  = dkMakeTextureHandle(0, s_gfx.handles[i] >> 20);
      s_gfx.dirty      |= DIRTY_TEXTURES;
   }
}

void deko_texture_copied(const struct deko_texture *tex)
{
   const struct gfx_framebuffer *fb = *s_gfx.framebuffer;
   if (fb && (fb->color_attachment == &tex->base || fb->depth_attachment == &tex->base))
      s_gfx.dirty |= DIRTY_TARGETS;
}

void deko_object_forget(const void *object)
{
   /* vertex formats outlive the device */
   if (!s_gfx.pipeline)
      return;
   if ((const void*)*s_gfx.pipeline == object)
      *s_gfx.pipeline = NULL;
   if ((const void*)s_gfx.vertex_shader == object)
      s_gfx.vertex_shader = NULL;
   if ((const void*)s_gfx.pixel_shader == object)
      s_gfx.pixel_shader = NULL;
   if ((const void*)s_gfx.vertex_format == object)
      s_gfx.vertex_format = NULL;
}

uint32_t deko_texture_held(const struct deko_texture *tex)
{
   uint32_t held = 0;
   unsigned i;
   for (i = 0; i < DEKO_MAX_OUTPUTS; i++)
   {
      if (s_out.held[i] != tex)
         continue;
      s_out.held[i] = NULL;
      held         |= 1u << i;
   }
   return held;
}

static void deko_bind_framebuffer(const struct deko_framebuffer *fb)
{
   const DkImageView *color = &fb->color;
   dkCmdBufBindRenderTargets(deko.cmd, &color, fb->base.color_attachment ? 1 : 0,
         fb->base.depth_attachment ? &fb->depth : NULL);
   s_gfx.dirty &= ~DIRTY_FRAMEBUFFER;
}

/* The framebuffer's textures wait for what was done with them before */
static void deko_framebuffer_to_draw(const struct gfx_framebuffer *fb)
{
   if (fb->color_attachment)
      deko_texture_to_draw((struct deko_texture*)fb->color_attachment);
   if (fb->depth_attachment)
      deko_texture_to_draw((struct deko_texture*)fb->depth_attachment);
}

static void deko_texture_drawn(struct gfx_texture *texture)
{
   struct deko_texture *tex = (struct deko_texture*)texture;
   if (!tex)
      return;
   tex->drawn   = deko.barriers[DEKO_BARRIER_FRAGMENTS];
   tex->touched = deko.barriers[DEKO_BARRIER_IDLE];
   tex->list    = deko.current;
}

static void deko_framebuffer_drawn(const struct gfx_framebuffer *fb)
{
   deko_texture_drawn(fb->color_attachment);
   deko_texture_drawn(fb->depth_attachment);
}

/* What stays bound where it is from the first draw on */
static void deko_bind_fixed(void)
{
   const struct deko_ring *vertices = &deko.rings[DEKO_RING_VERTEX];
   DkMultisampleState samples;
   DkViewportSwizzle down;
   dkMultisampleStateDefaults(&samples);
   /* The device's origin is the upper left with clip space's y up: it is
    * turned over, the shaders' being down as Vulkan's */
   down.x = DkSwizzle_PositiveX;
   down.y = DkSwizzle_NegativeY;
   down.z = DkSwizzle_PositiveZ;
   down.w = DkSwizzle_PositiveW;
   dkCmdBufSetViewportSwizzles(deko.cmd, 0, &down, 1);
   dkCmdBufBindImageDescriptorSet(deko.cmd, deko.image_set, DEKO_IMAGE_DESCRIPTORS);
   dkCmdBufBindSamplerDescriptorSet(deko.cmd, deko.sampler_set, DEKO_SAMPLER_DESCRIPTORS);
   dkCmdBufBindMultisampleState(deko.cmd, &samples);
   dkCmdBufBindVtxBuffer(deko.cmd, 0, vertices->gpu, vertices->size);
   dkCmdBufBindIdxBuffer(deko.cmd, DkIdxFormat_Uint16, deko.rings[DEKO_RING_INDEX].gpu);
   dkCmdBufBindStorageBuffer(deko.cmd, DkStage_Vertex, DEKO_STORAGE_VERTICES, vertices->gpu,
         vertices->size);
   if (s_gfx.bbox.size)
      dkCmdBufBindStorageBuffer(deko.cmd, DkStage_Fragment, DEKO_STORAGE_BBOX, s_gfx.bbox.addr,
            s_gfx.bbox.size);
}

#ifndef DEKO_SWITCH2
/* deko3d (0.5.0 and before) gives the GPU the colour's destination factor
 * for the alpha as well (dkCmdBufBindBlendStates, gpu_3d_state.cpp). Where
 * they differ the register is written again: the 3D engine's
 * IndependentBlend[target].FuncAlphaDst. A deko3d that has it right is given
 * what it wrote already. */
static void deko_fix_alpha_factor(DkCmdBuf cmd, uint32_t target, const DkBlendState *blend)
{
   const uint32_t factor = (uint32_t)blend->dstAlphaBlendFactor;
   uint32_t words[2];
   if (blend->dstAlphaBlendFactor == blend->dstColorBlendFactor)
      return;
   words[0] = (1u << 29) | (1u << 16) | (0x780u + 8u * target + 6u);
   words[1] = (factor & 0x1fu) | ((factor & 0x20u) ? 0xc000u : 0u);
   dkCmdBufReplayCmds(cmd, words, 2);
}
#endif

/* The render states that are not the ones bound */
static void deko_bind_state(bool all)
{
   const struct deko_draw_state *w = &s_gfx.wanted;
   struct deko_draw_state *b       = &s_gfx.state;
   if (all || memcmp(&b->rasterizer, &w->rasterizer, sizeof(w->rasterizer)))
      dkCmdBufBindRasterizerState(deko.cmd, &w->rasterizer);
   if (all || memcmp(&b->color, &w->color, sizeof(w->color)))
      dkCmdBufBindColorState(deko.cmd, &w->color);
   if (all || b->write.masks != w->write.masks)
      dkCmdBufBindColorWriteState(deko.cmd, &w->write);
   if (all || memcmp(&b->blend, &w->blend, sizeof(w->blend)))
   {
      dkCmdBufBindBlendState(deko.cmd, 0, &w->blend);
#ifndef DEKO_SWITCH2
      deko_fix_alpha_factor(deko.cmd, 0, &w->blend);
#endif
   }
   if (all || memcmp(&b->depth, &w->depth, sizeof(w->depth)))
      dkCmdBufBindDepthStencilState(deko.cmd, &w->depth);
   /* strips alone are cut by an index of all ones */
   if (all || (b->primitive == DkPrimitive_TriangleStrip)
            != (w->primitive == DkPrimitive_TriangleStrip))
      dkCmdBufSetPrimitiveRestart(deko.cmd, w->primitive == DkPrimitive_TriangleStrip, 0xFFFF);
   *b = *w;
}

static bool deko_bind_shaders(void)
{
   /* their code goes to GPU memory once */
   struct deko_shader *vs = (struct deko_shader*)s_gfx.vertex_shader;
   struct deko_shader *ps = (struct deko_shader*)s_gfx.pixel_shader;
   const DkShader *shaders[2];
   if (!deko_shader_upload(vs) || !deko_shader_upload(ps))
      return false;
   shaders[0] = &vs->shader;
   shaders[1] = &ps->shader;
   dkCmdBufBindShaders(deko.cmd, DkStageFlag_GraphicsMask, shaders, 2);
   return true;
}

static void deko_bind_uniforms(uint32_t dirty)
{
   const DkBufExtents *u = s_gfx.uniforms;
   uint32_t i;
   for (i = 0; i < DEKO_UNIFORM_COUNT; i++)
   {
      if (!(dirty & (DIRTY_UNIFORMS << i)) || !u[i].size)
         continue;
      dkCmdBufBindUniformBuffers(deko.cmd, DkStage_Vertex, i, &u[i], 1);
      if (i != DEKO_UNIFORM_GEOMETRY)
         dkCmdBufBindUniformBuffers(deko.cmd, DkStage_Fragment, i, &u[i], 1);
   }
}

/* Binds what changed since the last draw; false with nothing to draw
 * into or with */
static bool deko_apply_state(void)
{
   const struct gfx_framebuffer *fb = *s_gfx.framebuffer;
   const uint32_t dirty             = s_gfx.dirty;
   if (!fb || !*s_gfx.pipeline)
      return false;
   if (!dirty)
      return true;
   if ((dirty & DIRTY_SHADERS) && !deko_bind_shaders())
      return false;
   if (dirty & DIRTY_FIXED)
      deko_bind_fixed();
   if (dirty & (DIRTY_FRAMEBUFFER | DIRTY_TARGETS))
      deko_framebuffer_to_draw(fb);
   if (dirty & DIRTY_FRAMEBUFFER)
      deko_bind_framebuffer((const struct deko_framebuffer*)fb);
   if (dirty & DIRTY_STATE)
      deko_bind_state((dirty & DIRTY_FIXED) != 0);
   if ((dirty & DIRTY_VERTEX_FORMAT) && s_gfx.vertex_format)
      dkCmdBufBindVtxAttribState(deko.cmd,
            ((const struct deko_vertex_format*)s_gfx.vertex_format)->attributes,
            DEKO_VERTEX_ATTRIBUTES);
   if (dirty & DIRTY_VERTEX_STRIDE)
   {
      DkVtxBufferState buffer;
      buffer.stride  = s_gfx.vertex_stride;
      buffer.divisor = 0;
      dkCmdBufBindVtxBufferState(deko.cmd, &buffer, 1);
   }
   if (dirty & DIRTY_TEXTURES)
      dkCmdBufBindTextures(deko.cmd, DkStage_Fragment, 0, s_gfx.handles, DEKO_TEXTURES);
   if (dirty & DIRTY_VIEWPORT)
      dkCmdBufSetViewports(deko.cmd, 0, &s_gfx.viewport, 1);
   if (dirty & DIRTY_SCISSOR)
      dkCmdBufSetScissors(deko.cmd, 0, &s_gfx.scissor, 1);
   deko_bind_uniforms(dirty);
   s_gfx.dirty = 0;
   return true;
}

static void deko_set_state_words(uint32_t rasterization, uint32_t depth, uint32_t blending)
{
   if (s_gfx.rasterization == rasterization && s_gfx.depth == depth
         && s_gfx.blending == blending)
      return;
   s_gfx.rasterization = rasterization;
   s_gfx.depth         = depth;
   s_gfx.blending      = blending;
   deko_translate_state(&s_gfx.wanted, rasterization, depth, blending);
   s_gfx.dirty |= DIRTY_STATE;
}

/* ---- the device's entries */

static void deko_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *pipeline)
{
   (void)self;
   if (*s_gfx.pipeline == pipeline)
      return;
   *s_gfx.pipeline = pipeline;
   if (!pipeline)
      return;
   if (s_gfx.vertex_shader != pipeline->config.vertex_shader
         || s_gfx.pixel_shader != pipeline->config.pixel_shader)
   {
      s_gfx.vertex_shader = pipeline->config.vertex_shader;
      s_gfx.pixel_shader  = pipeline->config.pixel_shader;
      s_gfx.dirty        |= DIRTY_SHADERS;
   }
   if (pipeline->config.vertex_format && s_gfx.vertex_format != pipeline->config.vertex_format)
   {
      s_gfx.vertex_format = pipeline->config.vertex_format;
      s_gfx.dirty        |= DIRTY_VERTEX_FORMAT;
   }
   deko_set_state_words(pipeline->config.rasterization, pipeline->config.depth,
         pipeline->config.blending);
}

static void deko_set_draw_state(struct gfx_device *self, uint32_t rasterization, uint32_t depth,
      uint32_t blending)
{
   (void)self;
   deko_set_state_words(rasterization, depth, blending);
}

/* A texture a draw may have sampled */
static void deko_texture_sampled(struct deko_texture *tex)
{
   if (!tex)
      return;
   tex->sampled = deko.barriers[DEKO_BARRIER_FRAGMENTS];
   tex->touched = deko.barriers[DEKO_BARRIER_IDLE];
   tex->list    = deko.current;
}

static void deko_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *texture)
{
   struct deko_texture *tex = (struct deko_texture*)texture;
   DkResHandle handle;
   (void)self;
   if (tex)
      deko_texture_to_sample(tex);
   if (s_gfx.textures[index] == tex)
      return;
   /* the one it takes the place of was sampled until now */
   deko_texture_sampled(s_gfx.textures[index]);
   deko_texture_sampled(tex);
   s_gfx.textures[index] = tex;
   handle = dkMakeTextureHandle(tex ? tex->id : 0, s_gfx.handles[index] >> 20);
   if (s_gfx.handles[index] == handle)
      return;
   s_gfx.handles[index] = handle;
   s_gfx.dirty         |= DIRTY_TEXTURES;
}

static void deko_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   struct gfx_sampler_state *slot = &s_gfx.samplers[index];
   DkResHandle handle;
   (void)self;
   if (slot->tm0 == state->tm0 && slot->tm1 == state->tm1)
      return;
   *slot  = *state;
   handle = dkMakeTextureHandle(s_gfx.handles[index], deko_sampler_id(state->tm0, state->tm1));
   if (s_gfx.handles[index] == handle)
      return;
   s_gfx.handles[index] = handle;
   s_gfx.dirty         |= DIRTY_TEXTURES;
}

static void deko_unbind_texture(struct gfx_device *self, const struct gfx_texture *texture)
{
   unsigned i;
   for (i = 0; i < DEKO_SAMPLERS; i++)
      if (s_gfx.textures[i] && &s_gfx.textures[i]->base == texture)
         deko_set_texture(self, i, NULL);
}

static void deko_set_viewport(struct gfx_device *self, float x, float y, float width,
      float height, float near_depth, float far_depth)
{
   DkViewport vp;
   (void)self;
   vp.x      = x;
   vp.y      = y;
   vp.width  = width;
   vp.height = height;
   vp.near   = near_depth;
   vp.far    = far_depth;
   if (!memcmp(&vp, &s_gfx.viewport, sizeof(vp)))
      return;
   s_gfx.viewport = vp;
   s_gfx.dirty   |= DIRTY_VIEWPORT;
}

/* A rectangle as a scissor: none of it left of or above the target */
static void deko_scissor(DkScissor *out, const struct gfx_rect *rc)
{
   const int left   = rc->left > 0 ? rc->left : 0;
   const int top    = rc->top > 0 ? rc->top : 0;
   out->x      = (uint32_t)left;
   out->y      = (uint32_t)top;
   out->width  = rc->right > left ? (uint32_t)(rc->right - left) : 0;
   out->height = rc->bottom > top ? (uint32_t)(rc->bottom - top) : 0;
}

static void deko_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rc)
{
   DkScissor scissor;
   (void)self;
   deko_scissor(&scissor, rc);
   if (!memcmp(&scissor, &s_gfx.scissor, sizeof(scissor)))
      return;
   s_gfx.scissor = scissor;
   s_gfx.dirty  |= DIRTY_SCISSOR;
}

static void deko_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   (void)self;
   if (*s_gfx.framebuffer == framebuffer)
      return;
   *s_gfx.framebuffer = framebuffer;
   s_gfx.dirty       |= DIRTY_FRAMEBUFFER;
}

/* Clears within a rectangle of the framebuffer in use, by colour mask */
static void deko_clear(const struct gfx_rect *rc, uint32_t mask, const float *color, bool depth,
      float depth_value)
{
   const struct gfx_framebuffer *fb = *s_gfx.framebuffer;
   DkScissor scissor;
   if (!fb)
      return;
   deko_framebuffer_to_draw(fb);
   if (s_gfx.dirty & DIRTY_FRAMEBUFFER)
      deko_bind_framebuffer((const struct deko_framebuffer*)fb);
   deko_scissor(&scissor, rc);
   dkCmdBufSetScissors(deko.cmd, 0, &scissor, 1);
   s_gfx.dirty |= DIRTY_SCISSOR;
   if (mask && fb->color_attachment)
      dkCmdBufClearColor(deko.cmd, 0, mask, color);
   if (depth && fb->depth_attachment)
      dkCmdBufClearDepthStencil(deko.cmd, true, depth_value, 0xFF, 0);
   deko_framebuffer_drawn(fb);
}

static void deko_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   struct gfx_rect all;
   deko_set_framebuffer(self, framebuffer);
   all.left   = 0;
   all.top    = 0;
   all.right  = (int)framebuffer->width;
   all.bottom = (int)framebuffer->height;
   deko_clear(&all, DkColorMask_RGBA, color, true, depth);
}

static void deko_clear_region(struct gfx_device *self, const struct gfx_rect *rc,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   const uint32_t mask = (color_enable ? DkColorMask_RGB : 0u)
      | (alpha_enable ? DkColorMask_A : 0u);
   float value[4];
   (void)self;
   value[0] = (float)((color >> 16) & 0xFF) / 255.0f;
   value[1] = (float)((color >> 8) & 0xFF) / 255.0f;
   value[2] = (float)(color & 0xFF) / 255.0f;
   value[3] = (float)((color >> 24) & 0xFF) / 255.0f;
   /* depth ranges are reversed: depth is kept as the console has it */
   deko_clear(rc, mask, value, z_enable, (float)(z & 0xFFFFFF) / 16777216.0f);
}

static void deko_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   if (!deko_apply_state())
      return;
   dkCmdBufDraw(deko.cmd, s_gfx.state.primitive, num_vertices, 1, base_vertex, 0);
   deko_framebuffer_drawn(*s_gfx.framebuffer);
}

static void deko_draw_indexed(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
      uint32_t base_vertex)
{
   (void)self;
   if (!deko_apply_state())
      return;
   dkCmdBufDrawIndexed(deko.cmd, s_gfx.state.primitive, num_indices, 1, base_index,
         (int32_t)base_vertex, 0);
   deko_framebuffer_drawn(*s_gfx.framebuffer);
}

/* ---- the picture */

static bool deko_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   /* the frontend is done with what it read from this index's image last
    * time it was handed over */
   s_out.iface->wait_sync_index(s_out.iface->handle);
   s_out.index = s_out.iface->get_sync_index(s_out.iface->handle);
   if (s_out.index >= DEKO_MAX_OUTPUTS || !s_out.framebuffers[s_out.index])
      return false;
   deko_set_and_clear_framebuffer(self, s_out.framebuffers[s_out.index], clear_color, 0.0f);
   return true;
}

/* The texture where it is, with the fence of the drawing in it, under the
 * present sync index */
static void deko_hand(const struct deko_texture *tex, uint32_t width, uint32_t height)
{
   struct retro_deko3d_image image;
   deko_submit(false);
   image.image        = &tex->image;
   image.x            = 0;
   image.y            = 0;
   image.width        = width;
   image.height       = height;
   image.image_width  = tex->base.config.width;
   image.image_height = tex->base.config.height;
   s_out.iface->set_image(s_out.iface->handle, &image, deko_last_fence());
   deko_held_release(s_out.index);
   s_out.held[s_out.index] = tex;
   s_gfx.links.video_refresh(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

static void deko_present_backbuffer(struct gfx_device *self)
{
   deko_set_framebuffer(self, NULL);
   deko_hand((const struct deko_texture*)s_out.textures[s_out.index], s_out.width, s_out.height);
}

static bool deko_present_texture(struct gfx_device *self, const struct gfx_texture *texture,
      uint32_t width, uint32_t height)
{
   (void)self;
   if (texture->config.format != GFX_TEXFMT_RGBA8 || texture->config.layers != 1)
      return false;
   s_out.iface->wait_sync_index(s_out.iface->handle);
   s_out.index = s_out.iface->get_sync_index(s_out.iface->handle);
   if (s_out.index >= DEKO_MAX_OUTPUTS)
      return false;
   deko_hand((const struct deko_texture*)texture, width, height);
   return true;
}

static bool deko_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   unsigned i;
   (void)self;
   for (i = 0; i < DEKO_MAX_OUTPUTS; i++)
      if (s_out.held[i] && &s_out.held[i]->base == texture)
         return true;
   return false;
}

static struct gfx_surface_info deko_get_surface_info(const struct gfx_device *self)
{
   struct gfx_surface_info info;
   (void)self;
   info.width  = s_out.width;
   info.height = s_out.height;
   info.scale  = s_out.scale;
   info.format = GFX_TEXFMT_RGBA8;
   return info;
}

static bool deko_is_headless(const struct gfx_device *self)
{
   (void)self;
   return false;
}

static void deko_flush(struct gfx_device *self)
{
   (void)self;
   deko_submit(false);
}

static void deko_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
   deko_submit(true);
}

bool deko_have_library(void)
{
#define DEKO_HAVE(name) && name
   return true DEKO_LIBRARY(DEKO_HAVE);
#undef DEKO_HAVE
}

bool deko_transfer_done(uint64_t fence)
{
   return deko_done(fence);
}

/* ---- the vertex manager's */

static void deko_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   struct deko_ring *vertices = &deko.rings[DEKO_RING_VERTEX];
   struct deko_ring *indices  = &deko.rings[DEKO_RING_INDEX];
   const uint32_t max_vertex  = s_gfx.links.max_vertex_bytes;
   uint8_t *cur;
   if (deko_list_full())
      deko_submit(false);
   deko_ring_room(vertices, max_vertex, vertex_stride);
   deko_ring_room(indices, s_gfx.links.max_indices * 2, 2);
   cur = vertices->cpu + vertices->offset;
   gfx_vertex_manager_set_buffer(self, vertices->cpu, cur, cur + max_vertex,
         (uint16_t*)(void*)(indices->cpu + indices->offset));
}

static void deko_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   struct deko_ring *vertices = &deko.rings[DEKO_RING_VERTEX];
   struct deko_ring *indices  = &deko.rings[DEKO_RING_INDEX];
   (void)self;
   *out_base_vertex = vertex_stride ? vertices->offset / vertex_stride : 0;
   *out_base_index  = indices->offset / 2;
   deko_ring_commit(vertices, num_vertices * vertex_stride);
   deko_ring_commit(indices, num_indices * 2);
   if (s_gfx.vertex_stride == vertex_stride)
      return;
   s_gfx.vertex_stride = vertex_stride;
   s_gfx.dirty        |= DIRTY_VERTEX_STRIDE;
}

static uint32_t deko_uniform_size(size_t size)
{
   return ((uint32_t)size + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1u);
}

/* size bytes copied into the uniform ring, at offset within what is
 * reserved, for the uniform buffer index */
static void deko_write_uniforms(uint32_t index, const void *data, size_t size, uint32_t offset)
{
   const struct deko_ring *u = &deko.rings[DEKO_RING_UNIFORM];
   memcpy(u->cpu + u->offset + offset, data, size);
   s_gfx.uniforms[index].addr = u->gpu + u->offset + offset;
   s_gfx.uniforms[index].size = deko_uniform_size(size);
   s_gfx.dirty               |= DIRTY_UNIFORMS << index;
}

static void deko_upload_uniforms(struct gfx_vertex_manager *self)
{
   static const uint32_t indices[3] = {
      DEKO_UNIFORM_VERTEX, DEKO_UNIFORM_GEOMETRY, DEKO_UNIFORM_PIXEL
   };
   const struct deko_stage_constants *stages[3];
   struct deko_ring *u = &deko.rings[DEKO_RING_UNIFORM];
   uint32_t offset     = 0;
   uint32_t size;
   unsigned i;
   (void)self;
   stages[0] = &s_gfx.links.vertex;
   stages[1] = &s_gfx.links.geometry;
   stages[2] = &s_gfx.links.pixel;
   if (!*stages[0]->dirty && !*stages[1]->dirty && !*stages[2]->dirty)
      return;
   /* room for all three first: making it can leave every one of them to
    * be uploaded */
   size = 0;
   for (i = 0; i < 3; i++)
      size += deko_uniform_size(stages[i]->size);
   if (!deko_ring_room(u, size, DK_UNIFORM_BUF_ALIGNMENT))
      return;
   for (i = 0; i < 3; i++)
   {
      if (!*stages[i]->dirty)
         continue;
      deko_write_uniforms(indices[i], stages[i]->data, stages[i]->size, offset);
      offset          += deko_uniform_size(stages[i]->size);
      *stages[i]->dirty = false;
   }
   deko_ring_commit(u, offset);
}

static void deko_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *data,
      uint32_t size)
{
   struct deko_ring *u = &deko.rings[DEKO_RING_UNIFORM];
   (void)self;
   gfx_vertex_manager_invalidate_constants();
   if (!deko_ring_room(u, deko_uniform_size(size), DK_UNIFORM_BUF_ALIGNMENT))
      return;
   deko_write_uniforms(DEKO_UNIFORM_PIXEL, data, size, 0);
   deko_ring_commit(u, deko_uniform_size(size));
}

/* A texel buffer over the ring, in a format, for the next draw */
static void deko_set_texel_buffer(uint32_t index, uint32_t format)
{
   const DkResHandle handle = dkMakeTextureHandle(s_gfx.texel_ids[format], 0);
   if (s_gfx.handles[DEKO_TEXEL_BUFFER + index] == handle)
      return;
   s_gfx.handles[DEKO_TEXEL_BUFFER + index] = handle;
   s_gfx.dirty                             |= DIRTY_TEXTURES;
}

static bool deko_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset)
{
   struct deko_ring *ring = &deko.rings[DEKO_RING_TEXEL];
   (void)self;
   if (!deko_ring_room(ring, size, DEKO_TEXEL_SIZE(format)))
      return false;
   memcpy(ring->cpu + ring->offset, data, size);
   *out_offset = ring->offset / DEKO_TEXEL_SIZE(format);
   deko_ring_commit(ring, size);
   deko_set_texel_buffer(0, format);
   return true;
}

static bool deko_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset, const void *palette,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   struct deko_ring *ring     = &deko.rings[DEKO_RING_TEXEL];
   /* the largest element: both begin at a whole one of theirs */
   const uint32_t align       = DEKO_TEXEL_SIZE(DEKO_TEXEL_FORMATS - 1);
   const uint32_t palette_off = (size + align - 1) & ~(align - 1);
   (void)self;
   if (!deko_ring_room(ring, palette_off + palette_size, align))
      return false;
   memcpy(ring->cpu + ring->offset, data, size);
   memcpy(ring->cpu + ring->offset + palette_off, palette, palette_size);
   *out_offset         = ring->offset / DEKO_TEXEL_SIZE(format);
   *out_palette_offset = (ring->offset + palette_off) / DEKO_TEXEL_SIZE(palette_format);
   deko_ring_commit(ring, palette_off + palette_size);
   deko_set_texel_buffer(0, format);
   deko_set_texel_buffer(1, palette_format);
   return true;
}

/* ---- the queries */

static uint32_t deko_query_count(const struct gfx_perf_query *self)
{
   return (uint32_t)retro_atomic_load_acquire_int((retro_atomic_int_t*)&self->query_count);
}

static bool deko_perf_query_initialize(struct gfx_perf_query *self)
{
   (void)self;
   memset(&s_pq, 0, sizeof(s_pq));
   if (!deko_alloc(&s_pq.mem, DEKO_POOL_WRITE, DEKO_QUERIES * 2 * sizeof(struct deko_report), 256))
      return false;
   s_pq.reports = (struct deko_report*)(void*)deko_alloc_cpu(&s_pq.mem);
   return true;
}

static void deko_query_report(uint32_t report)
{
   dkCmdBufReportCounter(deko.cmd, DkCounter_SamplesPassed,
         deko_alloc_gpu(&s_pq.mem) + report * sizeof(struct deko_report));
}

/* The results the GPU has written into the groups' sums, waiting for as
 * many as wait_for */
static void deko_collect_queries(struct gfx_perf_query *self, uint32_t wait_for)
{
   uint32_t pending = deko_query_count(self);
   uint32_t width, height;
   s_gfx.links.efb_size(&width, &height);
   for (; pending; pending--)
   {
      const struct deko_query *q     = &s_pq.queries[s_pq.first];
      const struct deko_report *r = &s_pq.reports[s_pq.first * 2];
      uint64_t samples;
      if (wait_for)
      {
         deko_wait(q->list);
         wait_for--;
      }
      else if (!deko_done(q->list))
         return;
      /* counted at the native picture's size */
      samples = (r[1].value - r[0].value) * DEKO_EFB_WIDTH / width * DEKO_EFB_HEIGHT / height;
      retro_atomic_fetch_add_int(&self->results[q->group], (int)(uint32_t)samples);
      retro_atomic_fetch_sub_int(&self->query_count, 1);
      s_pq.first = (s_pq.first + 1) % DEKO_QUERIES;
   }
}

static void deko_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   const uint32_t count = deko_query_count(self);
   if (group != PQG_ZCOMP_ZCOMPLOC && group != PQG_ZCOMP)
      return;
   /* half of them kept free, waiting only with none left */
   if (count > DEKO_QUERIES / 2)
      deko_collect_queries(self, count == DEKO_QUERIES ? DEKO_QUERIES / 2 : 0);
   s_pq.queries[s_pq.next].group = group;
   deko_query_report(s_pq.next * 2);
}

static void deko_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   if (group != PQG_ZCOMP_ZCOMPLOC && group != PQG_ZCOMP)
      return;
   deko_query_report(s_pq.next * 2 + 1);
   s_pq.queries[s_pq.next].list = deko.current;
   s_pq.next                    = (s_pq.next + 1) % DEKO_QUERIES;
   retro_atomic_fetch_add_int(&self->query_count, 1);
}

static void deko_reset_query(struct gfx_perf_query *self)
{
   uint32_t i;
   /* a report still to be written is of a query past */
   s_pq.first = s_pq.next;
   retro_atomic_store_release_int(&self->query_count, 0);
   for (i = 0; i < GFX_PERF_QUERY_GROUPS; i++)
      retro_atomic_store_release_int(&self->results[i], 0);
}

static uint32_t deko_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   uint32_t result = 0;
#define DEKO_RESULT(g) ((uint32_t)retro_atomic_load_acquire_int(&self->results[g]))
   if (type == PQ_ZCOMP_INPUT_ZCOMPLOC || type == PQ_ZCOMP_OUTPUT_ZCOMPLOC)
      result = DEKO_RESULT(PQG_ZCOMP_ZCOMPLOC);
   else if (type == PQ_ZCOMP_INPUT || type == PQ_ZCOMP_OUTPUT)
      result = DEKO_RESULT(PQG_ZCOMP);
   else if (type == PQ_BLEND_INPUT)
      result = DEKO_RESULT(PQG_ZCOMP) + DEKO_RESULT(PQG_ZCOMP_ZCOMPLOC);
   else if (type == PQ_EFB_COPY_CLOCKS)
      result = DEKO_RESULT(PQG_EFB_COPY_CLOCKS);
#undef DEKO_RESULT
   return result / 4;
}

static void deko_flush_results(struct gfx_perf_query *self)
{
   deko_collect_queries(self, deko_query_count(self));
}

static bool deko_is_flushed(const struct gfx_perf_query *self)
{
   return deko_query_count(self) == 0;
}

/* ---- the bounding box: four values the pixel shaders narrow and widen,
 * in memory the CPU reads and writes too */

static bool deko_bounding_box_initialize(struct gfx_bounding_box *self)
{
   (void)self;
   if (!deko_alloc(&s_bbox.mem, DEKO_POOL_WRITE, DEKO_BBOX_SIZE, 256))
      return false;
   s_bbox.values   = (int32_t*)(void*)deko_alloc_cpu(&s_bbox.mem);
   memset(s_bbox.values, 0, DEKO_BBOX_SIZE);
   s_gfx.bbox.addr = deko_alloc_gpu(&s_bbox.mem);
   s_gfx.bbox.size = DEKO_BBOX_SIZE;
   s_gfx.dirty    |= DIRTY_FIXED | DIRTY_STATE;
   return true;
}

static void deko_bounding_box_read(struct gfx_bounding_box *self, uint32_t index,
      uint32_t length, int32_t *values)
{
   (void)self;
   /* read where it is once all drawing is done */
   deko_submit(true);
   memcpy(values, s_bbox.values + index, sizeof(*values) * length);
}

static void deko_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   (void)self;
   /* after the draws before it and ahead of the ones that follow, the
    * values going in the command list */
   deko_barrier(DEKO_BARRIER_IDLE);
   dkCmdBufPushData(deko.cmd, s_gfx.bbox.addr + index * sizeof(*values), values,
         length * (uint32_t)sizeof(*values));
   deko_barrier(DEKO_BARRIER_FULL);
   dkCmdBufBarrier(deko.cmd, DkBarrier_None, DkInvalidateFlags_Shader);
}

/* ---- up and down */

static void deko_device_delete(struct gfx_device *self)
{
   unsigned i;
   /* the frontend lets go of the last picture first */
   s_out.iface->set_image(s_out.iface->handle, NULL, NULL);
   s_out.iface->wait_sync_index(s_out.iface->handle);
   for (i = 0; i < DEKO_MAX_OUTPUTS; i++)
   {
      if (s_out.framebuffers[i])
         g_gfx_ops->framebuffer_delete(s_out.framebuffers[i]);
      if (s_out.textures[i])
         g_gfx_ops->texture_delete(s_out.textures[i]);
   }
   if (s_gfx.null_texture)
      g_gfx_ops->texture_delete(s_gfx.null_texture);
   memset(&s_out, 0, sizeof(s_out));
   deko_context_destroy();
   deko_objects_shutdown();
   memset(&s_gfx, 0, sizeof(s_gfx));
   gfx_default_ops.device_delete(self);
}

static bool deko_create_outputs(struct gfx_device *self)
{
   const uint32_t mask = s_out.iface->get_sync_index_mask(s_out.iface->handle);
   struct gfx_texture_config config;
   unsigned i;
   memset(&config, 0, sizeof(config));
   config.width   = s_out.width;
   config.height  = s_out.height;
   config.levels  = 1;
   config.layers  = 1;
   config.samples = 1;
   config.format  = GFX_TEXFMT_RGBA8;
   config.flags   = GFX_TEXFLAG_RENDER_TARGET;
   config.type    = GFX_TEXTYPE_2D;
   for (i = 0; i < DEKO_MAX_OUTPUTS; i++)
   {
      if (!(mask & (1u << i)))
         continue;
      s_out.textures[i] = g_gfx_ops->create_texture(self, &config, NULL, 0);
      if (!s_out.textures[i])
         return false;
      s_out.framebuffers[i] = g_gfx_ops->create_framebuffer(self, s_out.textures[i], NULL);
      if (!s_out.framebuffers[i])
         return false;
   }
   return mask != 0;
}

/* The black texture of the slots with none, and the texel ring as the
 * texel buffers of each format */
static bool deko_create_images(struct gfx_device *self)
{
   /* by TexelBufferFormat */
   static const DkImageFormat formats[DEKO_TEXEL_FORMATS] = {
      DkImageFormat_R8_Uint, DkImageFormat_R16_Uint, DkImageFormat_RGBA8_Uint,
      DkImageFormat_RG32_Uint
   };
   static const uint8_t black[4] = {0, 0, 0, 0};
   const struct deko_ring *ring = &deko.rings[DEKO_RING_TEXEL];
   struct gfx_texture_config config;
   DkImageLayoutMaker maker;
   DkImageLayout layout;
   DkImageView view;
   unsigned i;
   /* the first descriptor given is 0 */
   memset(&config, 0, sizeof(config));
   config.width       = 1;
   config.height      = 1;
   config.levels      = 1;
   config.layers      = 1;
   config.samples     = 1;
   config.format      = GFX_TEXFMT_RGBA8;
   config.type        = GFX_TEXTYPE_2D_ARRAY;
   s_gfx.null_texture = g_gfx_ops->create_texture(self, &config, NULL, 0);
   if (!s_gfx.null_texture)
      return false;
   g_gfx_ops->texture_load(s_gfx.null_texture, 0, 1, 1, 1, black, sizeof(black), 0);

   dkImageLayoutMakerDefaults(&maker, deko.device);
   maker.type = DkImageType_Buffer;
   for (i = 0; i < DEKO_TEXEL_FORMATS; i++)
   {
      maker.format        = formats[i];
      maker.dimensions[0] = ring->size / DEKO_TEXEL_SIZE(i);
      dkImageLayoutInitialize(&layout, &maker);
      dkImageInitialize(&s_gfx.texel_images[i], &layout, ring->mem.block, ring->mem.offset);
      dkImageViewDefaults(&view, &s_gfx.texel_images[i]);
      s_gfx.texel_ids[i] = deko_image_id(&view);
      if (!s_gfx.texel_ids[i])
         return false;
   }
   return true;
}

static void deko_fill_ops(struct gfx_backend_ops *ops)
{
   ops->set_pipeline                = deko_set_pipeline;
   ops->set_draw_state              = deko_set_draw_state;
   ops->set_texture                 = deko_set_texture;
   ops->set_sampler_state           = deko_set_sampler_state;
   ops->unbind_texture              = deko_unbind_texture;
   ops->set_viewport                = deko_set_viewport;
   ops->set_scissor_rect            = deko_set_scissor_rect;
   ops->set_framebuffer             = deko_set_framebuffer;
   ops->set_and_discard_framebuffer = deko_set_framebuffer;
   ops->set_and_clear_framebuffer   = deko_set_and_clear_framebuffer;
   ops->clear_region                = deko_clear_region;
   ops->draw                        = deko_draw;
   ops->draw_indexed                = deko_draw_indexed;
   ops->bind_backbuffer             = deko_bind_backbuffer;
   ops->present_backbuffer          = deko_present_backbuffer;
   ops->present_texture             = deko_present_texture;
   ops->is_texture_held             = deko_is_texture_held;
   ops->get_surface_info            = deko_get_surface_info;
   ops->is_headless                 = deko_is_headless;
   ops->flush                       = deko_flush;
   ops->wait_for_gpu_idle           = deko_wait_for_gpu_idle;
   ops->reset_buffer                = deko_reset_buffer;
   ops->commit_buffer               = deko_commit_buffer;
   ops->upload_uniforms             = deko_upload_uniforms;
   ops->upload_utility_uniforms     = deko_upload_utility_uniforms;
   ops->upload_texel_buffer         = deko_upload_texel_buffer;
   ops->upload_texel_buffer_palette = deko_upload_texel_buffer_palette;
   ops->perf_query_initialize       = deko_perf_query_initialize;
   ops->enable_query                = deko_enable_query;
   ops->disable_query               = deko_disable_query;
   ops->reset_query                 = deko_reset_query;
   ops->get_query_result            = deko_get_query_result;
   ops->flush_results               = deko_flush_results;
   ops->is_flushed                  = deko_is_flushed;
   ops->bounding_box_initialize     = deko_bounding_box_initialize;
   ops->bounding_box_read           = deko_bounding_box_read;
   ops->bounding_box_write          = deko_bounding_box_write;
   ops->device_delete               = deko_device_delete;
}

bool deko_gfx_create(struct gfx_device *self, const struct retro_hw_render_interface_deko3d *iface,
      uint32_t width, uint32_t height, float scale, const struct deko_gfx_links *links)
{
   static struct gfx_backend_ops ops;
   unsigned i;
   memset(&s_gfx, 0, sizeof(s_gfx));
   memset(&s_out, 0, sizeof(s_out));
   s_gfx.links         = *links;
   s_gfx.framebuffer   = gfx_device_framebuffer(self);
   s_gfx.pipeline      = gfx_device_pipeline(self);
   s_gfx.rasterization = ~0u;
   s_gfx.dirty         = DIRTY_ALL;
   s_out.iface         = iface;
   s_out.width         = width;
   s_out.height        = height;
   s_out.scale         = scale;

   deko_objects_init(links->shader_cache);
   ops = gfx_default_ops;
   deko_objects_fill_ops(&ops);
   deko_fill_ops(&ops);
   g_gfx_ops            = &ops;
   g_video_backend_kind = VIDEO_BACKEND_DEKO3D;

   if (!deko_context_create(iface->device) || !deko_create_images(self)
         || !deko_create_outputs(self))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Could not make the deko3d context");
      return false;
   }
   for (i = 0; i < DEKO_SAMPLERS; i++)
   {
      s_gfx.samplers[i] = links->point_sampler;
      s_gfx.handles[i]  = dkMakeTextureHandle(0, deko_sampler_id(links->point_sampler.tm0,
               links->point_sampler.tm1));
   }
   return true;
}
