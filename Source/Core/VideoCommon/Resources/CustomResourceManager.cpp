// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/Resources/CustomResourceManager.h"

#include "VideoCommon/VideoEvents.h"

namespace VideoCommon
{
CustomResourceManager::~CustomResourceManager()
{
  event_hook_remove(&m_xfb_event);
}

void CustomResourceManager::Initialize()
{
#if defined(SKIP_RESOURCE_WORKER_THREAD)
  return;
#endif
  m_asset_cache.Initialize();

  event_hook_register(
      &m_xfb_event, &video_events_get()->after_frame_event,
      [](void* user, void*) { static_cast<CustomResourceManager*>(user)->XFBTriggered(); }, this);
}

void CustomResourceManager::Shutdown()
{
  event_hook_remove(&m_xfb_event);
  m_asset_cache.Shutdown();
  Reset();
}

void CustomResourceManager::Reset()
{
  m_asset_cache.Reset();
}

void CustomResourceManager::XFBTriggered()
{
  m_asset_cache.Update();
}

TextureDataResource*
CustomResourceManager::GetTextureDataFromAsset(const CustomAssetLibrary::AssetID& asset_id,
                                               VideoCommon::DirectFilesystemAssetLibrary* library)
{
  TextureDataResource* resource = m_asset_cache.FindResource(asset_id);
  if (resource == nullptr)
  {
    // the cache keeps it, with its asset
    resource = new TextureDataResource(asset_id, library, &m_asset_cache);
  }
  resource->Process();
  return resource;
}

}  // namespace VideoCommon
