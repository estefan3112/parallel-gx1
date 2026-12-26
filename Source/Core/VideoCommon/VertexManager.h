/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VERTEX_MANAGER_H
#define VIDEOCOMMON_VERTEX_MANAGER_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/HookableEvent.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/GXPipelineTypes.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderCache.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* Gathers the vertices of the game's primitives in the backend's buffers for as long as nothing
 * that they are drawn with changes, and then draws them as one batch. Utility drawing takes its
 * vertices, constants and texels to the GPU through the same buffers. The video thread's. */

/* The most a batch is: the next power of two up from what a command has at the most, 65535
 * vertices of a position, three normals, two colors, eight texture coordinates and the matrix
 * index; and of the indices when a triangle fan becomes a list, almost three for each */
#define VERTEX_MANAGER_MAX_VERTEX_BYTES (1u << 24)
#define VERTEX_MANAGER_MAX_INDICES (1u << 18)

/* Draws a CPU access to the EFB followed in a frame, and command buffers kicked in the next: past
 * the end a frame stops recording */
#define VERTEX_MANAGER_MAX_CPU_ACCESSES 4096
#define VERTEX_MANAGER_MAX_KICKS 4096

/* The depth of a triangle as a plane over the screen */
struct zslope
{
   float dfdx;
   float dfdy;
   float f0;
   bool  dirty;
};

/* What was drawn since they were last taken, for the heuristic of 16:9 anamorphic widescreen */
struct projection_counts
{
   size_t normal_vertices;
   size_t anamorphic_vertices;
};

struct flush_statistics
{
   struct projection_counts perspective;
   struct projection_counts orthographic;
};

struct gfx_vertex_manager
{
   /* it is there, from vertex_manager_init to vertex_manager_free */
   bool created;

   /* nothing is gathered */
   bool is_flushed;
   /* what is gathered is not to be drawn: it is in the CPU's buffers */
   bool cull_all;

   /* what changed since the last draw */
   bool pipeline_config_changed;
   bool rasterization_state_changed;
   bool depth_state_changed;
   bool blending_state_changed;

   /* an upload with no room in the texel buffer waits for the GPU to make some, or fails */
   bool texel_upload_waits;

   PrimitiveType primitive_type;

   /* the buffer the batch goes to */
   u8 *cur;
   u8 *base;
   u8 *end;
   struct index_generator indices;

   /* The CPU's own, for primitives that are not drawn: pages the system hands over zeroed, so
    * only what culled batches write is ever touched */
   u8  *cpu_vertices;
   u16 *cpu_indices;

   const struct gfx_pipeline *pipeline;
   /* the state of the draws with it, set per draw where the backend sets some of a GX pipeline's
    * state (BackendInfo::uDrawState*Bits) */
   struct gx_draw_state draw_state;

   struct zslope           zslope;
   struct flush_statistics statistics;

   /* keys, compared by their bytes: padding and all */
   struct gx_pipeline_uid      pipeline_uid;
   struct gx_uber_pipeline_uid uber_pipeline_uid;

   u64 ticks_elapsed;

   /* The draws of the frame, and after which of them the CPU read the EFB: the next frame kicks a
    * command buffer before those, for the CPU to wait less. Both lists rise, so a cursor finds
    * the next kick. */
   u32  draw_counter;
   u32  last_efb_copy_draw_counter;
   bool unflushed_efb_copy;
   u32  num_cpu_accesses;
   u32  num_kicks;
   u32  next_kick;
   u32  cpu_accesses[VERTEX_MANAGER_MAX_CPU_ACCESSES];
   u32  kicks[VERTEX_MANAGER_MAX_KICKS];

   event_hook_t frame_end_hook;
   event_hook_t after_present_hook;
};

/* The one there is */
extern struct gfx_vertex_manager g_vertex_manager;

/* With the backend in use; false where it fails. Freed whether or not it did. */
bool vertex_manager_init(void);
void vertex_manager_free(void);
void vertex_manager_do_state(struct pointer_wrap *p);
/* The settings changed */
void vertex_manager_on_config_change(void);

