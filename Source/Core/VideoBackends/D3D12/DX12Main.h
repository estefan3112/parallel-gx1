/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_D3D12_DX12MAIN_H
#define VIDEOBACKENDS_D3D12_DX12MAIN_H

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct gfx_device;

/* The backend brought up on the frontend's device (DolphinLibretro/OutputD3D12.c) */

/* What it can do, into g_backend_info: again once the context has the device */
void dx12_fill_backend_info(void);
/* The context on the frontend's device and queue, its draw root signature shaped by the active
 * config (DX12Context.h) */
bool dx12_create_frontend_context(ID3D12Device *device, ID3D12CommandQueue *queue);
/* Makes gfx (VideoCommon's) this backend's, drawing into output, a frame output, and this backend
 * the one VideoCommon calls */
void dx12_gfx_install(struct gfx_device *gfx, void *output, float backbuffer_scale);

RETRO_END_DECLS

#endif
