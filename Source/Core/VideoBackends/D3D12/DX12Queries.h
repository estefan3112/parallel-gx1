/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's occlusion queries and bounding box: VideoCommon
 * makes one of each (PerfQueryBase, BoundingBox), and the backend's own
 * part of them is here, one of each too. */

#ifndef VIDEOBACKENDS_D3D12_DX12QUERIES_H
#define VIDEOBACKENDS_D3D12_DX12QUERIES_H

#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* What the backend's Gfx gives these */
/* Applies the draw state, so no query is left open over an execution */
bool dx12_apply_state(void);
void dx12_set_pixel_shader_uav(D3D12_CPU_DESCRIPTOR_HANDLE handle);
/* The EFB's size and samples, to scale counts to the native picture */
void dx12_efb_size(uint32_t *width, uint32_t *height, uint32_t *samples);

/* The backend interface's own (struct gfx_backend_ops) */
bool dx12_perf_query_initialize(struct gfx_perf_query *self);
void dx12_enable_query(struct gfx_perf_query *self, uint32_t group);
void dx12_disable_query(struct gfx_perf_query *self, uint32_t group);
void dx12_reset_query(struct gfx_perf_query *self);
uint32_t dx12_get_query_result(struct gfx_perf_query *self, uint32_t type);
void dx12_flush_results(struct gfx_perf_query *self);
bool dx12_is_flushed(const struct gfx_perf_query *self);
bool dx12_bounding_box_initialize(struct gfx_bounding_box *self);
void dx12_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values);
void dx12_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length);

/* Resolves the queries still unresolved, ahead of a command list run */
void dx12_resolve_pending_queries(void);

/* Releases what the queries and the bounding box hold, as VideoCommon's
 * objects go */
void dx12_perf_query_release(void);
void dx12_bounding_box_release(void);

RETRO_END_DECLS

#endif
