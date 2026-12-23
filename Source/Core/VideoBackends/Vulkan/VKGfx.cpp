// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Vulkan/VKGfx.h"

#include <cstddef>
#include <cstdio>
#include <retro_miscellaneous.h>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "VideoBackends/Vulkan/CommandBufferManager.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VKPipeline.h"
#include "VideoBackends/Vulkan/VKShader.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoBackends/Vulkan/VKVertexFormat.h"

#include "VideoBackends/Vulkan/VKBoundingBox.h"
#include "VideoBackends/Vulkan/VKPerfQuery.h"
#include "VideoBackends/Vulkan/VKVertexManager.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FrameOutput.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfig.h"

/* The calls this backend takes from VideoCommon, made the ones in use by InstallGfxOps */
static struct gfx_backend_ops s_gfx_ops;

namespace Vulkan
{
VKGfx::VKGfx(FrameOutput* output, float backbuffer_scale)
    : m_output(output), m_backbuffer_scale(backbuffer_scale)
{
  g_video_backend_kind = VIDEO_BACKEND_VULKAN;
  InstallGfxOps();
  UpdateActiveConfig();
  for (SamplerState& sampler_state : m_sampler_states)
    sampler_state = RenderState::GetPointSamplerState();

  // Various initialization routines will have executed commands on the command buffer.
  // Execute what we have done before beginning the first frame.
  ExecuteCommandBuffer(true, false);
}

VKGfx::~VKGfx()
{
  FrameOutputDelete(m_output);
}

bool VKGfx::IsHeadless() const
{
  return m_output == nullptr;
}

AbstractTexture* VKGfx::CreateTexture(const TextureConfig& config,
                                                      std::string_view name)
{
  return VKTexture::Create(config, name);
}

AbstractStagingTexture* VKGfx::CreateStagingTexture(StagingTextureType type,
                                                                    const TextureConfig& config)
{
  return VKStagingTexture::Create(type, config);
}

AbstractShader*
VKGfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                              std::string_view name)
{
  return VKShader::CreateFromSource(stage, source, name);
}

AbstractShader* VKGfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn,
                                             const void* arg, std::string_view name)
{
  return VKShader::CreateFromBuild(stage, fn, arg, name);
}

AbstractShader* VKGfx::CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                              size_t length, std::string_view name)
{
  return VKShader::CreateFromBinary(stage, data, length, name);
}

NativeVertexFormat*
VKGfx::CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl)
{
  return new VertexFormat(vtx_decl);
}

AbstractPipeline* VKGfx::CreatePipeline(const AbstractPipelineConfig& config,
                                                        const void* cache_data,
                                                        size_t cache_data_length)
{
  return VKPipeline::Create(config);
}

AbstractFramebuffer*
VKGfx::CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment)
{
  return VKFramebuffer::Create(static_cast<VKTexture*>(color_attachment),
                               static_cast<VKTexture*>(depth_attachment));
}

void VKGfx::SetPipeline(const AbstractPipeline* pipeline)
{
  StateTracker::GetInstance()->SetPipeline(static_cast<const VKPipeline*>(pipeline));
}

/* All of it in the init command buffer, which runs before the draws: no render pass ends for
 * it. The scratch texture is used there alone, and the destination is new or from the pool,
 * whose textures this command buffer's draws do not use, so the layouts each tracks hold. */
