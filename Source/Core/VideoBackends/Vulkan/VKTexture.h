// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

#include "Common/ObjectPool.h"
#include "VideoBackends/Vulkan/StagingBuffer.h"
#include "VideoBackends/Vulkan/VulkanLoader.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"

namespace Vulkan
{
class Texture2D;

class VKTexture final : public AbstractTexture
{
public:
  // Custom image layouts, mainly used for switching to/from compute
  enum class ComputeImageLayout
  {
    Undefined,
    ReadOnly,
    WriteOnly,
    ReadWrite
  };

  VKTexture() = delete;
  VKTexture(const TextureConfig& tex_config, const vk_heap_alloc_t& alloc, VkImage image,
            std::string_view name, VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED,
            ComputeImageLayout compute_layout = ComputeImageLayout::Undefined);
  ~VKTexture();

  /* from the class's pool: made at backend start, destroyed once every one is */
  OBJECT_POOL_MEMBERS

  static VkFormat GetVkFormatForHostTextureFormat(AbstractTextureFormat format);
  static VkImageAspectFlags GetImageAspectForFormat(AbstractTextureFormat format);
  static VkImageAspectFlags GetImageViewAspectForFormat(AbstractTextureFormat format);

  void CopyRectangleFromTexture(const AbstractTexture* src,
                                const MathUtil::Rectangle<int>& src_rect, u32 src_layer,
                                u32 src_level, const MathUtil::Rectangle<int>& dst_rect,
                                u32 dst_layer, u32 dst_level);
  void ResolveFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& rect,
                          u32 layer, u32 level);
  void Load(u32 level, u32 width, u32 height, u32 row_length, const u8* buffer, size_t buffer_size,
            u32 layer);
  u8* LendLoad(u32 level, u32 width, u32 height, u32 row_length, size_t size, u32 layer);
  void CommitLoad();
  void FinishedRendering();

  VkImage GetImage() const { return m_image; }
  VkImageView GetView() const { return m_view; }
  /* A 2D view of a render target's one layer, for whoever reads it as a
   * plain 2D image: the frontend, when it is handed on; null otherwise. */
  VkImageView GetView2D() const { return m_view_2d; }
  VkImageLayout GetLayout() const { return m_layout; }
  VkFormat GetVkFormat() const { return GetVkFormatForHostTextureFormat(m_config.format); }
  bool IsAdopted() const { return m_alloc.memory != VK_NULL_HANDLE; }

  static VKTexture* Create(const TextureConfig& tex_config, std::string_view name);

  // Used when the render pass is changing the image layout, or to force it to
  // VK_IMAGE_LAYOUT_UNDEFINED, if the existing contents of the image is
  // irrelevant and will not be loaded.
  void OverrideImageLayout(VkImageLayout new_layout);

  void TransitionToLayout(VkCommandBuffer command_buffer, VkImageLayout new_layout) const;
  void TransitionToLayout(VkCommandBuffer command_buffer, ComputeImageLayout new_layout) const;
  void PrepareForRenderPass(VkCommandBuffer command_buffer) const;

private:
  bool CreateView(VkImageViewType type, VkImageView* view);
  void CopyFromUpload(VkBuffer buffer, VkDeviceSize offset, u32 level, u32 layer, u32 width,
                      u32 height, u32 row_length);

  vk_heap_alloc_t m_alloc;
  VkImage m_image;
  VkImageView m_view = VK_NULL_HANDLE;
  VkImageView m_view_2d = VK_NULL_HANDLE;
  mutable VkImageLayout m_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  mutable ComputeImageLayout m_compute_layout = ComputeImageLayout::Undefined;
  mutable bool m_written_since_last_layout_change = false;
  std::string m_name;
};

class VKStagingTexture final : public AbstractStagingTexture
{
  struct PrivateTag
  {
  };

public:
  VKStagingTexture() = delete;
  VKStagingTexture(PrivateTag, StagingTextureType type, const TextureConfig& config,
                   STAGING_BUFFER_TYPE buffer_type, VkBuffer buffer, const vk_heap_alloc_t& alloc,
                   VkDeviceSize buffer_size, char* map_ptr, VkImage linear_image,
                   const vk_heap_alloc_t& linear_image_alloc);

  ~VKStagingTexture();

  void CopyFromTexture(const AbstractTexture* src, const MathUtil::Rectangle<int>& src_rect,
                       u32 src_layer, u32 src_level,
                       const MathUtil::Rectangle<int>& dst_rect);
  void CopyToTexture(const MathUtil::Rectangle<int>& src_rect, AbstractTexture* dst,
                     const MathUtil::Rectangle<int>& dst_rect, u32 dst_layer,
                     u32 dst_level);

  bool Map();
  void Unmap();
  void Flush();

  static VKStagingTexture* Create(StagingTextureType type, const TextureConfig& config);

  // Returns VK_NULL_HANDLE when linear images are not to be had.
  static VkImage CreateLinearImage(StagingTextureType type, const TextureConfig& config,
                                   vk_heap_alloc_t* alloc);

private:
  void CopyFromTextureToLinearImage(const VKTexture* src_tex,
                                    const MathUtil::Rectangle<int>& src_rect, u32 src_layer,
                                    u32 src_level, const MathUtil::Rectangle<int>& dst_rect);

  StagingBuffer m_staging_buffer;
  VkImage m_linear_image = VK_NULL_HANDLE;
  vk_heap_alloc_t m_linear_image_alloc = {};
};

class VKFramebuffer final : public AbstractFramebuffer
{
public:
  VKFramebuffer(VKTexture* color_attachment, VKTexture* depth_attachment, u32 width, u32 height,
                u32 layers, u32 samples, VkFramebuffer fb, VkRenderPass load_render_pass,
                VkRenderPass discard_render_pass, VkRenderPass clear_render_pass);
  ~VKFramebuffer();

  /* from the class's pool: made at backend start, destroyed once every one is */
  OBJECT_POOL_MEMBERS

  VkFramebuffer GetFB() const { return m_fb; }
  VkRect2D GetRect() const { return VkRect2D{{0, 0}, {m_width, m_height}}; }

  VkRenderPass GetLoadRenderPass() const { return m_load_render_pass; }
  VkRenderPass GetDiscardRenderPass() const { return m_discard_render_pass; }
  VkRenderPass GetClearRenderPass() const { return m_clear_render_pass; }

  void Unbind();
  void TransitionForRender();
  void PrepareForRenderPass();

  void SetAndClear(const VkRect2D& rect, const VkClearValue& color_value,
                   const VkClearValue& depth_value);
  // mv_attachment: the temporal upscaler's motion vectors, a second colour target (RG16F)
  static VKFramebuffer* Create(VKTexture* color_attachments, VKTexture* depth_attachment,
                               VKTexture* mv_attachment = nullptr);

protected:
  VkFramebuffer m_fb;
  VkRenderPass m_load_render_pass;
  VkRenderPass m_discard_render_pass;
  VkRenderPass m_clear_render_pass;
};

}  // namespace Vulkan
