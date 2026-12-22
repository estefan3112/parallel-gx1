// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D12/D3D12Gfx.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/Log.h"

#include "VideoBackends/D3D12/Common.h"
#include "VideoBackends/D3D12/D3D12BoundingBox.h"
#include "VideoBackends/D3D12/D3D12PerfQuery.h"
#include "VideoBackends/D3D12/D3D12VertexManager.h"
#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoBackends/D3D12/DX12Pipeline.h"
#include "VideoBackends/D3D12/DX12Shader.h"
#include "VideoBackends/D3D12/DX12Texture.h"
#include "VideoBackends/D3D12/DX12VertexFormat.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/FrameOutput.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfig.h"

/* The calls this backend takes from VideoCommon, made the ones in use by InstallGfxOps */
static struct gfx_backend_ops s_gfx_ops;

namespace DX12
{
static bool UsesDynamicVertexLoader(const AbstractPipeline* pipeline)
{
  const AbstractPipelineUsage usage = static_cast<const DXPipeline*>(pipeline)->GetUsage();
  return (g_backend_info.bSupportsDynamicVertexLoader && usage == AbstractPipelineUsage::GXUber) ||
         (g_ActiveConfig.UseVSForLinePointExpand() && usage != AbstractPipelineUsage::Utility);
}

Gfx::Gfx(FrameOutput* output, float backbuffer_scale)
    : m_backbuffer_scale(backbuffer_scale), m_output(output)
{
  g_video_backend_kind = VIDEO_BACKEND_D3D12;
  InstallGfxOps();
  m_state.root_signature = g_dx_context->GetGXRootSignature();

  for (u32 i = 0; i < VideoCommon::MAX_PIXEL_SHADER_SAMPLERS; i++)
  {
    m_state.textures[i].ptr = g_dx_context->GetNullSRVDescriptor().cpu_handle.ptr;
    m_state.samplers.states[i] = RenderState::GetPointSamplerState();
  }
}

Gfx::~Gfx()
{
  FrameOutputDelete(m_output);
}

bool Gfx::IsHeadless() const
{
  return !m_output;
}

AbstractTexture* Gfx::CreateTexture(const TextureConfig& config,
                                                    std::string_view name)
{
  return DXTexture::Create(config, name);
}

AbstractStagingTexture* Gfx::CreateStagingTexture(StagingTextureType type,
                                                                  const TextureConfig& config)
{
  return DXStagingTexture::Create(type, config);
}

AbstractFramebuffer*
Gfx::CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment)
{
  return DXFramebuffer::Create(static_cast<DXTexture*>(color_attachment),
                               static_cast<DXTexture*>(depth_attachment));
}

AbstractShader*
Gfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                            std::string_view name)
{
  return DXShader::CreateFromSource(stage, source, name);
}

AbstractShader* Gfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn,
                                           const void* arg, std::string_view name)
{
  return DXShader::CreateFromBuild(stage, fn, arg, name);
}

AbstractShader* Gfx::CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                            size_t length, std::string_view name)
{
  ShaderBinary bytecode;
  if (!ShaderBinaryCopy(&bytecode, data, length))
    return nullptr;
  return DXShader::CreateFromBytecode(stage, bytecode, name);
}

NativeVertexFormat*
Gfx::CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl)
{
  return new DXVertexFormat(vtx_decl);
}

AbstractPipeline* Gfx::CreatePipeline(const AbstractPipelineConfig& config,
                                                      const void* cache_data,
                                                      size_t cache_data_length)
{
  return DXPipeline::Create(config, cache_data, cache_data_length);
}

void Gfx::Flush()
{
  ExecuteCommandList(false);
}

void Gfx::WaitForGPUIdle()
{
  ExecuteCommandList(true);
}

void Gfx::ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool color_enable,
                      bool alpha_enable, bool z_enable, u32 color, u32 z)
{
  // Use a fast path without the shader if both color/alpha are enabled.
  const bool fast_color_clear = color_enable && alpha_enable;
  if (fast_color_clear || z_enable)
  {
    const D3D12_RECT d3d_clear_rc{target_rc.left, target_rc.top, target_rc.right, target_rc.bottom};
    auto* d3d_frame_buffer = static_cast<const DXFramebuffer*>(m_current_framebuffer);

    if (fast_color_clear)
    {
      d3d_frame_buffer->TransitionRenderTargets();

      const ClearColor clear_color = {static_cast<float>((color >> 16) & 0xFF) / 255.0f,
                                      static_cast<float>((color >> 8) & 0xFF) / 255.0f,
                                      static_cast<float>((color >> 0) & 0xFF) / 255.0f,
                                      static_cast<float>((color >> 24) & 0xFF) / 255.0f};
      d3d_frame_buffer->ClearRenderTargets(clear_color, &d3d_clear_rc);
      color_enable = false;
      alpha_enable = false;
    }

    if (z_enable)
    {
      static_cast<DXTexture*>(m_current_framebuffer->GetDepthAttachment())
          ->TransitionToState(D3D12_RESOURCE_STATE_DEPTH_WRITE);

      // D3D does not support reversed depth ranges.
      const float clear_depth = 1.0f - static_cast<float>(z & 0xFFFFFF) / 16777216.0f;
      d3d_frame_buffer->ClearDepth(clear_depth, &d3d_clear_rc);
      z_enable = false;
    }
  }

  // Anything left over, fall back to clear triangle.
  if (color_enable || alpha_enable || z_enable)
    BaseClearRegion(target_rc, color_enable, alpha_enable, z_enable, color, z);
}