bool VKGfx::DecodeTextureAhead(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                               u32 groups_x, u32 groups_y, AbstractTexture* scratch,
                               AbstractTexture* dst, const MathUtil::Rectangle<int>& rect,
                               u32 dst_level)
{
  const VkCommandBuffer cb = g_command_buffer_mgr->GetCurrentInitCommandBuffer();
  StateTracker* const state = StateTracker::GetInstance();
  VKTexture* const src_texture = static_cast<VKTexture*>(scratch);
  VKTexture* const dst_texture = static_cast<VKTexture*>(dst);
  const VkImageCopy image_copy = {
      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      {rect.left, rect.top, 0},
      {VK_IMAGE_ASPECT_COLOR_BIT, dst_level, 0, 1},
      {rect.left, rect.top, 0},
      {static_cast<uint32_t>(rect.GetWidth()), static_cast<uint32_t>(rect.GetHeight()), 1}};

  (void)groupsize_x;
  (void)groupsize_y;
  state->SetImageTexture(0, src_texture->GetView());
  src_texture->TransitionToLayout(cb, VKTexture::ComputeImageLayout::WriteOnly);
  state->SetComputeShader(static_cast<const VKShader*>(shader));
  if (!state->BindComputeIn(cb))
    return false;
  vkCmdDispatch(cb, groups_x, groups_y, 1);
  src_texture->TransitionToLayout(cb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  dst_texture->TransitionToLayout(cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vkCmdCopyImage(cb, src_texture->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 dst_texture->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &image_copy);
  dst_texture->TransitionToLayout(cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  state->SetImageTexture(0, VK_NULL_HANDLE);
  return true;
}

void VKGfx::SetDrawState(const RasterizationState& rasterization, const DepthState& depth,
                         const BlendingState& blending)
{
  u32 state, blend;
  VKPipeline::GetDrawState(rasterization, depth, blending, &state, &blend);
  StateTracker::GetInstance()->SetDrawState(state, blend);
}

void VKGfx::ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool color_enable,
                        bool alpha_enable, bool z_enable, u32 color, u32 z)
{
  VkRect2D target_vk_rc = {
      {target_rc.left, target_rc.top},
      {static_cast<uint32_t>(target_rc.GetWidth()), static_cast<uint32_t>(target_rc.GetHeight())}};

  // Convert RGBA8 -> floating-point values.
  VkClearValue clear_color_value = {};
  VkClearValue clear_depth_value = {};
  clear_color_value.color.float32[0] = static_cast<float>((color >> 16) & 0xFF) / 255.0f;
  clear_color_value.color.float32[1] = static_cast<float>((color >> 8) & 0xFF) / 255.0f;
  clear_color_value.color.float32[2] = static_cast<float>((color >> 0) & 0xFF) / 255.0f;
  clear_color_value.color.float32[3] = static_cast<float>((color >> 24) & 0xFF) / 255.0f;
  clear_depth_value.depthStencil.depth = static_cast<float>(z & 0xFFFFFF) / 16777216.0f;
  if (!g_backend_info.bSupportsReversedDepthRange)
    clear_depth_value.depthStencil.depth = 1.0f - clear_depth_value.depthStencil.depth;

  // If we're not in a render pass (start of the frame), we can use a clear render pass
  // to discard the data, rather than loading and then clearing.
  bool use_clear_attachments = (color_enable && alpha_enable) || z_enable;
  bool use_clear_render_pass =
      !StateTracker::GetInstance()->InRenderPass() && color_enable && alpha_enable && z_enable;

  // The NVIDIA Vulkan driver causes the GPU to lock up, or throw exceptions if MSAA is enabled,
  // a non-full clear rect is specified, and a clear loadop or vkCmdClearAttachments is used.
  if (g_ActiveConfig.iMultisamples > 1 &&
      DriverDetails::HasBug(DriverDetails::BUG_BROKEN_MSAA_CLEAR))
  {
    use_clear_render_pass = false;
    use_clear_attachments = false;
  }

  // This path cannot be used if the driver implementation doesn't guarantee pixels with no drawn
  // geometry in "this" renderpass won't be cleared
  if (DriverDetails::HasBug(DriverDetails::BUG_BROKEN_CLEAR_LOADOP_RENDERPASS))
    use_clear_render_pass = false;

  auto* vk_frame_buffer = static_cast<VKFramebuffer*>(m_current_framebuffer);

  // Fastest path: Use a render pass to clear the buffers.
  if (use_clear_render_pass)
  {
    vk_frame_buffer->SetAndClear(target_vk_rc, clear_color_value, clear_depth_value);
    return;
  }

  // Fast path: Use vkCmdClearAttachments to clear the buffers within a render path
  // We can't use this when preserving alpha but clearing color.
  if (use_clear_attachments)
  {
    /* colour, then depth, then the motion vectors with either: no motion where nothing is
     * drawn over what was cleared */
    VkClearAttachment clear_attachments[3];
    u32 num_clear_attachments = 0;
    const bool clear_motion = vk_frame_buffer->GetMotionVectorAttachment() &&
                              ((color_enable && alpha_enable) || z_enable);
    if (color_enable && alpha_enable)
    {
      VkClearAttachment clear_attachment;
      clear_attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      clear_attachment.colorAttachment = 0;
      clear_attachment.clearValue = clear_color_value;
      clear_attachments[num_clear_attachments++] = clear_attachment;
      color_enable = false;
      alpha_enable = false;
    }
    if (z_enable)
    {
      VkClearAttachment clear_attachment;
      clear_attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      clear_attachment.colorAttachment = 0;
      clear_attachment.clearValue = clear_depth_value;
      clear_attachments[num_clear_attachments++] = clear_attachment;
      z_enable = false;
    }
    if (clear_motion)
    {
      VkClearAttachment clear_attachment;
      clear_attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      clear_attachment.colorAttachment = 1;
      clear_attachment.clearValue = VkClearValue{};
      clear_attachments[num_clear_attachments++] = clear_attachment;
    }
    if (num_clear_attachments)
    {
      VkClearRect vk_rect = {target_vk_rc, 0, g_framebuffer_manager->GetEFBLayers()};
      if (!StateTracker::GetInstance()->IsWithinRenderArea(
              target_vk_rc.offset.x, target_vk_rc.offset.y, target_vk_rc.extent.width,
              target_vk_rc.extent.height))
      {
        StateTracker::GetInstance()->EndClearRenderPass();
      }
      StateTracker::GetInstance()->BeginRenderPass();

      vkCmdClearAttachments(g_command_buffer_mgr->GetCurrentCommandBuffer(),
                            num_clear_attachments, clear_attachments, 1, &vk_rect);
    }
  }

  // Anything left over for the slow path?
  if (!color_enable && !alpha_enable && !z_enable)
    return;

  BaseClearRegion(target_rc, color_enable, alpha_enable, z_enable, color, z);
}

void VKGfx::Flush()
{
  ExecuteCommandBuffer(true, false);
}

void VKGfx::WaitForGPUIdle()
{
  ExecuteCommandBuffer(false, true);
}

bool VKGfx::BindBackbuffer(const ClearColor& clear_color)
{
  AbstractFramebuffer* fb;

  StateTracker::GetInstance()->EndRenderPass();
  g_command_buffer_mgr->WaitForWorkerThreadIdle();

  /* the output makes its image ready to draw into, outside a render pass */
  fb = m_output->Acquire();
  if (!fb)
    return false;
  SetAndClearFramebuffer(fb, clear_color);
  return true;
}

void VKGfx::PresentBackbuffer()
{
  /* the output leaves its image readable, submits and hands it on */
  StateTracker::GetInstance()->EndRenderPass();
  m_output->Present();

  // New cmdbuffer, so invalidate state.
  StateTracker::GetInstance()->InvalidateCachedState();
}

bool VKGfx::PresentTexture(const AbstractTexture* texture, u32 width, u32 height)
{
  bool presented;

  /* the output makes the texture readable outside a render pass, submits
   * on this thread and hands it on */
  StateTracker::GetInstance()->EndRenderPass();
  g_command_buffer_mgr->WaitForWorkerThreadIdle();
  presented = m_output->PresentTexture(texture, width, height);
  StateTracker::GetInstance()->InvalidateCachedState();
  return presented;
}

bool VKGfx::IsTextureHeld(const AbstractTexture* texture)
{
  return m_output->IsTextureHeld(texture);
}

void VKGfx::ExecuteCommandBuffer(bool submit_off_thread, bool wait_for_completion)
{
  StateTracker::GetInstance()->EndRenderPass();

  g_command_buffer_mgr->SubmitCommandBuffer(submit_off_thread, wait_for_completion);

  StateTracker::GetInstance()->InvalidateCachedState();
}

void VKGfx::OnConfigChanged(u32 bits)
{
  BaseOnConfigChanged(bits);

  if (bits & CONFIG_CHANGE_BIT_HOST_CONFIG)
    g_object_cache->ReloadPipelineCache();

  // Wipe sampler cache if force texture filtering or anisotropy changes.
  if (bits & (CONFIG_CHANGE_BIT_ANISOTROPY | CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING))
  {
    ExecuteCommandBuffer(false, true);
    ResetSamplerStates();
  }
}

void VKGfx::BindFramebuffer(VKFramebuffer* fb)
{
  StateTracker::GetInstance()->EndRenderPass();

  // Shouldn't be bound as a texture.
  fb->Unbind();

  fb->TransitionForRender();
  StateTracker::GetInstance()->SetFramebuffer(fb);
  m_current_framebuffer = fb;
}

void VKGfx::SetFramebuffer(AbstractFramebuffer* framebuffer)
{
  if (m_current_framebuffer == framebuffer)
    return;

  VKFramebuffer* vkfb = static_cast<VKFramebuffer*>(framebuffer);
  BindFramebuffer(vkfb);
}

void VKGfx::SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  if (m_current_framebuffer == framebuffer)
    return;

  VKFramebuffer* vkfb = static_cast<VKFramebuffer*>(framebuffer);
  BindFramebuffer(vkfb);

  // If we're discarding, begin the discard pass, then switch to a load pass.
  // This way if the command buffer is flushed, we don't start another discard pass.
  StateTracker::GetInstance()->BeginDiscardRenderPass();
}

void VKGfx::SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value,
                                   float depth_value)
{
  VKFramebuffer* vkfb = static_cast<VKFramebuffer*>(framebuffer);
  BindFramebuffer(vkfb);

  VkClearValue clear_color_value;
  std::memcpy(clear_color_value.color.float32, color_value,
              sizeof(clear_color_value.color.float32));
  VkClearValue clear_depth_value;
  clear_depth_value.depthStencil.depth = depth_value;
  clear_depth_value.depthStencil.stencil = 0;
  vkfb->SetAndClear(vkfb->GetRect(), clear_color_value, clear_depth_value);
}

