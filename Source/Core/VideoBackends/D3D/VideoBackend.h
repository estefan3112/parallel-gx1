// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>
#include "VideoCommon/VideoBackendBase.h"

namespace DX11
{
class VideoBackend final : public VideoBackendBase
{
public:
  VideoBackend() : VideoBackendBase(VIDEO_BACKEND_D3D11) {}

  bool Initialize(float backbuffer_scale);
  void Shutdown();

  const char* GetConfigName() const;
  std::string GetDisplayName() const;

  void InitBackendInfo();

  static constexpr const char* CONFIG_NAME = "D3D";

  void FillD3DBackendInfo() { FillBackendInfo(); }
private:
  void FillBackendInfo();
};
}  // namespace DX11
