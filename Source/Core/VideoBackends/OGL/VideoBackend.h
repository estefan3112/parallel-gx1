// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>

#include "Common/GL/GLContext.h"
#include "VideoCommon/VideoBackendBase.h"


namespace OGL
{
class VideoBackend final : public VideoBackendBase
{
public:
  VideoBackend() : VideoBackendBase(VIDEO_BACKEND_OGL) {}

  bool Initialize(float backbuffer_scale);
  void Shutdown();

  const char* GetConfigName() const;
  std::string GetDisplayName() const;

  void InitBackendInfo();

  static constexpr const char* CONFIG_NAME = "OGL";

};
}  // namespace OGL