void VKGfx::SetTexture(u32 index, const AbstractTexture* texture)
{
  // Texture should always be in SHADER_READ_ONLY layout prior to use.
  // This is so we don't need to transition during render passes.
  const VKTexture* tex = static_cast<const VKTexture*>(texture);
  if (tex)
  {
    if (tex->GetLayout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    {
      if (StateTracker::GetInstance()->InRenderPass())
      {
        WARN_LOG(VIDEO, "Transitioning image in render pass in VKGfx::SetTexture()");
        StateTracker::GetInstance()->EndRenderPass();
      }

      tex->TransitionToLayout(g_command_buffer_mgr->GetCurrentCommandBuffer(),
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    StateTracker::GetInstance()->SetTexture(index, tex->GetView());
  }
  else
  {
    StateTracker::GetInstance()->SetTexture(0, VK_NULL_HANDLE);
  }
}

void VKGfx::SetSamplerState(u32 index, const SamplerState& state)
{
  // Skip lookup if the state hasn't changed.
  if (m_sampler_states[index] == state)
    return;

  // Look up new state and replace in state tracker.
  VkSampler sampler = g_object_cache->GetSampler(state);
  if (sampler == VK_NULL_HANDLE)
  {
    ERROR_LOG(VIDEO, "Failed to create sampler");
    sampler = g_object_cache->GetPointSampler();
  }

  StateTracker::GetInstance()->SetSampler(index, sampler);
  m_sampler_states[index] = state;
}

void VKGfx::SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write)
{
  VKTexture* vk_texture = static_cast<VKTexture*>(texture);
  if (vk_texture)
  {
    StateTracker::GetInstance()->EndRenderPass();
    StateTracker::GetInstance()->SetImageTexture(index, vk_texture->GetView());
    vk_texture->TransitionToLayout(g_command_buffer_mgr->GetCurrentCommandBuffer(),
                                   read ? (write ? VKTexture::ComputeImageLayout::ReadWrite :
                                                   VKTexture::ComputeImageLayout::ReadOnly) :
                                          VKTexture::ComputeImageLayout::WriteOnly);
  }
  else
  {
    StateTracker::GetInstance()->SetImageTexture(index, VK_NULL_HANDLE);
  }
}

void VKGfx::UnbindTexture(const AbstractTexture* texture)
{
  StateTracker::GetInstance()->UnbindTexture(static_cast<const VKTexture*>(texture)->GetView());
}

void VKGfx::ResetSamplerStates()
{
  // Invalidate all sampler states, next draw will re-initialize them.
  for (u32 i = 0; i < ARRAY_SIZE(m_sampler_states); i++)
  {
    m_sampler_states[i] = RenderState::GetPointSamplerState();
    StateTracker::GetInstance()->SetSampler(i, g_object_cache->GetPointSampler());
  }

  // Invalidate all sampler objects (some will be unused now).
  g_object_cache->ClearSamplerCache();
}

void VKGfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  VkRect2D scissor = {{rc.left, rc.top},
                      {static_cast<u32>(rc.GetWidth()), static_cast<u32>(rc.GetHeight())}};

  // See Vulkan spec for vkCmdSetScissor:
  // The x and y members of offset must be greater than or equal to 0.
  if (scissor.offset.x < 0)
  {
    scissor.extent.width -= -scissor.offset.x;
    scissor.offset.x = 0;
  }
  if (scissor.offset.y < 0)
  {
    scissor.extent.height -= -scissor.offset.y;
    scissor.offset.y = 0;
  }
  StateTracker::GetInstance()->SetScissor(scissor);
}

void VKGfx::SetViewport(float x, float y, float width, float height, float near_depth,
                        float far_depth)
{
  VkViewport viewport = {x, y, width, height, near_depth, far_depth};
  StateTracker::GetInstance()->SetViewport(viewport);
}

void VKGfx::Draw(u32 base_vertex, u32 num_vertices)
{
  if (!StateTracker::GetInstance()->Bind())
    return;

  vkCmdDraw(g_command_buffer_mgr->GetCurrentCommandBuffer(), num_vertices, 1, base_vertex, 0);
}

void VKGfx::DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
  if (!StateTracker::GetInstance()->Bind())
    return;

  vkCmdDrawIndexed(g_command_buffer_mgr->GetCurrentCommandBuffer(), num_indices, 1, base_index,
                   base_vertex, 0);
}