void Gfx::SetPipeline(const AbstractPipeline* pipeline)
{
  const DXPipeline* dx_pipeline = static_cast<const DXPipeline*>(pipeline);
  if (m_current_pipeline == dx_pipeline)
    return;

  m_current_pipeline = dx_pipeline;
  m_dirty_bits |= DirtyState_Pipeline;

  if (dx_pipeline)
  {
    if (dx_pipeline->GetRootSignature() != m_state.root_signature)
    {
      m_state.root_signature = dx_pipeline->GetRootSignature();
      m_dirty_bits |= DirtyState_RootSignature | DirtyState_PS_CBV | DirtyState_VS_CBV |
                      DirtyState_GS_CBV | DirtyState_SRV_Descriptor |
                      DirtyState_Sampler_Descriptor | DirtyState_UAV_Descriptor |
                      DirtyState_VS_SRV_Descriptor;
      if (!common_is_uwp())
        m_dirty_bits |= DirtyState_CUS_CBV;
    }
    if (dx_pipeline->UseIntegerRTV() != m_state.using_integer_rtv)
    {
      m_state.using_integer_rtv = dx_pipeline->UseIntegerRTV();
      m_dirty_bits |= DirtyState_Framebuffer;
    }
    if (dx_pipeline->GetPrimitiveTopology() != m_state.primitive_topology)
    {
      m_state.primitive_topology = dx_pipeline->GetPrimitiveTopology();
      m_dirty_bits |= DirtyState_PrimitiveTopology;
    }
  }
}

void Gfx::BindFramebuffer(DXFramebuffer* fb)
{
  fb->TransitionRenderTargets();
  if (fb->HasDepthBuffer())
  {
    static_cast<DXTexture*>(fb->GetDepthAttachment())
        ->TransitionToState(D3D12_RESOURCE_STATE_DEPTH_WRITE);
  }

  g_dx_context->GetCommandList()->OMSetRenderTargets(
      fb->GetRTVDescriptorCount(),
      m_state.using_integer_rtv ? fb->GetIntRTVDescriptorArray() : fb->GetRTVDescriptorArray(),
      FALSE, fb->GetDSVDescriptorArray());
  m_current_framebuffer = fb;
  m_dirty_bits &= ~DirtyState_Framebuffer;
}

void Gfx::SetFramebuffer(AbstractFramebuffer* framebuffer)
{
  if (m_current_framebuffer == framebuffer)
    return;

  m_current_framebuffer = framebuffer;
  m_dirty_bits |= DirtyState_Framebuffer;
}

void Gfx::SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  SetFramebuffer(framebuffer);

  DXFramebuffer* d3d_frame_buffer = static_cast<DXFramebuffer*>(framebuffer);
  d3d_frame_buffer->TransitionRenderTargets();
  if (d3d_frame_buffer->HasDepthBuffer())
  {
    static_cast<DXTexture*>(d3d_frame_buffer->GetDepthAttachment())
        ->TransitionToState(D3D12_RESOURCE_STATE_DEPTH_WRITE);
  }
  d3d_frame_buffer->Unbind();
}

void Gfx::SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value,
                                 float depth_value)
{
  DXFramebuffer* dxfb = static_cast<DXFramebuffer*>(framebuffer);
  BindFramebuffer(dxfb);

  dxfb->ClearRenderTargets(color_value, nullptr);
  dxfb->ClearDepth(depth_value, nullptr);
}

void Gfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  if (m_state.scissor.left == rc.left && m_state.scissor.right == rc.right &&
      m_state.scissor.top == rc.top && m_state.scissor.bottom == rc.bottom)
  {
    return;
  }

  m_state.scissor.left = rc.left;
  m_state.scissor.right = rc.right;
  m_state.scissor.top = rc.top;
  m_state.scissor.bottom = rc.bottom;
  m_dirty_bits |= DirtyState_ScissorRect;
}

void Gfx::SetTexture(u32 index, const AbstractTexture* texture)
{
  const DXTexture* dxtex = static_cast<const DXTexture*>(texture);
  if (m_state.textures[index].ptr == dxtex->GetSRVDescriptor().cpu_handle.ptr)
    return;

  m_state.textures[index].ptr = dxtex->GetSRVDescriptor().cpu_handle.ptr;
  if (dxtex)
    dxtex->TransitionToState(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

  m_dirty_bits |= DirtyState_Textures;
}

void Gfx::SetSamplerState(u32 index, const SamplerState& state)
{
  if (m_state.samplers.states[index] == state)
    return;

  m_state.samplers.states[index] = state;
  m_dirty_bits |= DirtyState_Samplers;
}

void Gfx::SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write)
{
  const DXTexture* dxtex = static_cast<const DXTexture*>(texture);
  if (m_state.compute_image_texture == dxtex)
    return;

  m_state.compute_image_texture = dxtex;
  if (dxtex)
    dxtex->TransitionToState(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

  m_dirty_bits |= DirtyState_ComputeImageTexture;
}

void Gfx::UnbindTexture(const AbstractTexture* texture)
{
  const auto srv_shadow_descriptor =
      static_cast<const DXTexture*>(texture)->GetSRVDescriptor().cpu_handle;
  for (u32 i = 0; i < VideoCommon::MAX_PIXEL_SHADER_SAMPLERS; i++)
  {
    if (m_state.textures[i].ptr == srv_shadow_descriptor.ptr)
    {
      m_state.textures[i].ptr = g_dx_context->GetNullSRVDescriptor().cpu_handle.ptr;
      m_dirty_bits |= DirtyState_Textures;
    }
  }
  if (m_state.compute_image_texture == texture)
  {
    m_state.compute_image_texture = nullptr;
    m_dirty_bits |= DirtyState_ComputeImageTexture;
  }
}

void Gfx::SetViewport(float x, float y, float width, float height, float near_depth,
                      float far_depth)
{
  if (m_state.viewport.TopLeftX == x && m_state.viewport.TopLeftY == y &&
      m_state.viewport.Width == width && m_state.viewport.Height == height &&
      near_depth == m_state.viewport.MinDepth && far_depth == m_state.viewport.MaxDepth)
  {
    return;
  }

  m_state.viewport.TopLeftX = x;
  m_state.viewport.TopLeftY = y;
  m_state.viewport.Width = width;
  m_state.viewport.Height = height;
  m_state.viewport.MinDepth = near_depth;
  m_state.viewport.MaxDepth = far_depth;
  m_dirty_bits |= DirtyState_Viewport;
}

void Gfx::Draw(u32 base_vertex, u32 num_vertices)
{
  if (!ApplyState())
    return;

  g_dx_context->GetCommandList()->DrawInstanced(num_vertices, 1, base_vertex, 0);
}

void Gfx::DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
  if (!ApplyState())
    return;

  // DX12 is great and doesn't include the base vertex in SV_VertexID
  if (UsesDynamicVertexLoader(m_current_pipeline))
    g_dx_context->GetCommandList()->SetGraphicsRoot32BitConstant(
        ROOT_PARAMETER_BASE_VERTEX_CONSTANT, base_vertex, 0);
  g_dx_context->GetCommandList()->DrawIndexedInstanced(num_indices, 1, base_index, base_vertex, 0);
}

