/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The video backend in use. One runs at a time: its Gfx sets this as it
 * is made; what is done through the backend interface goes by g_gfx_ops
 * (VideoCommon/GfxBackend.h), and the few things that differ elsewhere by
 * this. */

#ifndef VIDEOCOMMON_VIDEO_BACKEND_KIND_H
#define VIDEOCOMMON_VIDEO_BACKEND_KIND_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum VideoBackendKind
{
   VIDEO_BACKEND_NULL,
   VIDEO_BACKEND_SOFTWARE,
   VIDEO_BACKEND_OGL,
   VIDEO_BACKEND_VULKAN,
   VIDEO_BACKEND_D3D11,
   VIDEO_BACKEND_D3D12,
   VIDEO_BACKEND_METAL,
   VIDEO_BACKEND_DEKO3D
};

extern enum VideoBackendKind g_video_backend_kind;

RETRO_END_DECLS

#endif