void VKGfx::DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                                  u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z)
{
  StateTracker::GetInstance()->SetComputeShader(static_cast<const VKShader*>(shader));
  if (StateTracker::GetInstance()->BindCompute())
    vkCmdDispatch(g_command_buffer_mgr->GetCurrentCommandBuffer(), groups_x, groups_y, groups_z);
}

SurfaceInfo VKGfx::GetSurfaceInfo() const
{
  return {m_output ? m_output->GetWidth() : 1u, m_output ? m_output->GetHeight() : 0u,
          m_backbuffer_scale,
          m_output ? m_output->GetFormat() : AbstractTextureFormat::Undefined};
}

}  // namespace Vulkan

/* The backend interface's calls into this backend (VideoCommon/GfxBackend.h) */
extern "C" {
static void vk_set_pipeline(struct gfx_device* self, const struct gfx_pipeline* pipeline)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetPipeline(reinterpret_cast<const AbstractPipeline*>(pipeline));
}

static void vk_set_draw_state(struct gfx_device* self, uint32_t rasterization, uint32_t depth,
                              uint32_t blending)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetDrawState(RasterizationState::FromHex(rasterization), DepthState::FromHex(depth),
                     BlendingState::FromHex(blending));
}

static void vk_set_texture(struct gfx_device* self, uint32_t index,
                           const struct gfx_texture* texture)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetTexture(index, reinterpret_cast<const AbstractTexture*>(texture));
}