void Gfx::DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                                u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z)
{
  SetRootSignatures();
  SetDescriptorHeaps();
  UpdateDescriptorTables();

  if (m_dirty_bits & DirtyState_ComputeImageTexture && !UpdateComputeUAVDescriptorTable())
  {
    ExecuteCommandList(false);
    SetRootSignatures();
    SetDescriptorHeaps();
    UpdateDescriptorTables();
    UpdateComputeUAVDescriptorTable();
  }

  // Share graphics and compute state. No need to track now since dispatches are infrequent.
  auto* const cmdlist = g_dx_context->GetCommandList();
  cmdlist->SetPipelineState(static_cast<const DXShader*>(shader)->GetComputePipeline());
  cmdlist->SetComputeRootConstantBufferView(CS_ROOT_PARAMETER_CBV, m_state.constant_buffers[0]);
  cmdlist->SetComputeRootDescriptorTable(CS_ROOT_PARAMETER_SRV, m_state.srv_descriptor_base);
  cmdlist->SetComputeRootDescriptorTable(CS_ROOT_PARAMETER_SAMPLERS,
                                         m_state.sampler_descriptor_base);
  cmdlist->SetComputeRootDescriptorTable(CS_ROOT_PARAMETER_UAV,
                                         m_state.compute_uav_descriptor_base);
  cmdlist->Dispatch(groups_x, groups_y, groups_z);

  // Compute and graphics state share the same pipeline object? :(
  m_dirty_bits |= DirtyState_Pipeline;
}

bool Gfx::BindBackbuffer(const ClearColor& clear_color)
{
  AbstractFramebuffer* fb = m_output->Acquire();
  if (!fb)
    return false;
  SetAndClearFramebuffer(fb, clear_color);
  return true;
}

void Gfx::PresentBackbuffer()
{
  /* the output leaves its texture in the state the frontend reads it in
   * and submits the command list itself */
  m_current_framebuffer = nullptr;
  m_output->Present();
}

bool Gfx::PresentTexture(const AbstractTexture* texture, u32 width, u32 height)
{
  /* the output leaves the texture in the state the frontend reads it in
   * and submits the command list itself */
  return m_output->PresentTexture(texture, width, height);
}

bool Gfx::IsTextureHeld(const AbstractTexture* texture)
{
  return m_output->IsTextureHeld(texture);
}

SurfaceInfo Gfx::GetSurfaceInfo() const
{
  return {m_output ? m_output->GetWidth() : 0, m_output ? m_output->GetHeight() : 0,
          m_backbuffer_scale,
          m_output ? m_output->GetFormat() : AbstractTextureFormat::Undefined};
}

void Gfx::OnConfigChanged(u32 bits)
{
  BaseOnConfigChanged(bits);

  // Wipe sampler cache if force texture filtering or anisotropy changes.
  if (bits & (CONFIG_CHANGE_BIT_ANISOTROPY | CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING))
  {
    ExecuteCommandList(true);
    dx12_sampler_heap_clear(g_dx_context->GetSamplerHeapManager());
    g_dx_context->ResetSamplerAllocators();
  }

  // If the host config changed (e.g. bbox/per-pixel-shading), recreate the root signature.
  if (bits & CONFIG_CHANGE_BIT_HOST_CONFIG)
    g_dx_context->RecreateGXRootSignature();
}

void Gfx::ExecuteCommandList(bool wait_for_completion)
{
  PerfQuery::GetInstance()->ResolveQueries();
  g_dx_context->ExecuteCommandList(wait_for_completion);
  m_dirty_bits = DirtyState_All;
}

void Gfx::SetConstantBuffer(u32 index, D3D12_GPU_VIRTUAL_ADDRESS address)
{
  if (m_state.constant_buffers[index] == address)
    return;

  m_state.constant_buffers[index] = address;
  m_dirty_bits |= DirtyState_PS_CBV << index;
}

void Gfx::SetTextureDescriptor(u32 index, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
  if (m_state.textures[index].ptr == handle.ptr)
    return;

  m_state.textures[index].ptr = handle.ptr;
  m_dirty_bits |= DirtyState_Textures;
}

void Gfx::SetPixelShaderUAV(D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
  if (m_state.ps_uav.ptr == handle.ptr)
    return;

  m_state.ps_uav = handle;
  m_dirty_bits |= DirtyState_PS_UAV;
}

void Gfx::SetVertexBuffer(D3D12_GPU_VIRTUAL_ADDRESS address, D3D12_CPU_DESCRIPTOR_HANDLE srv,
                          u32 stride, u32 size)
{
  if (m_state.vertex_buffer.BufferLocation != address ||
      m_state.vertex_buffer.StrideInBytes != stride || m_state.vertex_buffer.SizeInBytes != size)
  {
    m_state.vertex_buffer.BufferLocation = address;
    m_state.vertex_buffer.StrideInBytes = stride;
    m_state.vertex_buffer.SizeInBytes = size;
    m_dirty_bits |= DirtyState_VertexBuffer;
  }
  if (m_state.vs_srv.ptr != srv.ptr)
  {
    m_state.vs_srv = srv;
    m_dirty_bits |= DirtyState_VS_SRV;
  }
}

