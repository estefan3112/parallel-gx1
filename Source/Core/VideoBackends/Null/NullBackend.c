/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The null backend draws nothing, and has VideoCommon do all that it does for any backend. */

#include "VideoBackends/Null/NullGfx.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

static void null_fill_info(void)
{
   g_backend_info.api_type = API_TYPE_NOTHING;
   g_backend_info.MaxTextureSize = 16384;
   g_backend_info.bSupportsExclusiveFullscreen = true;
   g_backend_info.bSupportsDualSourceBlend = true;
   g_backend_info.bSupportsPrimitiveRestart = true;
   g_backend_info.bSupportsGeometryShaders = true;
   g_backend_info.bSupportsEarlyZ = true;
   g_backend_info.bSupportsBindingLayout = true;
   g_backend_info.bSupportsBBox = true;
   g_backend_info.bSupportsGSInstancing = true;
   g_backend_info.bSupportsPaletteConversion = true;
   g_backend_info.bSupportsClipControl = true;
   g_backend_info.bSupportsSSAA = true;
   g_backend_info.bSupportsDepthClamp = true;
   g_backend_info.bSupportsReversedDepthRange = true;
   g_backend_info.bSupportsPartialMultisampleResolve = true;
   g_backend_info.AAModes = backend_aa_mode_bit(1);
}

static bool null_init(float backbuffer_scale)
{
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;
   (void)backbuffer_scale;

   null_gfx_install();
   g_video_backend_kind = VIDEO_BACKEND_NULL;
   video_config_activate();
   gfx = gfx_device_new();
   perf_query = gfx_perf_query_new();
   return video_backend_init_shared(gfx, perf_query, bounding_box_new());
}

static void null_shutdown(void)
{
   video_backend_shutdown_shared();
   video_config_activate();
}

const struct video_backend g_null_backend = {
      VIDEO_BACKEND_NULL, "Null", null_fill_info, null_init, null_shutdown};
