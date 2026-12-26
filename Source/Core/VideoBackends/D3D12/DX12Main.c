/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/D3D12/DX12Main.h"

#include <stddef.h>

#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Gfx.h"
#include "VideoBackends/D3D12/DX12Objects.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoBackends/D3DCommon/D3DShader.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfigC.h"

void dx12_fill_backend_info(void)
{
   const bool has_device = dx12_context_exists();
   g_backend_info.api_type = API_TYPE_D3D;
   g_backend_info.MaxTextureSize = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
   g_backend_info.bSupportsExclusiveFullscreen = true;
   g_backend_info.bSupportsDualSourceBlend = true;
   g_backend_info.bSupportsPrimitiveRestart = true;
   g_backend_info.bSupportsGeometryShaders = true;
   /* a second target blended apart from the first, written by the vertex and pixel stages */
   g_backend_info.bSupportsMotionVectors = true;
   g_backend_info.bSupportsEarlyZ = true;
   g_backend_info.bSupportsBBox = true;
   g_backend_info.bSupportsGSInstancing = true;
   g_backend_info.bSupportsPaletteConversion = true;
   g_backend_info.bSupportsClipControl = true;
   g_backend_info.bSupportsSSAA = true;
   g_backend_info.bSupportsFragmentStoresAndAtomics = true;
   g_backend_info.bSupportsDepthClamp = true;
   g_backend_info.bSupportsComputeShaders = true;
   g_backend_info.bSupportsLogicOp = true;
   g_backend_info.bSupportsGPUTextureDecoding = true;
   g_backend_info.bSupportsCopyToVram = true;
   g_backend_info.bSupportsBackgroundCompiling = true;
   g_backend_info.bSupportsDepthReadback = true;
   g_backend_info.bSupportsShaderBinaries = true;
   g_backend_info.bSupportsPipelineCacheData = true;
   g_backend_info.bSupportsCoarseDerivatives = true;
   g_backend_info.bSupportsTextureQueryLevels = true;
   g_backend_info.bSupportsLodBiasInSampler = true;
   g_backend_info.bSupportsSettingObjectNames = true;
   g_backend_info.bSupportsPartialMultisampleResolve = true;
   g_backend_info.bSupportsDynamicVertexLoader = true;
   g_backend_info.bSupportsVSLinePointExpand = true;
   g_backend_info.bSupportsHDROutput = true;
   g_backend_info.bUsesDXIL = has_device && dx12_shader_model() >= 60;
   g_backend_info.bSupportsST3CTextures = has_device
         && dx12_supports_texture_format(DXGI_FORMAT_BC1_UNORM)
         && dx12_supports_texture_format(DXGI_FORMAT_BC2_UNORM)
         && dx12_supports_texture_format(DXGI_FORMAT_BC3_UNORM);
   g_backend_info.bSupportsBPTCTextures = has_device
         && dx12_supports_texture_format(DXGI_FORMAT_BC7_UNORM);
   /* the counts every device has, narrowed to the device's own once there is one */
   g_backend_info.AAModes = has_device ?
         dx12_context_aa_modes(d3d_texture_format((u32)fbm_color_format(), false)) :
         (backend_aa_mode_bit(1) | backend_aa_mode_bit(2) | backend_aa_mode_bit(4)
               | backend_aa_mode_bit(8));
}

static void dx12_shutdown(void)
{
   /* the debug runtime wants nothing left to run */
   if (g_gfx)
      dx12_execute(true);
   video_backend_shutdown_shared();
   dx12_context_destroy();
}

const struct video_backend g_d3d12_backend = {
      VIDEO_BACKEND_D3D12, "D3D12", dx12_fill_backend_info, NULL, dx12_shutdown};

static struct gfx_shader *dx12_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_text *source, const char *name, size_t name_len)
{
   shader_binary_t bytecode;
   (void)self;
   if (!d3d_shader_compile(dx12_shader_model(), stage, source, &bytecode))
      return NULL;
   return dx12_shader_from_bytecode(stage, &bytecode, name, name_len);
}

static struct gfx_shader *dx12_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   shader_binary_t bytecode;
   (void)self;
   if (!d3d_shader_compile_build(dx12_shader_model(), stage, fn, arg, &bytecode))
      return NULL;
   return dx12_shader_from_bytecode(stage, &bytecode, name, name_len);
}

bool dx12_create_frontend_context(ID3D12Device *device, ID3D12CommandQueue *queue)
{
   struct dx12_context_config config;
   config.bbox = &g_ActiveConfig.bBBoxEnable;
   config.pixel_lighting = &g_ActiveConfig.bEnablePixelLighting;
   config.prefer_vs_line_point_expand = &g_ActiveConfig.bPreferVSForLinePointExpansion;
   config.supports_vs_line_point_expand = &g_backend_info.bSupportsVSLinePointExpand;
   config.supports_geometry_shaders = &g_backend_info.bSupportsGeometryShaders;
   return dx12_context_create(device, queue, &config);
}

void dx12_gfx_install(struct gfx_device *gfx, void *output, float backbuffer_scale)
{
   static struct gfx_backend_ops ops;
   struct gfx_links links;

   gfx_links_fill(&links);
   dx12_gfx_init(gfx, output, backbuffer_scale, &links);

   ops = gfx_default_ops;
   dx12_gfx_fill_ops(&ops);
   ops.create_shader_from_source = dx12_create_shader_from_source;
   ops.create_shader_from_build = dx12_create_shader_from_build;
   g_gfx_ops = &ops;
}