void Gfx::SetIndexBuffer(D3D12_GPU_VIRTUAL_ADDRESS address, u32 size, DXGI_FORMAT format)
{
  if (m_state.index_buffer.BufferLocation == address && m_state.index_buffer.SizeInBytes == size &&
      m_state.index_buffer.Format == format)
  {
    return;
  }

  m_state.index_buffer.BufferLocation = address;
  m_state.index_buffer.SizeInBytes = size;
  m_state.index_buffer.Format = format;
  m_dirty_bits |= DirtyState_IndexBuffer;
}

bool Gfx::ApplyState()
{
  if (!m_current_framebuffer || !m_current_pipeline)
    return false;

  // Updating the descriptor tables can cause command list execution if no descriptors remain.
  SetRootSignatures();
  SetDescriptorHeaps();
  UpdateDescriptorTables();

  // Clear bits before actually changing state. Some state (e.g. cbuffers) can't be set
  // if utility pipelines are bound.
  const u32 dirty_bits = m_dirty_bits;
  m_dirty_bits &=
      ~(DirtyState_Framebuffer | DirtyState_Pipeline | DirtyState_Viewport |
        DirtyState_ScissorRect | DirtyState_PS_UAV | DirtyState_PS_CBV | DirtyState_VS_CBV |
        DirtyState_GS_CBV | DirtyState_SRV_Descriptor | DirtyState_Sampler_Descriptor |
        DirtyState_UAV_Descriptor | DirtyState_VertexBuffer | DirtyState_IndexBuffer |
        DirtyState_PrimitiveTopology | DirtyState_VS_SRV_Descriptor);
  if (!common_is_uwp())
    m_dirty_bits &= ~DirtyState_CUS_CBV;

  auto* const cmdlist = g_dx_context->GetCommandList();
  auto* const pipeline = static_cast<const DXPipeline*>(m_current_pipeline);
  if (dirty_bits & DirtyState_Pipeline)
    cmdlist->SetPipelineState(pipeline->GetPipeline());

  if (dirty_bits & DirtyState_Framebuffer)
    BindFramebuffer(static_cast<DXFramebuffer*>(m_current_framebuffer));

  if (dirty_bits & DirtyState_Viewport)
    cmdlist->RSSetViewports(1, &m_state.viewport);

  if (dirty_bits & DirtyState_ScissorRect)
    cmdlist->RSSetScissorRects(1, &m_state.scissor);

  if (dirty_bits & DirtyState_VertexBuffer)
    cmdlist->IASetVertexBuffers(0, 1, &m_state.vertex_buffer);

  if (dirty_bits & DirtyState_IndexBuffer)
    cmdlist->IASetIndexBuffer(&m_state.index_buffer);

  if (dirty_bits & DirtyState_PrimitiveTopology)
    cmdlist->IASetPrimitiveTopology(m_state.primitive_topology);

  if (dirty_bits & DirtyState_SRV_Descriptor)
    cmdlist->SetGraphicsRootDescriptorTable(ROOT_PARAMETER_PS_SRV, m_state.srv_descriptor_base);

  if (dirty_bits & DirtyState_Sampler_Descriptor)
  {
    cmdlist->SetGraphicsRootDescriptorTable(ROOT_PARAMETER_PS_SAMPLERS,
                                            m_state.sampler_descriptor_base);
  }

  if (pipeline->GetUsage() != AbstractPipelineUsage::Utility)
  {
    if (dirty_bits & DirtyState_VS_CBV)
    {
      cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_VS_CBV,
                                                 m_state.constant_buffers[1]);
      cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_VS_CBV2,
                                                 m_state.constant_buffers[1]);

      if (g_ActiveConfig.bEnablePixelLighting)
      {
        cmdlist->SetGraphicsRootConstantBufferView(
            g_ActiveConfig.bBBoxEnable ? ROOT_PARAMETER_PS_CBV2 : ROOT_PARAMETER_PS_UAV_OR_CBV2,
            m_state.constant_buffers[1]);
      }
    }

    if (dirty_bits & DirtyState_CUS_CBV)
    {
      cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_VS_CUS_CBV,
                                                 m_state.constant_buffers[2]);
      cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_PS_CUS_CBV,
                                                 m_state.constant_buffers[2]);
    }

    if (dirty_bits & DirtyState_VS_SRV_Descriptor && UsesDynamicVertexLoader(pipeline))
    {
      cmdlist->SetGraphicsRootDescriptorTable(ROOT_PARAMETER_VS_SRV,
                                              m_state.vertex_srv_descriptor_base);
    }

    if (dirty_bits & DirtyState_GS_CBV)
    {
      cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_GS_CBV,
                                                 m_state.constant_buffers[3]);
    }

    if (dirty_bits & DirtyState_UAV_Descriptor && g_ActiveConfig.bBBoxEnable)
    {
      cmdlist->SetGraphicsRootDescriptorTable(ROOT_PARAMETER_PS_UAV_OR_CBV2,
                                              m_state.uav_descriptor_base);
    }
  }

  if (dirty_bits & DirtyState_PS_CBV)
  {
    cmdlist->SetGraphicsRootConstantBufferView(ROOT_PARAMETER_PS_CBV, m_state.constant_buffers[0]);
  }

  return true;
}

void Gfx::SetRootSignatures()
{
  const u32 dirty_bits = m_dirty_bits;
  if (dirty_bits & DirtyState_RootSignature)
    g_dx_context->GetCommandList()->SetGraphicsRootSignature(m_state.root_signature);
  if (dirty_bits & DirtyState_ComputeRootSignature)
  {
    g_dx_context->GetCommandList()->SetComputeRootSignature(
        g_dx_context->GetComputeRootSignature());
  }
  m_dirty_bits &= ~(DirtyState_RootSignature | DirtyState_ComputeRootSignature);
}

