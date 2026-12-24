// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D12/VideoBackend.h"

#include <string>

#include "Common/CommonTypes.h"
#include "Common/StringUtil.h"


#include "Core/System.h"
#include "VideoBackends/D3D12/Common.h"
#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Gfx.h"
#include "VideoBackends/D3D12/DX12Objects.h"
#include "VideoBackends/D3D12/DX12Queries.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoBackends/D3DCommon/Shader.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/FrameOutput.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderManager.h"

#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace DX12
{
const char* VideoBackend::GetConfigName() const
{
  return CONFIG_NAME;
}

std::string VideoBackend::GetDisplayName() const
{
  return "Direct3D 12";
}

void VideoBackend::InitBackendInfo()
{
  FillBackendInfo();
}

void VideoBackend::FillBackendInfo()
{
  g_backend_info.api_type = API_TYPE_D3D;
  g_backend_info.bUsesLowerLeftOrigin = false;
  g_backend_info.bSupportsExclusiveFullscreen = true;
  g_backend_info.bSupportsDualSourceBlend = true;
  g_backend_info.bSupportsPrimitiveRestart = true;
  g_backend_info.bSupportsGeometryShaders = true;
  // a second target blended apart from the first, written by the vertex and pixel stages
  g_backend_info.bSupportsMotionVectors = true;
  g_backend_info.bSupports3DVision = false;
  g_backend_info.bSupportsEarlyZ = true;
  g_backend_info.bSupportsBindingLayout = false;
  g_backend_info.bSupportsBBox = true;
  g_backend_info.bSupportsGSInstancing = true;
  g_backend_info.bSupportsPaletteConversion = true;
  g_backend_info.bSupportsClipControl = true;
  g_backend_info.bSupportsSSAA = true;
  g_backend_info.bSupportsFragmentStoresAndAtomics = true;
  g_backend_info.bSupportsDepthClamp = true;
  g_backend_info.bSupportsReversedDepthRange = false;
  g_backend_info.bSupportsComputeShaders = true;
  g_backend_info.bSupportsLogicOp = true;
  g_backend_info.bSupportsMultithreading = false;
  g_backend_info.bSupportsGPUTextureDecoding = true;
  g_backend_info.bSupportsST3CTextures = false;
  g_backend_info.bSupportsCopyToVram = true;
  g_backend_info.bSupportsBitfield = false;
  g_backend_info.bSupportsDynamicSamplerIndexing = false;
  g_backend_info.bSupportsBPTCTextures = false;
  g_backend_info.bSupportsFramebufferFetch = false;
  g_backend_info.bSupportsBackgroundCompiling = true;
  g_backend_info.bSupportsLargePoints = false;
  g_backend_info.bSupportsDepthReadback = true;
  g_backend_info.bSupportsPartialDepthCopies = false;
  // The frontend picks the adapter and hands over its device: until then,
  // the counts every D3D12 device has, narrowed to the device's own after.
  g_backend_info.num_adapters = 0;
  if (dx12_context_exists())
    g_backend_info.AAModes = dx12_context_aa_modes(
        d3d_texture_format(static_cast<u32>(FramebufferManager::GetEFBColorFormat()), false));
  else
    g_backend_info.AAModes = backend_aa_mode_bit(1) | backend_aa_mode_bit(2) |
                             backend_aa_mode_bit(4) | backend_aa_mode_bit(8);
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
  g_backend_info.bUsesDXIL = dx12_context_exists() && dx12_shader_model() >= 60;

  // We can only check texture support once we have a device.
  if (dx12_context_exists())
  {
    g_backend_info.bSupportsST3CTextures = dx12_supports_texture_format(DXGI_FORMAT_BC1_UNORM) &&
                                           dx12_supports_texture_format(DXGI_FORMAT_BC2_UNORM) &&
                                           dx12_supports_texture_format(DXGI_FORMAT_BC3_UNORM);
    g_backend_info.bSupportsBPTCTextures = dx12_supports_texture_format(DXGI_FORMAT_BC7_UNORM);
  }
}

/* The frontend owns the device and the window: Libretro::Video brings
 * the backend up on the device and queue it is handed. */
bool VideoBackend::Initialize(float backbuffer_scale)
{
  return false;
}

void VideoBackend::Shutdown()
{
  // Keep the debug runtime happy...
  if (g_gfx)
    dx12_execute(true);

  ShutdownShared();
  dx12_context_destroy();
}
}  // namespace DX12

/* The calls this backend takes from VideoCommon (VideoCommon/GfxBackend.h): the device and
 * vertex manager's own are C (DX12Gfx.c); what stays here compiles stages through the shared
 * Direct3D shader code and deletes VideoCommon's objects. */
static struct gfx_backend_ops s_gfx_ops;

static_assert(sizeof(ShaderBinary) == sizeof(dx12_shader_binary));
static_assert(offsetof(ShaderBinary, release) == offsetof(dx12_shader_binary, release));

extern "C" {
static struct gfx_shader* dx12_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                         struct shader_code* source,
                                                         const char* name, size_t name_len)
{
  ShaderBinary bytecode;
  (void)self;
  if (!D3DCommon::Shader::CompileShader(dx12_shader_model(), static_cast<ShaderStage>(stage),
                                        reinterpret_cast<ShaderCode*>(source), &bytecode))
    return nullptr;
  return dx12_shader_from_bytecode(stage, reinterpret_cast<dx12_shader_binary*>(&bytecode), name,
                                   name_len);
}

