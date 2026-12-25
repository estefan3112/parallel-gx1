// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>

#include "VideoCommon/VideoBackendBase.h"

struct gfx_device;
class FrameOutput;
struct ID3D12CommandQueue;
struct ID3D12Device;

namespace DX12
{
/* The context on the frontend's device and queue, its draw root signature
 * shaped by the active config (DX12Context.h) */
bool CreateContext(ID3D12Device* device, ID3D12CommandQueue* queue);

/* Makes gfx (VideoCommon's) this backend's, drawing into output, and this backend the one
 * VideoCommon calls */
void InstallGfx(struct gfx_device* gfx, FrameOutput* output, float backbuffer_scale);

class VideoBackend final : public VideoBackendBase
{
public:
  VideoBackend() : VideoBackendBase(VIDEO_BACKEND_D3D12) {}

  bool Initialize(float backbuffer_scale);
  void Shutdown();

  const char* GetConfigName() const;
  std::string GetDisplayName() const;
  void InitBackendInfo();

  static constexpr const char* CONFIG_NAME = "D3D12";

  // Again, from the frontend's device once the context has it.
  void FillD3D12BackendInfo() { FillBackendInfo(); }

private:
  void FillBackendInfo();
};
}  // namespace DX12