void Gfx::SetDescriptorHeaps()
{
  if (m_dirty_bits & DirtyState_DescriptorHeaps)
  {
    g_dx_context->GetCommandList()->SetDescriptorHeaps(g_dx_context->GetGPUDescriptorHeapCount(),
                                                       g_dx_context->GetGPUDescriptorHeaps());
    m_dirty_bits &= ~DirtyState_DescriptorHeaps;
  }
}

void Gfx::UpdateDescriptorTables()
{
  // Samplers force a full sync because any of the samplers could be in use.
  const bool texture_update_failed =
      (m_dirty_bits & DirtyState_Textures) && !UpdateSRVDescriptorTable();
  const bool sampler_update_failed =
      (m_dirty_bits & DirtyState_Samplers) && !UpdateSamplerDescriptorTable();
  const bool uav_update_failed = (m_dirty_bits & DirtyState_PS_UAV) && !UpdateUAVDescriptorTable();
  const bool srv_update_failed =
      (m_dirty_bits & DirtyState_VS_SRV) && !UpdateVSSRVDescriptorTable();
  if (texture_update_failed || sampler_update_failed || uav_update_failed || srv_update_failed)
  {
    WARN_LOG(VIDEO, "Executing command list while waiting for temporary %s",
             texture_update_failed ? "descriptors" : "samplers");
    ExecuteCommandList(false);
    SetRootSignatures();
    SetDescriptorHeaps();
    UpdateSRVDescriptorTable();
    UpdateSamplerDescriptorTable();
    UpdateUAVDescriptorTable();
    UpdateVSSRVDescriptorTable();
  }
}

bool Gfx::UpdateSRVDescriptorTable()
{
  static constexpr UINT src_sizes[VideoCommon::MAX_PIXEL_SHADER_SAMPLERS] = {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  dx12_descriptor_handle dst_base_handle;
  const UINT dst_handle_sizes = VideoCommon::MAX_PIXEL_SHADER_SAMPLERS;
  if (!dx12_descriptor_allocator_allocate(g_dx_context->GetDescriptorAllocator(),
                                          VideoCommon::MAX_PIXEL_SHADER_SAMPLERS, &dst_base_handle))
    return false;

  g_dx_context->GetDevice()->CopyDescriptors(
      1, &dst_base_handle.cpu_handle, &dst_handle_sizes, VideoCommon::MAX_PIXEL_SHADER_SAMPLERS,
      m_state.textures, src_sizes, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  m_state.srv_descriptor_base = dst_base_handle.gpu_handle;
  m_dirty_bits = (m_dirty_bits & ~DirtyState_Textures) | DirtyState_SRV_Descriptor;
  return true;
}

bool Gfx::UpdateSamplerDescriptorTable()
{
  if (!dx12_sampler_allocator_group(g_dx_context->GetSamplerAllocator(),
                                    g_dx_context->GetSamplerHeapManager(),
                                    reinterpret_cast<const dx12_sampler_set*>(&m_state.samplers),
                                    &m_state.sampler_descriptor_base))
  {
    g_dx_context->ResetSamplerAllocators();
    return false;
  }

  m_dirty_bits = (m_dirty_bits & ~DirtyState_Samplers) | DirtyState_Sampler_Descriptor;
  return true;
}

bool Gfx::UpdateUAVDescriptorTable()
{
  // We can skip writing the UAV descriptor if bbox isn't enabled, since it's not used otherwise.
  if (!g_ActiveConfig.bBBoxEnable)
    return true;

  dx12_descriptor_handle handle;
  if (!dx12_descriptor_allocator_allocate(g_dx_context->GetDescriptorAllocator(), 1, &handle))
    return false;

  g_dx_context->GetDevice()->CopyDescriptorsSimple(1, handle.cpu_handle, m_state.ps_uav,
                                                   D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  m_state.uav_descriptor_base = handle.gpu_handle;
  m_dirty_bits = (m_dirty_bits & ~DirtyState_PS_UAV) | DirtyState_UAV_Descriptor;
  return true;
}

bool Gfx::UpdateVSSRVDescriptorTable()
{
  if (!UsesDynamicVertexLoader(m_current_pipeline))
  {
    return true;
  }

  dx12_descriptor_handle handle;
  if (!dx12_descriptor_allocator_allocate(g_dx_context->GetDescriptorAllocator(), 1, &handle))
    return false;

  g_dx_context->GetDevice()->CopyDescriptorsSimple(1, handle.cpu_handle, m_state.vs_srv,
                                                   D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  m_state.vertex_srv_descriptor_base = handle.gpu_handle;
  m_dirty_bits = (m_dirty_bits & ~DirtyState_VS_SRV) | DirtyState_VS_SRV_Descriptor;
  return true;
}

bool Gfx::UpdateComputeUAVDescriptorTable()
{
  dx12_descriptor_handle handle;
  if (!dx12_descriptor_allocator_allocate(g_dx_context->GetDescriptorAllocator(), 1, &handle))
    return false;

  if (m_state.compute_image_texture)
  {
    g_dx_context->GetDevice()->CopyDescriptorsSimple(
        1, handle.cpu_handle, m_state.compute_image_texture->GetUAVDescriptor().cpu_handle,
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  }
  else
  {
    constexpr D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav_desc = {};
    g_dx_context->GetDevice()->CreateUnorderedAccessView(nullptr, nullptr, &null_uav_desc,
                                                         handle.cpu_handle);
  }

  m_dirty_bits &= ~DirtyState_ComputeImageTexture;
  m_state.compute_uav_descriptor_base = handle.gpu_handle;
  return true;
}

}  // namespace DX12

/* The backend interface's calls into this backend (VideoCommon/GfxBackend.h) */
extern "C" {
static void dx12_set_pipeline(struct gfx_device* self, const struct gfx_pipeline* pipeline)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetPipeline(reinterpret_cast<const AbstractPipeline*>(pipeline));
}

static void dx12_set_texture(struct gfx_device* self, uint32_t index,
                             const struct gfx_texture* texture)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetTexture(index, reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx12_set_sampler_state(struct gfx_device* self, uint32_t index,
                                   const struct gfx_sampler_state* state)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetSamplerState(index, *reinterpret_cast<const SamplerState*>(state));
}

static void dx12_upload_uniforms(struct gfx_vertex_manager* self)
{
  static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))->UploadUniforms();
}

static void dx12_commit_buffer(struct gfx_vertex_manager* self, uint32_t num_vertices,
                               uint32_t vertex_stride, uint32_t num_indices,
                               uint32_t* out_base_vertex, uint32_t* out_base_index)
{
  static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->CommitBuffer(num_vertices, vertex_stride, num_indices, out_base_vertex, out_base_index);
}

static void dx12_draw_indexed(struct gfx_device* self, uint32_t base_index, uint32_t num_indices,
                              uint32_t base_vertex)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DrawIndexed(base_index, num_indices, base_vertex);
}

static void dx12_draw(struct gfx_device* self, uint32_t base_vertex, uint32_t num_vertices)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->Draw(base_vertex, num_vertices);
}

