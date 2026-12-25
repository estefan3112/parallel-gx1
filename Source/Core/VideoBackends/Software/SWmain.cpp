// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Software/VideoBackend.h"

#include <memory>
#include <string>
#include <utility>

#include "Common/Common.h"
#include "Common/CommonTypes.h"
#include "DolphinLibretro/Common/Globals.h"

#include "VideoBackends/Software/Clipper.h"
#include "VideoBackends/Software/EfbCopy.h"
#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoBackends/Software/SWGfx.h"
#include "VideoBackends/Software/SWVertexLoader.h"

#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace SW
{
const char* VideoSoftware::GetConfigName() const
{
  return CONFIG_NAME;
}

std::string VideoSoftware::GetDisplayName() const
{
  return _trans("Software Renderer");
}

void VideoSoftware::InitBackendInfo()
{
  g_backend_info.api_type = API_TYPE_NOTHING;
  g_backend_info.MaxTextureSize = 16384;
  g_backend_info.bUsesLowerLeftOrigin = false;
  g_backend_info.bSupports3DVision = false;
  g_backend_info.bSupportsDualSourceBlend = true;
  g_backend_info.bSupportsEarlyZ = true;
  g_backend_info.bSupportsPrimitiveRestart = false;
  g_backend_info.bSupportsMultithreading = false;
  g_backend_info.bSupportsComputeShaders = false;
  g_backend_info.bSupportsGPUTextureDecoding = false;
  g_backend_info.bSupportsST3CTextures = false;
  g_backend_info.bSupportsBPTCTextures = false;
  g_backend_info.bSupportsCopyToVram = false;
  g_backend_info.bSupportsLargePoints = false;
  g_backend_info.bSupportsDepthReadback = false;
  g_backend_info.bSupportsPartialDepthCopies = false;
  g_backend_info.bSupportsFramebufferFetch = false;
  g_backend_info.bSupportsBackgroundCompiling = false;
  g_backend_info.bSupportsLogicOp = true;
  g_backend_info.bSupportsShaderBinaries = false;
  g_backend_info.bSupportsPipelineCacheData = false;
  g_backend_info.bSupportsBBox = true;
  g_backend_info.bSupportsCoarseDerivatives = false;
  g_backend_info.bSupportsTextureQueryLevels = false;
  g_backend_info.bSupportsLodBiasInSampler = false;
  g_backend_info.bSupportsSettingObjectNames = false;
  g_backend_info.bSupportsPartialMultisampleResolve = true;
  g_backend_info.bSupportsDynamicVertexLoader = false;

  // aamodes
  g_backend_info.AAModes = backend_aa_mode_bit(1);
}

bool VideoSoftware::Initialize(float backbuffer_scale)
{
  Clipper::Init();
  Rasterizer::Init();

  sw_gfx_install();
  struct gfx_device* const gfx = gfx_device_new();
  VertexManagerBase* const vertex_manager = new SWVertexLoader();
  struct gfx_perf_query* const perf_query = gfx_perf_query_new();
  struct gfx_bounding_box* const bounding_box = bounding_box_new();

  return InitializeShared(gfx, vertex_manager, perf_query, bounding_box);
}

void VideoSoftware::Shutdown()
{
  ShutdownShared();
}
}  // namespace SW

/* What the renderer does, for SWGfx.c */
void sw_scissor_changed(void)
{
  Rasterizer::ScissorChanged();
}

void sw_clear_efb(void)
{
  EfbCopy::ClearEfb();
}

void sw_reset_queries(void)
{
  EfbInterface::ResetPerfQuery();
}

uint32_t sw_query_result(uint32_t type)
{
  return EfbInterface::GetPerfQueryResult(type);
}

void sw_video_refresh(const void* data, unsigned width, unsigned height, size_t pitch)
{
  Libretro::Video::video_cb(data, width, height, pitch);
}
