/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's device and vertex manager, its queries and its
 * bounding box: the state it binds and draws with, and the rings
 * vertices, indices, constants and texels are lent out of. VideoCommon
 * makes the objects; the backend's part of them is here, one of each. */

#ifndef VIDEOBACKENDS_DEKO3D_DKGFX_H
#define VIDEOBACKENDS_DEKO3D_DKGFX_H

#include <stddef.h>
#include <stdint.h>

#include <libretro_deko3d.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* A stage's constants, where VideoCommon keeps them, and whether they
 * changed since they were last uploaded */
struct deko_stage_constants
{
   const void *data;
   bool       *dirty;
   size_t      size;
};

/* What the device reads where VideoCommon keeps it */
struct deko_gfx_links
{
   struct deko_stage_constants pixel;
   struct deko_stage_constants vertex;
   struct deko_stage_constants geometry;
   struct gfx_sampler_state    point_sampler;
   uint32_t                    max_vertex_bytes;
   uint32_t                    max_indices;
   /* the EFB drawn into, which the queries' counts are scaled from */
   void                      (*efb_size)(uint32_t *width, uint32_t *height);
   retro_video_refresh_t       video_refresh;
   const bool                 *shader_cache;
};

/* Brings the backend up on the frontend's device, drawing pictures of
 * width by height at scale, and puts it in use (g_gfx_ops). It goes with
 * the device object (device_delete). */
bool deko_gfx_create(struct gfx_device *self, const struct retro_hw_render_interface_deko3d *iface,
      uint32_t width, uint32_t height, float scale, const struct deko_gfx_links *links);

/* Whether the frontend has deko3d for the backend to draw with: before a
 * context of it is asked for */
bool deko_have_library(void);

/* Whether the GPU is done with a staging texture's transfer_fence */
bool deko_transfer_done(uint64_t fence);

RETRO_END_DECLS

#endif