static void vk_set_sampler_state(struct gfx_device* self, uint32_t index,
                                 const struct gfx_sampler_state* state)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetSamplerState(index, *reinterpret_cast<const SamplerState*>(state));
}

static void vk_upload_uniforms(struct gfx_vertex_manager* self)
{
  static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))->UploadUniforms();
}

static float (*vk_map_motion_vectors(struct gfx_vertex_manager* self, uint32_t size))[4]
{
  return static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->MapMotionVectors(size);
}

static void vk_commit_motion_vectors(struct gfx_vertex_manager* self, uint32_t size)
{
  static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->CommitMotionVectors(size);
}

static void vk_commit_buffer(struct gfx_vertex_manager* self, uint32_t num_vertices,
                             uint32_t vertex_stride, uint32_t num_indices,
                             uint32_t* out_base_vertex, uint32_t* out_base_index)
{
  static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->CommitBuffer(num_vertices, vertex_stride, num_indices, out_base_vertex, out_base_index);
}

static void vk_draw_indexed(struct gfx_device* self, uint32_t base_index, uint32_t num_indices,
                            uint32_t base_vertex)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DrawIndexed(base_index, num_indices, base_vertex);
}

static void vk_draw(struct gfx_device* self, uint32_t base_vertex, uint32_t num_vertices)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->Draw(base_vertex, num_vertices);
}

static void vk_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->ResetBuffer(vertex_stride);
}

static void vk_enable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->EnableQuery(static_cast<PerfQueryGroup>(group));
}

static void vk_disable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->DisableQuery(static_cast<PerfQueryGroup>(group));
}

static void vk_set_viewport(struct gfx_device* self, float x, float y, float width, float height,
                            float near_depth, float far_depth)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetViewport(x, y, width, height, near_depth, far_depth);
}

static void vk_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetScissorRect(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect));
}

static void vk_set_compute_image_texture(struct gfx_device* self, uint32_t index,
                                         struct gfx_texture* texture, bool read, bool write)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetComputeImageTexture(index, reinterpret_cast<AbstractTexture*>(texture), read, write);
}

static void vk_unbind_texture(struct gfx_device* self, const struct gfx_texture* texture)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->UnbindTexture(reinterpret_cast<const AbstractTexture*>(texture));
}

static void vk_set_framebuffer(struct gfx_device* self, struct gfx_framebuffer* framebuffer)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void vk_set_and_discard_framebuffer(struct gfx_device* self,
                                           struct gfx_framebuffer* framebuffer)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndDiscardFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void vk_set_and_clear_framebuffer(struct gfx_device* self,
                                         struct gfx_framebuffer* framebuffer, const float* color,
                                         float depth)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndClearFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer),
                               *reinterpret_cast<const ClearColor*>(color), depth);
}

static void vk_clear_region(struct gfx_device* self, const struct gfx_rect* rect, bool color_enable,
                            bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ClearRegion(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), color_enable,
                    alpha_enable, z_enable, color, z);
}

static void vk_dispatch_compute_shader(struct gfx_device* self, const struct gfx_shader* shader,
                                       uint32_t groupsize_x, uint32_t groupsize_y,
                                       uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y,
                                       uint32_t groups_z)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DispatchComputeShader(reinterpret_cast<const AbstractShader*>(shader), groupsize_x,
                              groupsize_y, groupsize_z, groups_x, groups_y, groups_z);
}

static bool vk_decode_texture_ahead(struct gfx_device* self, const struct gfx_shader* shader,
                                    uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groups_x,
                                    uint32_t groups_y, struct gfx_texture* scratch,
                                    struct gfx_texture* dst, const struct gfx_rect* rect,
                                    uint32_t dst_level)
{
  return static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DecodeTextureAhead(reinterpret_cast<const AbstractShader*>(shader), groupsize_x,
                           groupsize_y, groups_x, groups_y,
                           reinterpret_cast<AbstractTexture*>(scratch),
                           reinterpret_cast<AbstractTexture*>(dst),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), dst_level);
}

static void vk_upload_utility_uniforms(struct gfx_vertex_manager* self, const void* uniforms,
                                       uint32_t uniforms_size)
{
  static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadUtilityUniforms(uniforms, uniforms_size);
}

static bool vk_upload_texel_buffer(struct gfx_vertex_manager* self, const void* data,
                                   uint32_t data_size, uint32_t format, uint32_t* out_offset)
{
  return static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset);
}

