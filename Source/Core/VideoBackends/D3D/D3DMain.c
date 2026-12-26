/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>

#include "VideoBackends/D3D/DX11Context.h"
#include "VideoCommon/VideoBackend.h"

static void dx11_shutdown(void)
{
   video_backend_shutdown_shared();
   dx11_context_clear();
}

const struct video_backend g_d3d11_backend = {
      VIDEO_BACKEND_D3D11, "D3D", dx11_fill_backend_info, NULL, dx11_shutdown};
