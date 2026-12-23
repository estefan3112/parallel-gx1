// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/HookableEvent.h"

#include "VideoCommon/Assets/CustomAssetCache.h"
#include "VideoCommon/Resources/TextureDataResource.h"

namespace VideoCommon
{
class CustomResourceManager
{
public:
  CustomResourceManager() = default;
  ~CustomResourceManager();
  CustomResourceManager(const CustomResourceManager&) = delete;
  CustomResourceManager& operator=(const CustomResourceManager&) = delete;

  void Initialize();
  void Shutdown();
  void Reset();

  void XFBTriggered();

  TextureDataResource* GetTextureDataFromAsset(const CustomAssetLibrary::AssetID& asset_id,
                                               VideoCommon::DirectFilesystemAssetLibrary* library);

private:
  CustomAssetCache m_asset_cache;

  event_hook_t m_xfb_event = {};
};
}  // namespace VideoCommon
