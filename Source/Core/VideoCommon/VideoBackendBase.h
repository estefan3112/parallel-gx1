// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string>

#include "Common/CommonTypes.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackendKind.h"

struct pointer_wrap;

struct gfx_device;
struct gfx_bounding_box;
class TextureCacheBase;
class VertexManagerBase;

class VideoBackendBase
{
public:
  // These branch to the backend this is
  bool Initialize(float backbuffer_scale);
  void Shutdown();

  const char* GetConfigName() const;
  std::string GetDisplayName() const;
  void InitBackendInfo();

  void Video_OutputXFB(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);

  u32 Video_GetQueryResult(u32 type);
  u16 Video_GetBoundingBox(int index);

  // The backend that the setting names
  static void ActivateBackend();

  // Fills the backend_info fields with the capabilities of the selected backend/device.
  static void PopulateBackendInfo();

  // Wrapper function which pushes the event to the GPU thread.
  void DoState(struct pointer_wrap* p);

  // Every backend, with its own gfx, vertex manager, perf query and bounding box
  bool InitializeShared(struct gfx_device* gfx, VertexManagerBase* vertex_manager,
                        struct gfx_perf_query* perf_query, struct gfx_bounding_box* bounding_box);
  void ShutdownShared();

  const VideoBackendKind backend_kind;

protected:
  explicit VideoBackendBase(VideoBackendKind kind) : backend_kind(kind) {}
  ~VideoBackendBase() = default;

  bool m_initialized = false;
};

extern VideoBackendBase* g_video_backend;