static bool vk_upload_texel_buffer_palette(struct gfx_vertex_manager* self, const void* data,
                                           uint32_t data_size, uint32_t format,
                                           uint32_t* out_offset, const void* palette_data,
                                           uint32_t palette_size, uint32_t palette_format,
                                           uint32_t* out_palette_offset)
{
  return static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset,
                          palette_data, palette_size,
                          static_cast<TexelBufferFormat>(palette_format), out_palette_offset);
}

static bool vk_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  return static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->BindBackbuffer(*reinterpret_cast<const ClearColor*>(clear_color));
}

static void vk_present_backbuffer(struct gfx_device* self)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))->PresentBackbuffer();
}

static bool vk_present_texture(struct gfx_device* self, const struct gfx_texture* texture,
                               uint32_t width, uint32_t height)
{
  return static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->PresentTexture(reinterpret_cast<const AbstractTexture*>(texture), width, height);
}

static bool vk_is_texture_held(struct gfx_device* self, const struct gfx_texture* texture)
{
  return static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->IsTextureHeld(reinterpret_cast<const AbstractTexture*>(texture));
}

static void vk_flush(struct gfx_device* self)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))->Flush();
}

static void vk_wait_for_gpu_idle(struct gfx_device* self)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))->WaitForGPUIdle();
}

static struct gfx_surface_info vk_get_surface_info(const struct gfx_device* self)
{
  return GfxSurfaceInfo(
      static_cast<const Vulkan::VKGfx*>(reinterpret_cast<const AbstractGfx*>(self))
          ->GetSurfaceInfo());
}

static void vk_on_config_changed(struct gfx_device* self, uint32_t changed_bits)
{
  static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))->OnConfigChanged(changed_bits);
}

static bool vk_is_headless(const struct gfx_device* self)
{
  return static_cast<const Vulkan::VKGfx*>(reinterpret_cast<const AbstractGfx*>(self))
      ->IsHeadless();
}

static struct gfx_texture* vk_create_texture(struct gfx_device* self,
                                             const struct gfx_texture_config* config,
                                             const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_texture*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateTexture(*reinterpret_cast<const TextureConfig*>(config),
                          std::string_view(name, name_len)));
}

static struct gfx_staging_texture*
vk_create_staging_texture(struct gfx_device* self, uint32_t type,
                          const struct gfx_texture_config* config)
{
  return reinterpret_cast<struct gfx_staging_texture*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateStagingTexture(static_cast<StagingTextureType>(type),
                                 *reinterpret_cast<const TextureConfig*>(config)));
}

static struct gfx_framebuffer* vk_create_framebuffer(struct gfx_device* self,
                                                     struct gfx_texture* color_attachment,
                                                     struct gfx_texture* depth_attachment)
{
  return reinterpret_cast<struct gfx_framebuffer*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateFramebuffer(reinterpret_cast<AbstractTexture*>(color_attachment),
                              reinterpret_cast<AbstractTexture*>(depth_attachment)));
}

static struct gfx_framebuffer* vk_create_framebuffer_mv(struct gfx_device* self,
                                                        struct gfx_texture* color_attachment,
                                                        struct gfx_texture* depth_attachment,
                                                        struct gfx_texture* mv_attachment)
{
  (void)self;
  return reinterpret_cast<struct gfx_framebuffer*>(
      Vulkan::VKFramebuffer::Create(reinterpret_cast<Vulkan::VKTexture*>(color_attachment),
                                    reinterpret_cast<Vulkan::VKTexture*>(depth_attachment),
                                    reinterpret_cast<Vulkan::VKTexture*>(mv_attachment)));
}

static struct gfx_shader* vk_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                       struct shader_code* source, const char* name,
                                                       size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromSource(static_cast<ShaderStage>(stage),
                                   reinterpret_cast<ShaderCode*>(source),
                                   std::string_view(name, name_len)));
}

static struct gfx_shader* vk_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                      shader_build_fn fn, const void* arg,
                                                      const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBuild(static_cast<ShaderStage>(stage), fn, arg,
                                  std::string_view(name, name_len)));
}

static struct gfx_shader* vk_create_shader_from_binary(struct gfx_device* self, uint32_t stage,
                                                       const void* data, size_t length,
                                                       const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBinary(static_cast<ShaderStage>(stage), data, length,
                                   std::string_view(name, name_len)));
}

static struct gfx_vertex_format* vk_create_vertex_format(struct gfx_device* self,
                                                         const struct gfx_vertex_decl* decl)
{
  return reinterpret_cast<struct gfx_vertex_format*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateNativeVertexFormat(*reinterpret_cast<const PortableVertexDeclaration*>(decl)));
}

static struct gfx_pipeline* vk_create_pipeline(struct gfx_device* self,
                                               const struct gfx_pipeline_config* config,
                                               const void* cache_data, size_t cache_data_length)
{
  return reinterpret_cast<struct gfx_pipeline*>(
      static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreatePipeline(*reinterpret_cast<const AbstractPipelineConfig*>(config), cache_data,
                           cache_data_length));
}

