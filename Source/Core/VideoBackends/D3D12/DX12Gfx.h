/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's device and vertex manager: the state it
 * binds and draws with, and the stream buffers vertices, indices,
 * constants and texels go into. VideoCommon makes the objects
 * (AbstractGfx, VertexManagerBase); the backend's part of them is here,
 * one of each. */

#ifndef VIDEOBACKENDS_D3D12_DX12GFX_H
#define VIDEOBACKENDS_D3D12_DX12GFX_H

#include <stddef.h>
#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* A stage's constants, where VideoCommon keeps them, and whether they
 * changed since they were last uploaded */
struct dx12_stage_constants
{
   const void *data;
   bool       *dirty;
   size_t      size;
};

/* What the device reads where VideoCommon keeps it: the options and
 * backend facts it binds by, each stage's constants, and the vertex
 * manager's buffer limits */
struct dx12_gfx_links
{
   const bool                 *pixel_lighting;
   const bool                 *bbox;
   const bool                 *prefer_vs_line_point_expand;
   const bool                 *supports_vs_line_point_expand;
   const bool                 *supports_geometry_shaders;
   const bool                 *supports_dynamic_vertex_loader;
   struct dx12_stage_constants pixel;
   struct dx12_stage_constants vertex;
   struct dx12_stage_constants geometry;
   struct gfx_sampler_state    point_sampler;
   D3D12_CPU_DESCRIPTOR_HANDLE null_srv;
   uint32_t                    max_vertex_bytes;
   uint32_t                    max_indices;
};

/* What the context and the frame output give the device */
void dx12_context_execute(bool wait);
void dx12_reset_sampler_allocators(void);
void dx12_recreate_gx_root_signature(void);
struct gfx_framebuffer *dx12_output_acquire(void *output);
void dx12_output_present(void *output);
bool dx12_output_present_texture(void *output, const struct gfx_texture *texture,
      uint32_t width, uint32_t height);
bool dx12_output_is_texture_held(void *output, const struct gfx_texture *texture);
void dx12_output_size(void *output, uint32_t *width, uint32_t *height);
void dx12_output_delete(void *output);

/* The device's part of self, drawing into output (a FrameOutput, NULL
 * headless) at backbuffer_scale; it is the one in use after this */
void dx12_gfx_init(struct gfx_device *self, void *output, float backbuffer_scale,
      const struct dx12_gfx_links *links);
/* Releases the output, as VideoCommon's object goes */
void dx12_gfx_release(void);
/* Releases the vertex manager's buffers and descriptors */
void dx12_vertex_manager_release(void);
/* The entries of the interface the device and vertex manager are */
void dx12_gfx_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
