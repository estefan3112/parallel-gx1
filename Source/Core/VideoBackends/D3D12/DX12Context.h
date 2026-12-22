/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's context, on the device and queue the
 * frontend hands over: the command lists recorded in turn and the fence
 * they are waited on by, the descriptor heaps, the root signatures and
 * the texture upload buffer. One at a time. What the other units take
 * from it (dx12_device, dx12_heap, dx12_root_signature, ...) is declared
 * with them. */

#ifndef VIDEOBACKENDS_D3D12_DX12CONTEXT_H
#define VIDEOBACKENDS_D3D12_DX12CONTEXT_H

#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/HRWrap.h"

RETRO_BEGIN_DECLS

/* What the draw root signature is shaped by, where VideoConfig keeps it */
struct dx12_context_config
{
   const bool *bbox;
   const bool *pixel_lighting;
   const bool *prefer_vs_line_point_expand;
   const bool *supports_vs_line_point_expand;
   const bool *supports_geometry_shaders;
};

/* The context on device and queue, each kept a reference to; its fence
 * and command lists made, the rest left to dx12_context_create_resources */
bool dx12_context_create(ID3D12Device *device, ID3D12CommandQueue *queue,
      const struct dx12_context_config *config);
/* The descriptor heaps, root signatures, upload buffer and (again) the
 * command lists */
bool dx12_context_create_resources(void);
/* NULL is let be */
void dx12_context_destroy(void);
bool dx12_context_exists(void);

/* The multisample counts (AAModeBit) the device renders target in */
uint64_t dx12_context_aa_modes(DXGI_FORMAT target);
/* Whether format is sampled as a 2D or cube texture */
bool dx12_supports_texture_format(DXGI_FORMAT format);
/* 60, stages compiled to DXIL, where the device runs it; else 50 */
unsigned dx12_shader_model(void);
D3D12_CPU_DESCRIPTOR_HANDLE dx12_null_srv(void);

/* The fence the queue signals each command list's value on
 * (dx12_fence.current) */
ID3D12Fence *dx12_fence_object(void);
/* Whether the queue passed value; never waits */
bool dx12_fence_value_done(uint64_t value);

/* Called with the current command list open before it runs: what the
 * frontend reads at any time, from another thread, is put back in the
 * state it reads it in, so every run leaves it so */
void dx12_context_set_before_execute(void (*callback)(void *opaque), void *opaque);

/* common_hr_text, with the device's removal reason after a device
 * removed error */
common_hresult_text_t dx12_hr_text(HRESULT hr);

RETRO_END_DECLS

#endif
