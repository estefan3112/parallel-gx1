/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's device and vertex manager: the state it
 * binds and draws with, and the stream buffers vertices, indices,
 * constants and texels go into. VideoCommon makes the objects
 * (struct gfx_device, struct gfx_vertex_manager); the backend's part of them is here,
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

/* What the context gives the device */
void dx12_context_execute(bool wait);
void dx12_reset_sampler_allocators(void);
void dx12_recreate_gx_root_signature(void);

/* The device's part of self, drawing into output (a libretro_output_t, NULL
 * headless) at backbuffer_scale; it is the one in use after this */
void dx12_gfx_init(struct gfx_device *self, void *output, float backbuffer_scale,
      const struct gfx_links *links);
/* The entries of the interface the device and vertex manager are */
void dx12_gfx_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
