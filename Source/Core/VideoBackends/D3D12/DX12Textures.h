/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's textures, framebuffers and staging textures:
 * the backend interface's objects (VideoCommon/GfxBackend.h), each laid
 * out with the interface's own struct first. */

#ifndef VIDEOBACKENDS_D3D12_DX12TEXTURES_H
#define VIDEOBACKENDS_D3D12_DX12TEXTURES_H

#include <stddef.h>
#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* The command list being recorded, kept by the context */
extern ID3D12GraphicsCommandList *dx12_cmdlist;
/* Its shader-visible descriptor and sampler heaps, as it binds them,
 * and the samplers made, all kept by the context too */
extern struct dx12_descriptor_allocator *dx12_descriptors;
extern struct dx12_sampler_allocator *dx12_sampler_groups;
extern ID3D12DescriptorHeap *dx12_gpu_heaps[2];
extern struct dx12_sampler_heap *dx12_sampler_cache;

/* What the context and the backend's Gfx give these */
enum dx12_heap_kind
{
   DX12_HEAP_SRV = 0,
   DX12_HEAP_RTV,
   DX12_HEAP_DSV
};

struct dx12_descriptor_heap *dx12_heap(enum dx12_heap_kind kind);
struct dx12_stream_buffer *dx12_upload_buffer(void);
/* Released once the queue is past the command list being recorded */
void dx12_defer_resource(ID3D12Resource *resource);
void dx12_defer_descriptor(struct dx12_descriptor_heap *heap, uint32_t index);
/* Runs the command list being recorded, waiting for it when wait */
void dx12_execute(bool wait);

struct dx12_texture
{
   struct gfx_texture            base;
   ID3D12Resource               *resource;
   struct dx12_descriptor_handle srv;
   struct dx12_descriptor_handle uav;
   /* the state it is left in by the command list being recorded */
   D3D12_RESOURCE_STATES         state;
};

struct dx12_framebuffer
{
   struct gfx_framebuffer        base;
   struct dx12_descriptor_handle rtv;
   /* an integer view for logic ops, where its format is not rtv's */
   struct dx12_descriptor_handle int_rtv;
   struct dx12_descriptor_handle dsv;
   /* the motion vector target's, where it has one (base.mv_attachment) */
   struct dx12_descriptor_handle mv_rtv;
};

struct dx12_staging_texture
{
   struct gfx_staging_texture base;
   ID3D12Resource            *resource;
   uint32_t                   buffer_size;
};

/* A barrier taking a texture to state, if it is not in it */
static INLINE void dx12_texture_transition(struct dx12_texture *tex, D3D12_RESOURCE_STATES state)
{
   D3D12_RESOURCE_BARRIER barrier;
   if (tex->state == state)
      return;
   barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
   barrier.Transition.pResource   = tex->resource;
   barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   barrier.Transition.StateBefore = tex->state;
   barrier.Transition.StateAfter  = state;
   /* the header is the C++ backend's too, where COM objects are classes */
#ifdef __cplusplus
   dx12_cmdlist->ResourceBarrier(1, &barrier);
#else
   dx12_cmdlist->lpVtbl->ResourceBarrier(dx12_cmdlist, 1, &barrier);
#endif
   tex->state = state;
}

/* The render target views to bind: the integer one where it has its own */
static INLINE const D3D12_CPU_DESCRIPTOR_HANDLE *dx12_framebuffer_rtvs(
      const struct dx12_framebuffer *fb, bool integer)
{
   if (!fb->base.color_attachment)
      return NULL;
   return integer && fb->int_rtv.cpu_handle.ptr ? &fb->int_rtv.cpu_handle : &fb->rtv.cpu_handle;
}

/* The render targets in the render target state */
void dx12_framebuffer_transition(const struct dx12_framebuffer *fb);
/* Discards what the attachments held */
void dx12_framebuffer_discard(const struct dx12_framebuffer *fb);
/* Clears the colour target, all of it where rect is NULL */
void dx12_framebuffer_clear_color(const struct dx12_framebuffer *fb, const float color[4],
      const D3D12_RECT *rect);
void dx12_framebuffer_clear_depth(const struct dx12_framebuffer *fb, float depth,
      const D3D12_RECT *rect);
/* Clears the motion vector target to none, where there is one */
void dx12_framebuffer_clear_motion(const struct dx12_framebuffer *fb, const D3D12_RECT *rect);

/* The backend interface's own (struct gfx_backend_ops) */
struct gfx_texture *dx12_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len);
void dx12_texture_delete(struct gfx_texture *texture);
void dx12_texture_copy_rectangle(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level);
void dx12_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level);
void dx12_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer);
uint8_t *dx12_texture_lend_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, size_t size, uint32_t layer);
void dx12_texture_commit_load(struct gfx_texture *texture);
void dx12_texture_finished_rendering(struct gfx_texture *texture);
struct gfx_framebuffer *dx12_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment);
struct gfx_framebuffer *dx12_create_framebuffer_mv(struct gfx_device *self,
      struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment,
      struct gfx_texture *mv_attachment);
void dx12_framebuffer_delete(struct gfx_framebuffer *framebuffer);
struct gfx_staging_texture *dx12_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config);
void dx12_staging_delete(struct gfx_staging_texture *staging);
void dx12_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect);
void dx12_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level);
bool dx12_staging_map(struct gfx_staging_texture *staging);
void dx12_staging_unmap(struct gfx_staging_texture *staging);
void dx12_staging_flush(struct gfx_staging_texture *staging);

RETRO_END_DECLS

#endif