static void dx12_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->ResetBuffer(vertex_stride);
}

static void dx12_enable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->EnableQuery(static_cast<PerfQueryGroup>(group));
}

static void dx12_disable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->DisableQuery(static_cast<PerfQueryGroup>(group));
}

static void dx12_set_viewport(struct gfx_device* self, float x, float y, float width, float height,
                              float near_depth, float far_depth)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetViewport(x, y, width, height, near_depth, far_depth);
}

static void dx12_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetScissorRect(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect));
}

static void dx12_set_compute_image_texture(struct gfx_device* self, uint32_t index,
                                           struct gfx_texture* texture, bool read, bool write)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetComputeImageTexture(index, reinterpret_cast<AbstractTexture*>(texture), read, write);
}

static void dx12_unbind_texture(struct gfx_device* self, const struct gfx_texture* texture)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->UnbindTexture(reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx12_set_framebuffer(struct gfx_device* self, struct gfx_framebuffer* framebuffer)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx12_set_and_discard_framebuffer(struct gfx_device* self,
                                             struct gfx_framebuffer* framebuffer)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndDiscardFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx12_set_and_clear_framebuffer(struct gfx_device* self,
                                           struct gfx_framebuffer* framebuffer, const float* color,
                                           float depth)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndClearFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer),
                               *reinterpret_cast<const ClearColor*>(color), depth);
}

static void dx12_clear_region(struct gfx_device* self, const struct gfx_rect* rect,
                              bool color_enable, bool alpha_enable, bool z_enable, uint32_t color,
                              uint32_t z)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ClearRegion(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), color_enable,
                    alpha_enable, z_enable, color, z);
}

static void dx12_dispatch_compute_shader(struct gfx_device* self, const struct gfx_shader* shader,
                                         uint32_t groupsize_x, uint32_t groupsize_y,
                                         uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y,
                                         uint32_t groups_z)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DispatchComputeShader(reinterpret_cast<const AbstractShader*>(shader), groupsize_x,
                              groupsize_y, groupsize_z, groups_x, groups_y, groups_z);
}

static void dx12_upload_utility_uniforms(struct gfx_vertex_manager* self, const void* uniforms,
                                         uint32_t uniforms_size)
{
  static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadUtilityUniforms(uniforms, uniforms_size);
}

static bool dx12_upload_texel_buffer(struct gfx_vertex_manager* self, const void* data,
                                     uint32_t data_size, uint32_t format, uint32_t* out_offset)
{
  return static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset);
}

static bool dx12_upload_texel_buffer_palette(struct gfx_vertex_manager* self, const void* data,
                                             uint32_t data_size, uint32_t format,
                                             uint32_t* out_offset, const void* palette_data,
                                             uint32_t palette_size, uint32_t palette_format,
                                             uint32_t* out_palette_offset)
{
  return static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset,
                          palette_data, palette_size,
                          static_cast<TexelBufferFormat>(palette_format), out_palette_offset);
}

static bool dx12_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  return static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->BindBackbuffer(*reinterpret_cast<const ClearColor*>(clear_color));
}

static void dx12_present_backbuffer(struct gfx_device* self)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->PresentBackbuffer();
}

static bool dx12_present_texture(struct gfx_device* self, const struct gfx_texture* texture,
                                 uint32_t width, uint32_t height)
{
  return static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->PresentTexture(reinterpret_cast<const AbstractTexture*>(texture), width, height);
}

static bool dx12_is_texture_held(struct gfx_device* self, const struct gfx_texture* texture)
{
  return static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->IsTextureHeld(reinterpret_cast<const AbstractTexture*>(texture));
}

static void dx12_flush(struct gfx_device* self)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->Flush();
}

static void dx12_wait_for_gpu_idle(struct gfx_device* self)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->WaitForGPUIdle();
}

static struct gfx_surface_info dx12_get_surface_info(const struct gfx_device* self)
{
  return GfxSurfaceInfo(
      static_cast<const DX12::Gfx*>(reinterpret_cast<const AbstractGfx*>(self))->GetSurfaceInfo());
}

static void dx12_on_config_changed(struct gfx_device* self, uint32_t changed_bits)
{
  static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))->OnConfigChanged(changed_bits);
}

static bool dx12_is_headless(const struct gfx_device* self)
{
  return static_cast<const DX12::Gfx*>(reinterpret_cast<const AbstractGfx*>(self))->IsHeadless();
}

static struct gfx_texture* dx12_create_texture(struct gfx_device* self,
                                               const struct gfx_texture_config* config,
                                               const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_texture*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateTexture(*reinterpret_cast<const TextureConfig*>(config),
                          std::string_view(name, name_len)));
}

static struct gfx_staging_texture*
dx12_create_staging_texture(struct gfx_device* self, uint32_t type,
                            const struct gfx_texture_config* config)
{
  return reinterpret_cast<struct gfx_staging_texture*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateStagingTexture(static_cast<StagingTextureType>(type),
                                 *reinterpret_cast<const TextureConfig*>(config)));
}

