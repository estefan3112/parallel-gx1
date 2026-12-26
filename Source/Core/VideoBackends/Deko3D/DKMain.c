/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend as VideoCommon picks it by name. It is made on the frontend's device
 * (DolphinLibretro/Video.cpp). */

#include <stddef.h>

#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfigC.h"

static void deko_fill_info(void)
{
   /* the shaders are the ones built for Vulkan, whose clip space it takes too */
   g_backend_info.api_type = API_TYPE_VULKAN;
   g_backend_info.MaxTextureSize = 16384;
   g_backend_info.AAModes = backend_aa_mode_bit(1);
   g_backend_info.bSupportsDualSourceBlend = true;
   g_backend_info.bSupportsPrimitiveRestart = true;
   g_backend_info.bSupportsEarlyZ = true;
   g_backend_info.bSupportsBBox = true;
   g_backend_info.bSupportsFragmentStoresAndAtomics = true;
   g_backend_info.bSupportsPaletteConversion = true;
   g_backend_info.bSupportsClipControl = true;
   g_backend_info.bSupportsDepthClamp = true;
   g_backend_info.bSupportsReversedDepthRange = true;
   g_backend_info.bSupportsLogicOp = true;
   g_backend_info.bSupportsST3CTextures = true;
   g_backend_info.bSupportsBPTCTextures = true;
   g_backend_info.bSupportsCopyToVram = true;
   g_backend_info.bSupportsBitfield = true;
   g_backend_info.bSupportsDynamicSamplerIndexing = true;
   g_backend_info.bSupportsBackgroundCompiling = true;
   g_backend_info.bSupportsPartialDepthCopies = true;
   g_backend_info.bSupportsDepthReadback = true;
   g_backend_info.bSupportsShaderBinaries = true;
   g_backend_info.bSupportsCoarseDerivatives = true;
   g_backend_info.bSupportsTextureQueryLevels = true;
   g_backend_info.bSupportsLodBiasInSampler = true;
   g_backend_info.bSupportsDynamicVertexLoader = true;
   /* lines and points are widened by the vertex shader, with no geometry stage */
   g_backend_info.bSupportsVSLinePointExpand = true;
   /* all but the primitive is set per draw */
   g_backend_info.uDrawStateRasterizationBits = 3;
   g_backend_info.uDrawStateDepthBits = ~0u;
   g_backend_info.uDrawStateBlendingBits = ~0u;
}

const struct video_backend g_deko3d_backend = {
      VIDEO_BACKEND_DEKO3D, "Deko3D", deko_fill_info, NULL, video_backend_shutdown_shared};