static void vk_texture_delete(struct gfx_texture* texture)
{
  delete static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture));
}

static void vk_texture_copy_rectangle(struct gfx_texture* texture, const struct gfx_texture* src,
                                      const struct gfx_rect* src_rect, uint32_t src_layer,
                                      uint32_t src_level, const struct gfx_rect* dst_rect,
                                      uint32_t dst_layer, uint32_t dst_level)
{
  static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->CopyRectangleFromTexture(
          reinterpret_cast<const AbstractTexture*>(src),
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer, src_level,
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer, dst_level);
}

static void vk_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                               const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->ResolveFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), layer, level);
}

static void vk_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                            uint32_t height, uint32_t row_length, const uint8_t* buffer,
                            size_t buffer_size, uint32_t layer)
{
  static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->Load(level, width, height, row_length, buffer, buffer_size, layer);
}

static uint8_t* vk_texture_lend_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                                     uint32_t height, uint32_t row_length, size_t size,
                                     uint32_t layer)
{
  return static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->LendLoad(level, width, height, row_length, size, layer);
}

static void vk_texture_commit_load(struct gfx_texture* texture)
{
  static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))->CommitLoad();
}

static void vk_texture_finished_rendering(struct gfx_texture* texture)
{
  static_cast<Vulkan::VKTexture*>(reinterpret_cast<AbstractTexture*>(texture))->FinishedRendering();
}

static void vk_staging_delete(struct gfx_staging_texture* staging)
{
  delete static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging));
}

static void vk_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                         const struct gfx_texture* src,
                                         const struct gfx_rect* src_rect, uint32_t src_layer,
                                         uint32_t src_level, const struct gfx_rect* dst_rect)
{
  static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                        *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer,
                        src_level, *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect));
}

static void vk_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                       const struct gfx_rect* src_rect, struct gfx_texture* dst,
                                       const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                       uint32_t dst_level)
{
  static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyToTexture(*reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect),
                      reinterpret_cast<AbstractTexture*>(dst),
                      *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer,
                      dst_level);
}

static bool vk_staging_map(struct gfx_staging_texture* staging)
{
  return static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Map();
}

static void vk_staging_unmap(struct gfx_staging_texture* staging)
{
  static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Unmap();
}

static void vk_staging_flush(struct gfx_staging_texture* staging)
{
  static_cast<Vulkan::VKStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Flush();
}

static void vk_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete static_cast<Vulkan::VKFramebuffer*>(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void vk_shader_delete(struct gfx_shader* shader)
{
  delete static_cast<Vulkan::VKShader*>(reinterpret_cast<AbstractShader*>(shader));
}

static const uint8_t* vk_shader_get_binary(const struct gfx_shader* shader, size_t* size)
{
  return static_cast<const Vulkan::VKShader*>(reinterpret_cast<const AbstractShader*>(shader))
      ->GetBinary(size);
}

static void vk_pipeline_delete(struct gfx_pipeline* pipeline)
{
  delete static_cast<Vulkan::VKPipeline*>(reinterpret_cast<AbstractPipeline*>(pipeline));
}

static void vk_vertex_format_delete(struct gfx_vertex_format* format)
{
  delete static_cast<Vulkan::VertexFormat*>(reinterpret_cast<NativeVertexFormat*>(format));
}

static void vk_device_delete(struct gfx_device* self)
{
  delete static_cast<Vulkan::VKGfx*>(reinterpret_cast<AbstractGfx*>(self));
}

static void vk_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self));
}

static bool vk_vertex_manager_initialize(struct gfx_vertex_manager* self)
{
  return static_cast<Vulkan::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->Initialize();
}

static void vk_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete static_cast<Vulkan::VKBoundingBox*>(reinterpret_cast<BoundingBox*>(self));
}

static bool vk_bounding_box_initialize(struct gfx_bounding_box* self)
{
  return static_cast<Vulkan::VKBoundingBox*>(reinterpret_cast<BoundingBox*>(self))->Initialize();
}

static void vk_bounding_box_read(struct gfx_bounding_box* self, uint32_t index, uint32_t length,
                                 int32_t* values)
{
  static_cast<Vulkan::VKBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Read(index, length, values);
}

static void vk_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                  const int32_t* values, uint32_t length)
{
  static_cast<Vulkan::VKBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Write(index, values, length);
}

static void vk_perf_query_delete(struct gfx_perf_query* self)
{
  delete static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self));
}

static bool vk_perf_query_initialize(struct gfx_perf_query* self)
{
  return static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->Initialize();
}

static void vk_reset_query(struct gfx_perf_query* self)
{
  static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->ResetQuery();
}

static uint32_t vk_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  return static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->GetQueryResult(static_cast<PerfQueryType>(type));
}

static void vk_flush_results(struct gfx_perf_query* self)
{
  static_cast<Vulkan::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->FlushResults();
}