static struct gfx_framebuffer* dx12_create_framebuffer(struct gfx_device* self,
                                                       struct gfx_texture* color_attachment,
                                                       struct gfx_texture* depth_attachment)
{
  return reinterpret_cast<struct gfx_framebuffer*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateFramebuffer(reinterpret_cast<AbstractTexture*>(color_attachment),
                              reinterpret_cast<AbstractTexture*>(depth_attachment)));
}

static struct gfx_shader* dx12_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                         struct shader_code* source,
                                                         const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromSource(static_cast<ShaderStage>(stage),
                                   reinterpret_cast<ShaderCode*>(source),
                                   std::string_view(name, name_len)));
}

static struct gfx_shader* dx12_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                        shader_build_fn fn, const void* arg,
                                                        const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBuild(static_cast<ShaderStage>(stage), fn, arg,
                                  std::string_view(name, name_len)));
}

static struct gfx_shader* dx12_create_shader_from_binary(struct gfx_device* self, uint32_t stage,
                                                         const void* data, size_t length,
                                                         const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBinary(static_cast<ShaderStage>(stage), data, length,
                                   std::string_view(name, name_len)));
}

static struct gfx_vertex_format* dx12_create_vertex_format(struct gfx_device* self,
                                                           const struct gfx_vertex_decl* decl)
{
  return reinterpret_cast<struct gfx_vertex_format*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateNativeVertexFormat(*reinterpret_cast<const PortableVertexDeclaration*>(decl)));
}

static struct gfx_pipeline* dx12_create_pipeline(struct gfx_device* self,
                                                 const struct gfx_pipeline_config* config,
                                                 const void* cache_data, size_t cache_data_length)
{
  return reinterpret_cast<struct gfx_pipeline*>(
      static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreatePipeline(*reinterpret_cast<const AbstractPipelineConfig*>(config), cache_data,
                           cache_data_length));
}

static void dx12_texture_delete(struct gfx_texture* texture)
{
  delete static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture));
}

static void dx12_texture_copy_rectangle(struct gfx_texture* texture, const struct gfx_texture* src,
                                        const struct gfx_rect* src_rect, uint32_t src_layer,
                                        uint32_t src_level, const struct gfx_rect* dst_rect,
                                        uint32_t dst_layer, uint32_t dst_level)
{
  static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->CopyRectangleFromTexture(
          reinterpret_cast<const AbstractTexture*>(src),
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer, src_level,
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer, dst_level);
}

static void dx12_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                                 const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->ResolveFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), layer, level);
}

static void dx12_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                              uint32_t height, uint32_t row_length, const uint8_t* buffer,
                              size_t buffer_size, uint32_t layer)
{
  static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->Load(level, width, height, row_length, buffer, buffer_size, layer);
}

static uint8_t* dx12_texture_lend_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                                       uint32_t height, uint32_t row_length, size_t size,
                                       uint32_t layer)
{
  return static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->LendLoad(level, width, height, row_length, size, layer);
}

static void dx12_texture_commit_load(struct gfx_texture* texture)
{
  static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))->CommitLoad();
}

static void dx12_texture_finished_rendering(struct gfx_texture* texture)
{
  static_cast<DX12::DXTexture*>(reinterpret_cast<AbstractTexture*>(texture))->FinishedRendering();
}

static void dx12_staging_delete(struct gfx_staging_texture* staging)
{
  delete static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging));
}

static void dx12_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                           const struct gfx_texture* src,
                                           const struct gfx_rect* src_rect, uint32_t src_layer,
                                           uint32_t src_level, const struct gfx_rect* dst_rect)
{
  static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                        *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer,
                        src_level, *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect));
}

static void dx12_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                         const struct gfx_rect* src_rect, struct gfx_texture* dst,
                                         const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                         uint32_t dst_level)
{
  static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyToTexture(*reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect),
                      reinterpret_cast<AbstractTexture*>(dst),
                      *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer,
                      dst_level);
}

static bool dx12_staging_map(struct gfx_staging_texture* staging)
{
  return static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Map();
}

static void dx12_staging_unmap(struct gfx_staging_texture* staging)
{
  static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Unmap();
}

static void dx12_staging_flush(struct gfx_staging_texture* staging)
{
  static_cast<DX12::DXStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Flush();
}

static void dx12_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete static_cast<DX12::DXFramebuffer*>(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void dx12_shader_delete(struct gfx_shader* shader)
{
  delete static_cast<DX12::DXShader*>(reinterpret_cast<AbstractShader*>(shader));
}

static const uint8_t* dx12_shader_get_binary(const struct gfx_shader* shader, size_t* size)
{
  return static_cast<const DX12::DXShader*>(reinterpret_cast<const AbstractShader*>(shader))
      ->GetBinary(size);
}

static void dx12_pipeline_delete(struct gfx_pipeline* pipeline)
{
  delete static_cast<DX12::DXPipeline*>(reinterpret_cast<AbstractPipeline*>(pipeline));
}

static size_t dx12_pipeline_write_cache_data(const struct gfx_pipeline* pipeline,
                                             gfx_cache_reserve_fn reserve, void* ctx)
{
  return static_cast<const DX12::DXPipeline*>(reinterpret_cast<const AbstractPipeline*>(pipeline))
      ->WriteCacheData(reserve, ctx);
}

static void dx12_vertex_format_delete(struct gfx_vertex_format* format)
{
  delete static_cast<DX12::DXVertexFormat*>(reinterpret_cast<NativeVertexFormat*>(format));
}

static void dx12_device_delete(struct gfx_device* self)
{
  delete static_cast<DX12::Gfx*>(reinterpret_cast<AbstractGfx*>(self));
}

static void dx12_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self));
}

static bool dx12_vertex_manager_initialize(struct gfx_vertex_manager* self)
{
  return static_cast<DX12::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->Initialize();
}