static struct gfx_shader* dx12_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                        shader_build_fn fn, const void* arg,
                                                        const char* name, size_t name_len)
{
  ShaderBinary bytecode;
  (void)self;
  if (!D3DCommon::Shader::CompileBuild(dx12_shader_model(), static_cast<ShaderStage>(stage), fn,
                                       arg, &bytecode))
    return nullptr;
  return dx12_shader_from_bytecode(stage, reinterpret_cast<dx12_shader_binary*>(&bytecode), name,
                                   name_len);
}

/* VideoCommon's own objects, the backend's part of them released first */
static void dx12_device_delete(struct gfx_device* self)
{
  dx12_gfx_release();
  delete reinterpret_cast<AbstractGfx*>(self);
}

static void dx12_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  dx12_vertex_manager_release();
  delete reinterpret_cast<VertexManagerBase*>(self);
}

static void dx12_bounding_box_delete(struct gfx_bounding_box* self)
{
  dx12_bounding_box_release();
  delete reinterpret_cast<BoundingBox*>(self);
}

static void dx12_perf_query_delete(struct gfx_perf_query* self)
{
  dx12_perf_query_release();
  delete reinterpret_cast<PerfQueryBase*>(self);
}

/* What the queries take from VideoCommon (DX12Queries.h) */
void dx12_efb_size(uint32_t* width, uint32_t* height, uint32_t* samples)
{
  *width = g_framebuffer_manager->GetEFBWidth();
  *height = g_framebuffer_manager->GetEFBHeight();
  *samples = g_ActiveConfig.iMultisamples;
}

/* The frame output, for the device (DX12Gfx.h) */
struct gfx_framebuffer* dx12_output_acquire(void* output)
{
  return reinterpret_cast<struct gfx_framebuffer*>(static_cast<FrameOutput*>(output)->Acquire());
}

void dx12_output_present(void* output)
{
  static_cast<FrameOutput*>(output)->Present();
}

bool dx12_output_present_texture(void* output, const struct gfx_texture* texture, uint32_t width,
                                 uint32_t height)
{
  return static_cast<FrameOutput*>(output)->PresentTexture(
      reinterpret_cast<const AbstractTexture*>(texture), width, height);
}

bool dx12_output_is_texture_held(void* output, const struct gfx_texture* texture)
{
  return static_cast<FrameOutput*>(output)->IsTextureHeld(
      reinterpret_cast<const AbstractTexture*>(texture));
}

void dx12_output_size(void* output, uint32_t* width, uint32_t* height)
{
  *width = static_cast<FrameOutput*>(output)->GetWidth();
  *height = static_cast<FrameOutput*>(output)->GetHeight();
}

void dx12_output_delete(void* output)
{
  FrameOutputDelete(static_cast<FrameOutput*>(output));
}
}

namespace DX12
{
bool CreateContext(ID3D12Device* device, ID3D12CommandQueue* queue)
{
  struct dx12_context_config config;
  config.bbox = &g_ActiveConfig.bBBoxEnable;
  config.pixel_lighting = &g_ActiveConfig.bEnablePixelLighting;
  config.prefer_vs_line_point_expand = &g_ActiveConfig.bPreferVSForLinePointExpansion;
  config.supports_vs_line_point_expand = &g_backend_info.bSupportsVSLinePointExpand;
  config.supports_geometry_shaders = &g_backend_info.bSupportsGeometryShaders;
  return dx12_context_create(device, queue, &config);
}

void InstallGfx(AbstractGfx* gfx, FrameOutput* output, float backbuffer_scale)
{
  auto& system = Core::System::GetInstance();
  auto& pixel = system.GetPixelShaderManager();
  auto& vertex = system.GetVertexShaderManager();
  auto& geometry = system.GetGeometryShaderManager();
  const SamplerState point = RenderState::GetPointSamplerState();
  struct dx12_gfx_links links;
  struct gfx_backend_ops ops = gfx_default_ops;

  links.pixel_lighting = &g_ActiveConfig.bEnablePixelLighting;
  links.bbox = &g_ActiveConfig.bBBoxEnable;
  links.prefer_vs_line_point_expand = &g_ActiveConfig.bPreferVSForLinePointExpansion;
  links.supports_vs_line_point_expand = &g_backend_info.bSupportsVSLinePointExpand;
  links.supports_geometry_shaders = &g_backend_info.bSupportsGeometryShaders;
  links.supports_dynamic_vertex_loader = &g_backend_info.bSupportsDynamicVertexLoader;
  links.pixel.data = &pixel.constants;
  links.pixel.dirty = &pixel.dirty;
  links.pixel.size = sizeof(pixel.constants);
  links.vertex.data = &vertex.constants;
  links.vertex.dirty = &vertex.dirty;
  links.vertex.size = sizeof(vertex.constants);
  links.geometry.data = &geometry.constants;
  links.geometry.dirty = &geometry.dirty;
  links.geometry.size = sizeof(geometry.constants);
  links.point_sampler.tm0 = point.tm0.hex;
  links.point_sampler.tm1 = point.tm1.hex;
  links.null_srv = dx12_null_srv();
  links.max_vertex_bytes = VertexManagerBase::MAXVBUFFERSIZE;
  links.max_indices = VertexManagerBase::MAXIBUFFERSIZE;
  dx12_gfx_init(reinterpret_cast<struct gfx_device*>(gfx), output, backbuffer_scale, &links);

  dx12_gfx_fill_ops(&ops);
  ops.create_shader_from_source = dx12_create_shader_from_source;
  ops.create_shader_from_build = dx12_create_shader_from_build;
  ops.device_delete = dx12_device_delete;
  ops.vertex_manager_delete = dx12_vertex_manager_delete;
  ops.bounding_box_delete = dx12_bounding_box_delete;
  ops.perf_query_delete = dx12_perf_query_delete;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
}  // namespace DX12
