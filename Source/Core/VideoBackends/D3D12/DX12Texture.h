// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "Common/CommonTypes.h"
#include "VideoBackends/D3D12/Common.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"

namespace DX12
{
class DXTexture final : public AbstractTexture
{
public:
  ~DXTexture();

  static DXTexture* Create(const TextureConfig& config, std::string_view name);

  void Load(u32 level, u32 width, u32 height, u32 row_length, const u8* buffer, size_t buffer_size,
            u32 layer);
  u8* LendLoad(u32 level, u32 width, u32 height, u32 row_length, size_t size, u32 layer);
  void CommitLoad();
  void CopyRectangleFromTexture(const AbstractTexture* src,
                                const MathUtil::Rectangle<int>& src_rect, u32 src_layer,
                                u32 src_level, const MathUtil::Rectangle<int>& dst_rect,
                                u32 dst_layer, u32 dst_level);
  void ResolveFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& rect,
                          u32 layer, u32 level);
  void FinishedRendering();

  ID3D12Resource* GetResource() const { return m_resource.Get(); }
  const dx12_descriptor_handle& GetSRVDescriptor() const { return m_srv_descriptor; }
  const dx12_descriptor_handle& GetUAVDescriptor() const { return m_uav_descriptor; }
  D3D12_RESOURCE_STATES GetState() const { return m_state; }
  u32 CalcSubresource(u32 level, u32 layer) const { return level + layer * m_config.levels; }

  void TransitionToState(D3D12_RESOURCE_STATES state) const;

  // Destroys the resource backing this texture. The resource must not be in use by the GPU.
  void DestroyResource();

private:
  void CopyFromUpload(ID3D12Resource* buffer, u32 offset, u32 stride, u32 level, u32 layer,
                      u32 width, u32 height);

  DXTexture(const TextureConfig& config, ID3D12Resource* resource, D3D12_RESOURCE_STATES state,
            std::string_view name);

  bool CreateSRVDescriptor();
  bool CreateUAVDescriptor();

  ComPtr<ID3D12Resource> m_resource;
  dx12_descriptor_handle m_srv_descriptor = {};
  dx12_descriptor_handle m_uav_descriptor = {};

  mutable D3D12_RESOURCE_STATES m_state;
};

class DXFramebuffer final : public AbstractFramebuffer
{
public:
  ~DXFramebuffer();

  const dx12_descriptor_handle& GetIntRTVDescriptor() const { return m_int_rtv_descriptor; }
  const dx12_descriptor_handle& GetDSVDescriptor() const { return m_dsv_descriptor; }

  UINT GetRTVDescriptorCount() const { return m_color_attachment ? 1 : 0; }
  const D3D12_CPU_DESCRIPTOR_HANDLE* GetRTVDescriptorArray() const
  {
    return m_color_attachment ? &m_rtv_descriptor.cpu_handle : nullptr;
  }
  const D3D12_CPU_DESCRIPTOR_HANDLE* GetIntRTVDescriptorArray() const;
  const D3D12_CPU_DESCRIPTOR_HANDLE* GetDSVDescriptorArray() const
  {
    return m_depth_attachment ? &m_dsv_descriptor.cpu_handle : nullptr;
  }

  void Unbind();
  void ClearRenderTargets(const ClearColor& color_value, const D3D12_RECT* rectangle) const;
  void ClearDepth(float depth_value, const D3D12_RECT* rectangle) const;
  void TransitionRenderTargets() const;

  static DXFramebuffer*
  Create(DXTexture* color_attachment, DXTexture* depth_attachment);

private:
  DXFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment,
                AbstractTextureFormat color_format, AbstractTextureFormat depth_format, u32 width,
                u32 height, u32 layers, u32 samples);

  bool CreateRTVDescriptor();
  bool CreateIRTVDescriptor();
  bool CreateDSVDescriptor();

  dx12_descriptor_handle m_rtv_descriptor = {};
  dx12_descriptor_handle m_int_rtv_descriptor = {};
  dx12_descriptor_handle m_dsv_descriptor = {};
};

class DXStagingTexture final : public AbstractStagingTexture
{
public:
  ~DXStagingTexture();

  void CopyFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& src_rect,
                       u32 src_layer, u32 src_level,
                       const MathUtil::Rectangle<int>& dst_rect);
  void CopyToTexture(const MathUtil::Rectangle<int>& src_rect, AbstractTexture* dst,
                     const MathUtil::Rectangle<int>& dst_rect, u32 dst_layer,
                     u32 dst_level);

  bool Map();
  void Unmap();
  void Flush();

  static DXStagingTexture* Create(StagingTextureType type,
                                                  const TextureConfig& config);

private:
  DXStagingTexture(StagingTextureType type, const TextureConfig& config, ID3D12Resource* resource,
                   u32 stride, u32 buffer_size);

  ComPtr<ID3D12Resource> m_resource;
  u32 m_buffer_size;
};

}  // namespace DX12