/* Draws what is gathered, where there is something */
void vertex_manager_draw_batch(void);
static INLINE void vertex_manager_flush(void)
{
   if (!g_vertex_manager.is_flushed)
      vertex_manager_draw_batch();
}

/* Whether what is gathered so far is to be drawn */
static INLINE bool vertex_manager_has_sendable_vertices(void)
{
   return !g_vertex_manager.is_flushed && !g_vertex_manager.cull_all;
}

/* Room for count vertices of stride bytes more, of a GX primitive (IndexGenerator.h); with cull_all
 * they are not to be drawn */
static INLINE u8 *vertex_manager_prepare_for_vertices(
      u32 primitive, u32 count, u32 stride, bool cull_all)
{
   return g_gfx_ops
         ->prepare_for_additional_data(&g_vertex_manager, primitive, count, stride, cull_all)
         .buffer;
}
/* Room for those after all, which are to be drawn: some follow before the next flush */
u8 *vertex_manager_disable_cull_all(u32 stride);
/* Those written there are part of the batch */
static INLINE void vertex_manager_add_vertices(u32 primitive, u32 count, u32 stride)
{
   index_generator_add(&g_vertex_manager.indices, primitive, count);
   g_vertex_manager.cur += count * stride;
}

/* Registers changed that the pipeline is made from */
static INLINE void vertex_manager_rasterization_changed(void)
{
   g_vertex_manager.rasterization_state_changed = true;
}

static INLINE void vertex_manager_depth_changed(void)
{
   g_vertex_manager.depth_state_changed = true;
}

static INLINE void vertex_manager_blending_changed(void)
{
   g_vertex_manager.blending_state_changed = true;
}

/* The pipelines are not those there were */
static INLINE void vertex_manager_invalidate_pipeline(void)
{
   g_vertex_manager.pipeline                = NULL;
   g_vertex_manager.pipeline_config_changed = true;
}

/* What was drawn since the last time */
void vertex_manager_take_statistics(struct flush_statistics *statistics);

/* The CPU is about to wait for what was drawn */
void vertex_manager_on_cpu_efb_access(void);
/* A copy of the EFB is on its way to RAM */
void vertex_manager_on_efb_copy_to_ram(void);

/* Utility drawing's constants, and its vertices, with indices or NULL */
static INLINE void vertex_manager_upload_utility_uniforms(const void *uniforms, u32 size)
{
   g_gfx_ops->upload_utility_uniforms(&g_vertex_manager, uniforms, size);
}
void vertex_manager_upload_utility_vertices(const void *vertices, u32 stride, u32 num_vertices,
      const u16 *indices, u32 num_indices, u32 *out_base_vertex, u32 *out_base_index);

/* Data for shaders to read, in elements of a TexelBufferFormat, where it starts in *out_offset;
 * with a palette behind it. False where there is no room. */
static INLINE bool vertex_manager_upload_texel_buffer(
      const void *data, u32 size, u32 format, u32 *out_offset)
{
   return g_gfx_ops->upload_texel_buffer(&g_vertex_manager, data, size, format, out_offset);
}

static INLINE bool vertex_manager_upload_texel_buffer_palette(const void *data, u32 size,
      u32 format, u32 *out_offset, const void *palette, u32 palette_size, u32 palette_format,
      u32 *out_palette_offset)
{
   return g_gfx_ops->upload_texel_buffer_palette(&g_vertex_manager, data, size, format, out_offset,
         palette, palette_size, palette_format, out_palette_offset);
}

/* Whether an upload waits for the GPU to make room, or fails: off for a texture to decode, which
 * the CPU decodes instead */
static INLINE void vertex_manager_set_texel_upload_waits(bool waits)
{
   g_vertex_manager.texel_upload_waits = waits;
}

/* What a backend that does not do it itself gets (GfxBackend.h) */
void vertex_manager_default_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex);
void vertex_manager_default_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride);
struct gfx_data_reader vertex_manager_default_prepare_for_additional_data(
      struct gfx_vertex_manager *self, uint32_t primitive, uint32_t count, uint32_t stride,
      bool cullall);
void vertex_manager_default_delete(struct gfx_vertex_manager *self);
bool vertex_manager_default_initialize(struct gfx_vertex_manager *self);

RETRO_END_DECLS

#endif