static bool vk_is_flushed(const struct gfx_perf_query* self)
{
  return static_cast<const Vulkan::PerfQuery*>(reinterpret_cast<const PerfQueryBase*>(self))
      ->IsFlushed();
}
}

/* Makes this backend the one VideoCommon calls */
void Vulkan::InstallGfxOps()
{
  struct gfx_backend_ops ops = gfx_default_ops;
  ops.set_pipeline = vk_set_pipeline;
  ops.set_draw_state = vk_set_draw_state;
  ops.set_texture = vk_set_texture;
  ops.set_sampler_state = vk_set_sampler_state;
  ops.upload_uniforms = vk_upload_uniforms;
  ops.commit_buffer = vk_commit_buffer;
  ops.draw_indexed = vk_draw_indexed;
  ops.draw = vk_draw;
  ops.reset_buffer = vk_reset_buffer;
  ops.enable_query = vk_enable_query;
  ops.disable_query = vk_disable_query;
  ops.set_viewport = vk_set_viewport;
  ops.set_scissor_rect = vk_set_scissor_rect;
  ops.set_compute_image_texture = vk_set_compute_image_texture;
  ops.unbind_texture = vk_unbind_texture;
  ops.set_framebuffer = vk_set_framebuffer;
  ops.set_and_discard_framebuffer = vk_set_and_discard_framebuffer;
  ops.set_and_clear_framebuffer = vk_set_and_clear_framebuffer;
  ops.clear_region = vk_clear_region;
  ops.dispatch_compute_shader = vk_dispatch_compute_shader;
  ops.decode_texture_ahead = vk_decode_texture_ahead;
  ops.upload_utility_uniforms = vk_upload_utility_uniforms;
  ops.upload_texel_buffer = vk_upload_texel_buffer;
  ops.upload_texel_buffer_palette = vk_upload_texel_buffer_palette;
  ops.bind_backbuffer = vk_bind_backbuffer;
  ops.present_backbuffer = vk_present_backbuffer;
  ops.present_texture = vk_present_texture;
  ops.is_texture_held = vk_is_texture_held;
  ops.flush = vk_flush;
  ops.wait_for_gpu_idle = vk_wait_for_gpu_idle;
  ops.get_surface_info = vk_get_surface_info;
  ops.on_config_changed = vk_on_config_changed;
  ops.is_headless = vk_is_headless;
  ops.create_texture = vk_create_texture;
  ops.create_staging_texture = vk_create_staging_texture;
  ops.create_framebuffer = vk_create_framebuffer;
  if (g_backend_info.bSupportsMotionVectors)
  {
    ops.create_framebuffer_mv = vk_create_framebuffer_mv;
    ops.map_motion_vectors = vk_map_motion_vectors;
    ops.commit_motion_vectors = vk_commit_motion_vectors;
  }
  ops.create_shader_from_source = vk_create_shader_from_source;
  ops.create_shader_from_build = vk_create_shader_from_build;
  ops.create_shader_from_binary = vk_create_shader_from_binary;
  ops.create_vertex_format = vk_create_vertex_format;
  ops.create_pipeline = vk_create_pipeline;
  ops.texture_delete = vk_texture_delete;
  ops.texture_copy_rectangle = vk_texture_copy_rectangle;
  ops.texture_resolve = vk_texture_resolve;
  ops.texture_load = vk_texture_load;
  ops.texture_lend_load = vk_texture_lend_load;
  ops.texture_commit_load = vk_texture_commit_load;
  ops.texture_finished_rendering = vk_texture_finished_rendering;
  ops.staging_delete = vk_staging_delete;
  ops.staging_copy_from_texture = vk_staging_copy_from_texture;
  ops.staging_copy_to_texture = vk_staging_copy_to_texture;
  ops.staging_map = vk_staging_map;
  ops.staging_unmap = vk_staging_unmap;
  ops.staging_flush = vk_staging_flush;
  ops.framebuffer_delete = vk_framebuffer_delete;
  ops.shader_delete = vk_shader_delete;
  ops.shader_get_binary = vk_shader_get_binary;
  ops.pipeline_delete = vk_pipeline_delete;
  ops.vertex_format_delete = vk_vertex_format_delete;
  ops.device_delete = vk_device_delete;
  ops.vertex_manager_delete = vk_vertex_manager_delete;
  ops.vertex_manager_initialize = vk_vertex_manager_initialize;
  ops.bounding_box_delete = vk_bounding_box_delete;
  ops.bounding_box_initialize = vk_bounding_box_initialize;
  ops.bounding_box_read = vk_bounding_box_read;
  ops.bounding_box_write = vk_bounding_box_write;
  ops.perf_query_delete = vk_perf_query_delete;
  ops.perf_query_initialize = vk_perf_query_initialize;
  ops.reset_query = vk_reset_query;
  ops.get_query_result = vk_get_query_result;
  ops.flush_results = vk_flush_results;
  ops.is_flushed = vk_is_flushed;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
