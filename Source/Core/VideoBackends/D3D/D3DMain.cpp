// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D/VideoBackend.h"

#include <string>

#include "Common/Common.h"
#include "VideoBackends/D3D/DX11Context.h"

namespace DX11
{
const char* VideoBackend::GetConfigName() const
{
  return CONFIG_NAME;
}

std::string VideoBackend::GetDisplayName() const
{
  return _trans("Direct3D 11");
}

void VideoBackend::InitBackendInfo()
{
  dx11_fill_backend_info();
}

/* The frontend owns the device and the window: Libretro::Video brings
 * the backend up on the device it is handed. */
bool VideoBackend::Initialize(float backbuffer_scale)
{
  return false;
}

void VideoBackend::Shutdown()
{
  ShutdownShared();
  dx11_context_clear();
}
}  // namespace DX11