static void dx12_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete static_cast<DX12::D3D12BoundingBox*>(reinterpret_cast<BoundingBox*>(self));
}

static bool dx12_bounding_box_initialize(struct gfx_bounding_box* self)
{
  return static_cast<DX12::D3D12BoundingBox*>(reinterpret_cast<BoundingBox*>(self))->Initialize();
}

static void dx12_bounding_box_read(struct gfx_bounding_box* self, uint32_t index, uint32_t length,
                                   int32_t* values)
{
  static_cast<DX12::D3D12BoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Read(index, length, values);
}

static void dx12_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                    const int32_t* values, uint32_t length)
{
  static_cast<DX12::D3D12BoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Write(index, values, length);
}

static void dx12_perf_query_delete(struct gfx_perf_query* self)
{
  delete static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self));
}

static bool dx12_perf_query_initialize(struct gfx_perf_query* self)
{
  return static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->Initialize();
}

static void dx12_reset_query(struct gfx_perf_query* self)
{
  static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->ResetQuery();
}

static uint32_t dx12_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  return static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->GetQueryResult(static_cast<PerfQueryType>(type));
}

static void dx12_flush_results(struct gfx_perf_query* self)
{
  static_cast<DX12::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->FlushResults();
}

static bool dx12_is_flushed(const struct gfx_perf_query* self)
{
  return static_cast<const DX12::PerfQuery*>(reinterpret_cast<const PerfQueryBase*>(self))
      ->IsFlushed();
}
}

/* Makes this backend the one VideoCommon calls */
void DX12::InstallGfxOps()
{
  struct gfx_backend_ops ops = gfx_default_ops;
  ops.set_pipeline = dx12_set_pipeline;
  ops.set_texture = dx12_set_texture;
  ops.set_sampler_state = dx12_set_sampler_state;
  ops.upload_uniforms = dx12_upload_uniforms;
  ops.commit_buffer = dx12_commit_buffer;
  ops.draw_indexed = dx12_draw_indexed;
  ops.draw = dx12_draw;
  ops.reset_buffer = dx12_reset_buffer;
  ops.enable_query = dx12_enable_query;
  ops.disable_query = dx12_disable_query;
  ops.set_viewport = dx12_set_viewport;
  ops.set_scissor_rect = dx12_set_scissor_rect;
  ops.set_compute_image_texture = dx12_set_compute_image_texture;
  ops.unbind_texture = dx12_unbind_texture;
  ops.set_framebuffer = dx12_set_framebuffer;
  ops.set_and_discard_framebuffer = dx12_set_and_discard_framebuffer;
  ops.set_and_clear_framebuffer = dx12_set_and_clear_framebuffer;
  ops.clear_region = dx12_clear_region;
  ops.dispatch_compute_shader = dx12_dispatch_compute_shader;
  ops.upload_utility_uniforms = dx12_upload_utility_uniforms;
  ops.upload_texel_buffer = dx12_upload_texel_buffer;
  ops.upload_texel_buffer_palette = dx12_upload_texel_buffer_palette;
  ops.bind_backbuffer = dx12_bind_backbuffer;
  ops.present_backbuffer = dx12_present_backbuffer;
  ops.present_texture = dx12_present_texture;
  ops.is_texture_held = dx12_is_texture_held;
  ops.flush = dx12_flush;
  ops.wait_for_gpu_idle = dx12_wait_for_gpu_idle;
  ops.get_surface_info = dx12_get_surface_info;
  ops.on_config_changed = dx12_on_config_changed;
  ops.is_headless = dx12_is_headless;
  ops.create_texture = dx12_create_texture;
  ops.create_staging_texture = dx12_create_staging_texture;
  ops.create_framebuffer = dx12_create_framebuffer;
  ops.create_shader_from_source = dx12_create_shader_from_source;
  ops.create_shader_from_build = dx12_create_shader_from_build;
  ops.create_shader_from_binary = dx12_create_shader_from_binary;
  ops.create_vertex_format = dx12_create_vertex_format;
  ops.create_pipeline = dx12_create_pipeline;
  ops.texture_delete = dx12_texture_delete;
  ops.texture_copy_rectangle = dx12_texture_copy_rectangle;
  ops.texture_resolve = dx12_texture_resolve;
  ops.texture_load = dx12_texture_load;
  ops.texture_lend_load = dx12_texture_lend_load;
  ops.texture_commit_load = dx12_texture_commit_load;
  ops.texture_finished_rendering = dx12_texture_finished_rendering;
  ops.staging_delete = dx12_staging_delete;
  ops.staging_copy_from_texture = dx12_staging_copy_from_texture;
  ops.staging_copy_to_texture = dx12_staging_copy_to_texture;
  ops.staging_map = dx12_staging_map;
  ops.staging_unmap = dx12_staging_unmap;
  ops.staging_flush = dx12_staging_flush;
  ops.framebuffer_delete = dx12_framebuffer_delete;
  ops.shader_delete = dx12_shader_delete;
  ops.shader_get_binary = dx12_shader_get_binary;
  ops.pipeline_delete = dx12_pipeline_delete;
  ops.pipeline_write_cache_data = dx12_pipeline_write_cache_data;
  ops.vertex_format_delete = dx12_vertex_format_delete;
  ops.device_delete = dx12_device_delete;
  ops.vertex_manager_delete = dx12_vertex_manager_delete;
  ops.vertex_manager_initialize = dx12_vertex_manager_initialize;
  ops.bounding_box_delete = dx12_bounding_box_delete;
  ops.bounding_box_initialize = dx12_bounding_box_initialize;
  ops.bounding_box_read = dx12_bounding_box_read;
  ops.bounding_box_write = dx12_bounding_box_write;
  ops.perf_query_delete = dx12_perf_query_delete;
  ops.perf_query_initialize = dx12_perf_query_initialize;
  ops.reset_query = dx12_reset_query;
  ops.get_query_result = dx12_get_query_result;
  ops.flush_results = dx12_flush_results;
  ops.is_flushed = dx12_is_flushed;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
