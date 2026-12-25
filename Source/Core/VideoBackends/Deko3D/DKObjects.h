/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's textures, framebuffers, staging textures, shaders,
 * pipelines and vertex formats: the backend interface's objects
 * (VideoCommon/GfxBackend.h), each laid out with the interface's own
 * struct first. */

#ifndef VIDEOBACKENDS_DEKO3D_DKOBJECTS_H
#define VIDEOBACKENDS_DEKO3D_DKOBJECTS_H

#include <stddef.h>
#include <stdint.h>

#include <libretro_deko3d.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "VideoBackends/Deko3D/DKContext.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* What was last done to a texture, each stamped with the count of the
 * barriers that would end it (deko.barriers): one with the present count
 * still has to be waited for */
struct deko_texture
{
   struct gfx_texture base;
   DkImage            image;
   struct deko_alloc  mem;
   uint32_t           id;          /* its descriptor */
   uint32_t           drawn;       /* DEKO_BARRIER_FRAGMENTS, drawn into */
   uint32_t           sampled;     /* DEKO_BARRIER_FRAGMENTS, sampled */
   uint32_t           touched;     /* DEKO_BARRIER_IDLE, either */
   uint32_t           copied_to;   /* DEKO_BARRIER_FULL */
   uint32_t           copied_from; /* DEKO_BARRIER_FULL */
   uint64_t           list;        /* the last command list it was used in */
};

struct deko_framebuffer
{
   struct gfx_framebuffer base;
   DkImageView            color;
   DkImageView            depth;
};

struct deko_staging_texture
{
   struct gfx_staging_texture base;
   struct deko_alloc          mem;
   /* rows copied into since the CPU's cache last let go of them */
   uint32_t                   first_row;
   uint32_t                   end_row;
};

struct deko_shader
{
   struct gfx_shader  base;
   /* its own and its pipelines', which outlive it: made on any thread */
   retro_atomic_int_t refs;
   uint8_t           *module;      /* the DKSH; NULL when done with */
   size_t             size;
   DkShader           shader;      /* once its code is in GPU memory */
   struct deko_alloc  code;
};

/* The render states as deko3d takes them */
struct deko_draw_state
{
   DkRasterizerState   rasterizer;
   DkColorState        color;
   DkColorWriteState   write;
   DkBlendState        blend;
   DkDepthStencilState depth;
   DkPrimitive         primitive;
};

#define DEKO_VERTEX_ATTRIBUTES 16

struct deko_vertex_format
{
   struct gfx_vertex_format base;
   DkVtxAttribState         attributes[DEKO_VERTEX_ATTRIBUTES];
};

/* What the device (DKGfx.c) knows of a texture: whether it is bound, or
 * drawn into, and to forget it as it goes; and the sync indices the
 * frontend reads it under */
bool deko_texture_is_bound(const struct deko_texture *tex);
void deko_texture_forget(const struct deko_texture *tex);
uint32_t deko_texture_held(const struct deko_texture *tex);
/* A texture was copied from or to, drawn into maybe where it is bound */
void deko_texture_copied(const struct deko_texture *tex);
/* A shader, pipeline or vertex format goes */
void deko_object_forget(const void *object);

/* The barriers a texture needs before it is sampled or drawn into */
void deko_texture_to_sample(struct deko_texture *tex);
void deko_texture_to_draw(struct deko_texture *tex);

/* The words of the render states (VideoCommon/RenderState.h), translated */
void deko_translate_state(struct deko_draw_state *out, uint32_t rasterization, uint32_t depth,
      uint32_t blending);

/* The shader's code in GPU memory; false when there is no room for it */
bool deko_shader_upload(struct deko_shader *shader);

/* The pools the objects come from, made at boot, so that play allocates
 * nothing. shader_cache: whether shaders keep their module for the disk
 * cache once their code is in GPU memory. */
void deko_objects_init(const bool *shader_cache);
void deko_objects_shutdown(void);

/* The entries of the interface that make and are these objects */
void deko_objects_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
