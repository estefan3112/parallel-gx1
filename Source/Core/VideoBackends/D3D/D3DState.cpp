// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D/D3DState.h"

#include <algorithm>
#include <bit>
#include <retro_miscellaneous.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "VideoBackends/D3D/D3DBase.h"
#include "VideoBackends/D3D/DXTexture.h"
#include "VideoBackends/D3DCommon/D3DCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace DX11
{
namespace D3D
{
StateManager* stateman = nullptr;

StateManager::StateManager() = default;
StateManager::~StateManager() = default;

void StateManager::UnbindInputBuffers()
{
  ID3D11Buffer* const no_buffer = nullptr;
  const UINT zero = 0;

  if (m_current.vertexBuffer)
    D3D::context->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
  if (m_current.indexBuffer)
    D3D::context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);
  m_current.vertexBuffer = nullptr;
  m_current.vertexBufferStride = 0;
  m_current.vertexBufferOffset = 0;
  m_current.indexBuffer = nullptr;
  m_pending.vertexBuffer = nullptr;
  m_pending.vertexBufferStride = 0;
  m_pending.vertexBufferOffset = 0;
  m_pending.indexBuffer = nullptr;
}

void StateManager::Apply()
{
  if (m_dirtyFlags.none())
    return;

  // Framebuffer changes must occur before texture changes, otherwise the D3D runtime messes with
  // our bindings and sets them to null to prevent hazards.
  if (m_dirtyFlags.test(DirtyFlag_Framebuffer))
  {
    if (g_backend_info.bSupportsBBox)
    {
      D3D::context->OMSetRenderTargetsAndUnorderedAccessViews(
          m_pending.framebuffer->GetNumRTVs(),
          m_pending.use_integer_rtv ? m_pending.framebuffer->GetIntegerRTVArray() :
                                      m_pending.framebuffer->GetRTVArray(),
          m_pending.framebuffer->GetDSV(), m_pending.framebuffer->GetNumRTVs() + 1, 1,
          &m_pending.uav, nullptr);
    }
    else
    {
      D3D::context->OMSetRenderTargets(m_pending.framebuffer->GetNumRTVs(),
                                       m_pending.use_integer_rtv ?
                                           m_pending.framebuffer->GetIntegerRTVArray() :
                                           m_pending.framebuffer->GetRTVArray(),
                                       m_pending.framebuffer->GetDSV());
    }
    m_current.framebuffer = m_pending.framebuffer;
    m_current.uav = m_pending.uav;
    m_current.use_integer_rtv = m_pending.use_integer_rtv;
  }

  const bool dirtyConstants = m_dirtyFlags.test(DirtyFlag_PixelConstants) ||
                              m_dirtyFlags.test(DirtyFlag_VertexConstants) ||
                              m_dirtyFlags.test(DirtyFlag_GeometryConstants);
  const bool dirtyShaders = m_dirtyFlags.test(DirtyFlag_PixelShader) ||
                            m_dirtyFlags.test(DirtyFlag_VertexShader) ||
                            m_dirtyFlags.test(DirtyFlag_GeometryShader);
  const bool dirtyBuffers =
      m_dirtyFlags.test(DirtyFlag_VertexBuffer) || m_dirtyFlags.test(DirtyFlag_IndexBuffer);

  if (dirtyConstants)
  {
    if (m_current.pixelConstants[0] != m_pending.pixelConstants[0] ||
        m_current.pixelConstants[1] != m_pending.pixelConstants[1])
    {
      D3D::context->PSSetConstantBuffers(0, 1, &m_pending.pixelConstants[0]);
      D3D::context->PSSetConstantBuffers(1, 1, &m_pending.pixelConstants[1]);
      m_current.pixelConstants[0] = m_pending.pixelConstants[0];
      m_current.pixelConstants[1] = m_pending.pixelConstants[1];
    }

    if (m_current.vertexConstants != m_pending.vertexConstants)
    {
      D3D::context->VSSetConstantBuffers(0, 1, &m_pending.vertexConstants);
      D3D::context->VSSetConstantBuffers(1, 1, &m_pending.vertexConstants);
      m_current.vertexConstants = m_pending.vertexConstants;
    }

    if (m_current.geometryConstants != m_pending.geometryConstants)
    {
      D3D::context->GSSetConstantBuffers(0, 1, &m_pending.geometryConstants);
      m_current.geometryConstants = m_pending.geometryConstants;
    }
  }

  if (dirtyBuffers || (m_dirtyFlags.test(DirtyFlag_InputAssembler)))
  {
    if (m_current.vertexBuffer != m_pending.vertexBuffer ||
        m_current.vertexBufferStride != m_pending.vertexBufferStride ||
        m_current.vertexBufferOffset != m_pending.vertexBufferOffset)
    {
      D3D::context->IASetVertexBuffers(0, 1, &m_pending.vertexBuffer, &m_pending.vertexBufferStride,
                                       &m_pending.vertexBufferOffset);
      m_current.vertexBuffer = m_pending.vertexBuffer;
      m_current.vertexBufferStride = m_pending.vertexBufferStride;
      m_current.vertexBufferOffset = m_pending.vertexBufferOffset;
    }

    if (m_current.indexBuffer != m_pending.indexBuffer)
    {
      D3D::context->IASetIndexBuffer(m_pending.indexBuffer, DXGI_FORMAT_R16_UINT, 0);
      m_current.indexBuffer = m_pending.indexBuffer;
    }

    if (m_current.topology != m_pending.topology)
    {
      D3D::context->IASetPrimitiveTopology(m_pending.topology);
      m_current.topology = m_pending.topology;
    }

    if (m_current.inputLayout != m_pending.inputLayout)
    {
      D3D::context->IASetInputLayout(m_pending.inputLayout);
      m_current.inputLayout = m_pending.inputLayout;
    }
  }

  if (dirtyShaders)
  {
    if (m_current.pixelShader != m_pending.pixelShader)
    {
      D3D::context->PSSetShader(m_pending.pixelShader, nullptr, 0);
      m_current.pixelShader = m_pending.pixelShader;
    }

    if (m_current.vertexShader != m_pending.vertexShader)
    {
      D3D::context->VSSetShader(m_pending.vertexShader, nullptr, 0);
      m_current.vertexShader = m_pending.vertexShader;
    }

    if (m_current.geometryShader != m_pending.geometryShader)
    {
      D3D::context->GSSetShader(m_pending.geometryShader, nullptr, 0);
      m_current.geometryShader = m_pending.geometryShader;
    }
  }

  if (m_dirtyFlags.test(DirtyFlag_BlendState))
  {
    D3D::context->OMSetBlendState(m_pending.blendState, nullptr, 0xFFFFFFFF);
    m_current.blendState = m_pending.blendState;
  }
  if (m_dirtyFlags.test(DirtyFlag_DepthState))
  {
    D3D::context->OMSetDepthStencilState(m_pending.depthState, 0);
    m_current.depthState = m_pending.depthState;
  }
  if (m_dirtyFlags.test(DirtyFlag_RasterizerState))
  {
    D3D::context->RSSetState(m_pending.rasterizerState);
    m_current.rasterizerState = m_pending.rasterizerState;
  }

  ApplyTextures();

  m_dirtyFlags = 0;
}

void StateManager::ApplyTextures()
{
  for (u32 i = 0; i < VideoCommon::MAX_PIXEL_SHADER_SAMPLERS; i++)
  {
    const u32 flag = i;
    if (m_dirtyFlags.test(flag))
    {
      if (m_current.textures[i] != m_pending.textures[i])
      {
        D3D::context->PSSetShaderResources(i, 1, &m_pending.textures[i]);
        m_current.textures[i] = m_pending.textures[i];
      }
      m_dirtyFlags.reset(flag);
    }
  }

  for (u32 i = 0; i < VideoCommon::MAX_PIXEL_SHADER_SAMPLERS; i++)
  {
    const u32 flag = i + VideoCommon::MAX_PIXEL_SHADER_SAMPLERS;
    if (m_dirtyFlags.test(flag))
    {
      if (m_current.samplers[i] != m_pending.samplers[i])
      {
        D3D::context->PSSetSamplers(i, 1, &m_pending.samplers[i]);
        m_current.samplers[i] = m_pending.samplers[i];
      }
      m_dirtyFlags.reset(flag);
    }
  }
}

u32 StateManager::UnsetTexture(ID3D11ShaderResourceView* srv)
{
  u32 mask = 0;

  for (u32 index = 0; index < VideoCommon::MAX_PIXEL_SHADER_SAMPLERS; ++index)
  {
    if (m_current.textures[index] == srv)
    {
      SetTexture(index, nullptr);
      mask |= 1 << index;
    }
  }

  return mask;
}

void StateManager::SetTextureByMask(u32 textureSlotMask, ID3D11ShaderResourceView* srv)
{
  while (textureSlotMask)
  {
    const int index = std::countr_zero(textureSlotMask);
    SetTexture(index, srv);
    textureSlotMask &= ~(1 << index);
  }
}

void StateManager::SetComputeUAV(u32 index, ID3D11UnorderedAccessView* uav)
{
  if (m_compute_images[index] == uav)
    return;

  m_compute_images[index] = uav;
  D3D::context->CSSetUnorderedAccessViews(0, static_cast<u32>(ARRAY_SIZE(m_compute_images)),
                                          m_compute_images, nullptr);
}

void StateManager::SetComputeShader(ID3D11ComputeShader* shader)
{
  if (m_compute_shader == shader)
    return;

  m_compute_shader = shader;
  D3D::context->CSSetShader(shader, nullptr, 0);
}

void StateManager::SyncComputeBindings()
{
  if (m_compute_constants != m_pending.pixelConstants[0])
  {
    m_compute_constants = m_pending.pixelConstants[0];
    D3D::context->CSSetConstantBuffers(0, 1, &m_compute_constants);
  }

  for (u32 start = 0; start < static_cast<u32>(ARRAY_SIZE(m_compute_textures));)
  {
    if (m_compute_textures[start] == m_pending.textures[start])
    {
      start++;
      continue;
    }

    m_compute_textures[start] = m_pending.textures[start];

    u32 end = start + 1;
    for (; end < static_cast<u32>(ARRAY_SIZE(m_compute_textures)); end++)
    {
      if (m_compute_textures[end] == m_pending.textures[end])
        break;

      m_compute_textures[end] = m_pending.textures[end];
    }

    D3D::context->CSSetShaderResources(start, end - start, &m_compute_textures[start]);
    start = end;
  }

  for (u32 start = 0; start < static_cast<u32>(ARRAY_SIZE(m_compute_samplers));)
  {
    if (m_compute_samplers[start] == m_pending.samplers[start])
    {
      start++;
      continue;
    }

    m_compute_samplers[start] = m_pending.samplers[start];

    u32 end = start + 1;
    for (; end < static_cast<u32>(ARRAY_SIZE(m_compute_samplers)); end++)
    {
      if (m_compute_samplers[end] == m_pending.samplers[end])
        break;

      m_compute_samplers[end] = m_pending.samplers[end];
    }

    D3D::context->CSSetSamplers(start, end - start, &m_compute_samplers[start]);
    start = end;
  }
}

// Rebinds everything Apply() binds after the frontend drew with the shared
// context: its shader passes overwrite constant buffer slots that m_current
// still records as ours, which turned the picture black with a preset.
void StateManager::Restore()
{
  if (m_pending.framebuffer)
  {
    if (g_backend_info.bSupportsBBox)
    {
      D3D::context->OMSetRenderTargetsAndUnorderedAccessViews(
          m_pending.framebuffer->GetNumRTVs(),
          m_pending.use_integer_rtv ? m_pending.framebuffer->GetIntegerRTVArray() :
                                      m_pending.framebuffer->GetRTVArray(),
          m_pending.framebuffer->GetDSV(), m_pending.framebuffer->GetNumRTVs() + 1, 1,
          &m_pending.uav, nullptr);
    }
    else
    {
      D3D::context->OMSetRenderTargets(m_pending.framebuffer->GetNumRTVs(),
                                       m_pending.use_integer_rtv ?
                                           m_pending.framebuffer->GetIntegerRTVArray() :
                                           m_pending.framebuffer->GetRTVArray(),
                                       m_pending.framebuffer->GetDSV());
    }
  }
  D3D::context->PSSetConstantBuffers(0, 2, m_pending.pixelConstants);
  D3D::context->VSSetConstantBuffers(0, 1, &m_pending.vertexConstants);
  D3D::context->VSSetConstantBuffers(1, 1, &m_pending.vertexConstants);
  D3D::context->GSSetConstantBuffers(0, 1, &m_pending.geometryConstants);
  D3D::context->IASetVertexBuffers(0, 1, &m_pending.vertexBuffer, &m_pending.vertexBufferStride,
                                   &m_pending.vertexBufferOffset);
  D3D::context->IASetIndexBuffer(m_pending.indexBuffer, DXGI_FORMAT_R16_UINT, 0);
  D3D::context->IASetPrimitiveTopology(m_pending.topology);
  D3D::context->IASetInputLayout(m_pending.inputLayout);
  D3D::context->PSSetShaderResources(0, 8, m_pending.textures);
  D3D::context->PSSetSamplers(0, 8, m_pending.samplers);
  D3D::context->PSSetShader(m_pending.pixelShader, nullptr, 0);
  D3D::context->VSSetShader(m_pending.vertexShader, nullptr, 0);
  D3D::context->GSSetShader(m_pending.geometryShader, nullptr, 0);
  D3D::context->OMSetBlendState(m_pending.blendState, nullptr, 0xFFFFFFFF);
  D3D::context->OMSetDepthStencilState(m_pending.depthState, 0);
  D3D::context->RSSetState(m_pending.rasterizerState);
  /* the compute stage's, as last set */
  D3D::context->CSSetShader(m_compute_shader, nullptr, 0);
  D3D::context->CSSetConstantBuffers(0, 1, &m_compute_constants);
  D3D::context->CSSetShaderResources(0, static_cast<u32>(ARRAY_SIZE(m_compute_textures)),
                                     m_compute_textures);
  D3D::context->CSSetSamplers(0, static_cast<u32>(ARRAY_SIZE(m_compute_samplers)),
                              m_compute_samplers);
  D3D::context->CSSetUnorderedAccessViews(0, static_cast<u32>(ARRAY_SIZE(m_compute_images)),
                                          m_compute_images, nullptr);

  m_current = m_pending;
  m_dirtyFlags = 0;
}
}  // namespace D3D

// Creating the same state twice is harmless (D3D11 hands back the same object), so a thread
// that loses the race releases its copy and returns the published one.
template <typename T>
static T* Publish(retro_atomic_ptr_t* slot, ComPtr<T>&& state)
{
  T* const created = state.Detach();
  if (!created || retro_atomic_cas_ptr(slot, nullptr, created))
    return created;
  created->Release();
  return static_cast<T*>(retro_atomic_load_acquire_ptr(slot));
}

static void ReleaseSlot(retro_atomic_ptr_t* slot, void* ctx)
{
  IUnknown* state = static_cast<IUnknown*>(retro_atomic_exchange_ptr(slot, nullptr));
  if (state)
    state->Release();
}

StateCache::~StateCache()
{
  atomic_slot_map_t* maps[4] = {m_sampler, m_blend, m_raster, m_depth};
  int i;
  for (i = 0; i < 4; i++)
  {
    atomic_slot_map_for_each(maps[i], ReleaseSlot, nullptr);
    atomic_slot_map_free(maps[i]);
  }
}

ID3D11SamplerState* StateCache::Get(SamplerState state)
{
  const u64 key = state.Hex();
  retro_atomic_ptr_t* const slot = atomic_slot_map_slot(m_sampler, &key, sizeof(key));
  if (auto* cached = static_cast<ID3D11SamplerState*>(retro_atomic_load_acquire_ptr(slot)))
    return cached;

  D3D11_SAMPLER_DESC sampdc = CD3D11_SAMPLER_DESC(CD3D11_DEFAULT());
  if (state.tm0.mipmap_filter == FilterMode::Linear)
  {
    if (state.tm0.min_filter == FilterMode::Linear)
      sampdc.Filter = (state.tm0.mag_filter == FilterMode::Linear) ?
                          D3D11_FILTER_MIN_MAG_MIP_LINEAR :
                          D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
    else
      sampdc.Filter = (state.tm0.mag_filter == FilterMode::Linear) ?
                          D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR :
                          D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR;
  }
  else
  {
    if (state.tm0.min_filter == FilterMode::Linear)
      sampdc.Filter = (state.tm0.mag_filter == FilterMode::Linear) ?
                          D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT :
                          D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT;
    else
      sampdc.Filter = (state.tm0.mag_filter == FilterMode::Linear) ?
                          D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT :
                          D3D11_FILTER_MIN_MAG_MIP_POINT;
  }

  static constexpr D3D11_TEXTURE_ADDRESS_MODE address_modes[3] = {
      D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR};
  sampdc.AddressU = address_modes[static_cast<u32>(state.tm0.wrap_u)];
  sampdc.AddressV = address_modes[static_cast<u32>(state.tm0.wrap_v)];
  sampdc.MaxLOD = state.tm1.max_lod / 16.f;
  sampdc.MinLOD = state.tm1.min_lod / 16.f;
  sampdc.MipLODBias = state.tm0.lod_bias / 256.f;

  if (state.tm0.anisotropic_filtering != 0)
  {
    sampdc.Filter = D3D11_FILTER_ANISOTROPIC;
    sampdc.MaxAnisotropy = 1u << state.tm0.anisotropic_filtering;
  }

  ComPtr<ID3D11SamplerState> res;
  HRESULT hr = D3D::device->CreateSamplerState(&sampdc, &res);
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Creating D3D sampler state failed: %s", DX11::HRText(hr).text);
  return Publish(slot, std::move(res));
}

ID3D11BlendState* StateCache::Get(BlendingState state)
{
  retro_atomic_ptr_t* const slot = atomic_slot_map_slot(m_blend, &state.hex, sizeof(state.hex));
  if (auto* cached = static_cast<ID3D11BlendState*>(retro_atomic_load_acquire_ptr(slot)))
    return cached;

  if (state.logic_op_enable && g_backend_info.bSupportsLogicOp)
  {
    D3D11_BLEND_DESC1 desc = {};
    D3D11_RENDER_TARGET_BLEND_DESC1& tdesc = desc.RenderTarget[0];
    if (state.color_update)
      tdesc.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                    D3D11_COLOR_WRITE_ENABLE_BLUE;
    else
      tdesc.RenderTargetWriteMask = 0;
    if (state.alpha_update)
      tdesc.RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;

    static constexpr D3D11_LOGIC_OP logic_ops[16] = {
        D3D11_LOGIC_OP_CLEAR,         D3D11_LOGIC_OP_AND,
        D3D11_LOGIC_OP_AND_REVERSE,   D3D11_LOGIC_OP_COPY,
        D3D11_LOGIC_OP_AND_INVERTED,  D3D11_LOGIC_OP_NOOP,
        D3D11_LOGIC_OP_XOR,           D3D11_LOGIC_OP_OR,
        D3D11_LOGIC_OP_NOR,           D3D11_LOGIC_OP_EQUIV,
        D3D11_LOGIC_OP_INVERT,        D3D11_LOGIC_OP_OR_REVERSE,
        D3D11_LOGIC_OP_COPY_INVERTED, D3D11_LOGIC_OP_OR_INVERTED,
        D3D11_LOGIC_OP_NAND,          D3D11_LOGIC_OP_SET};
    tdesc.LogicOpEnable = TRUE;
    tdesc.LogicOp = logic_ops[u32(state.logic_mode)];

    ComPtr<ID3D11BlendState1> res;
    HRESULT hr = D3D::device1->CreateBlendState1(&desc, &res);
    if (SUCCEEDED(hr))
    {
      return Publish(slot, std::move(res));
    }
    WARN_LOG(VIDEO, "Creating D3D blend state failed with an error: %s", DX11::HRText(hr).text);
  }

  D3D11_BLEND_DESC desc = {};
  desc.AlphaToCoverageEnable = FALSE;
  desc.IndependentBlendEnable = FALSE;

  D3D11_RENDER_TARGET_BLEND_DESC& tdesc = desc.RenderTarget[0];
  tdesc.BlendEnable = state.blend_enable;

  if (state.color_update)
    tdesc.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                  D3D11_COLOR_WRITE_ENABLE_BLUE;
  else
    tdesc.RenderTargetWriteMask = 0;
  if (state.alpha_update)
    tdesc.RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;

  const bool use_dual_source = state.use_dual_src;
  const D3D11_BLEND src_factors[8] = {
      D3D11_BLEND_ZERO,
      D3D11_BLEND_ONE,
      D3D11_BLEND_DEST_COLOR,
      D3D11_BLEND_INV_DEST_COLOR,
      use_dual_source ? D3D11_BLEND_SRC1_ALPHA : D3D11_BLEND_SRC_ALPHA,
      use_dual_source ? D3D11_BLEND_INV_SRC1_ALPHA : D3D11_BLEND_INV_SRC_ALPHA,
      D3D11_BLEND_DEST_ALPHA,
      D3D11_BLEND_INV_DEST_ALPHA};
  const D3D11_BLEND dst_factors[8] = {
      D3D11_BLEND_ZERO,
      D3D11_BLEND_ONE,
      D3D11_BLEND_SRC_COLOR,
      D3D11_BLEND_INV_SRC_COLOR,
      use_dual_source ? D3D11_BLEND_SRC1_ALPHA : D3D11_BLEND_SRC_ALPHA,
      use_dual_source ? D3D11_BLEND_INV_SRC1_ALPHA : D3D11_BLEND_INV_SRC_ALPHA,
      D3D11_BLEND_DEST_ALPHA,
      D3D11_BLEND_INV_DEST_ALPHA};

  tdesc.SrcBlend = src_factors[u32(state.src_factor)];
  tdesc.SrcBlendAlpha = src_factors[u32(state.src_factor_alpha)];
  tdesc.DestBlend = dst_factors[u32(state.dst_factor)];
  tdesc.DestBlendAlpha = dst_factors[u32(state.dst_factor_alpha)];
  tdesc.BlendOp = state.subtract ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
  tdesc.BlendOpAlpha = state.subtract_alpha ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;

  ComPtr<ID3D11BlendState> res;
  HRESULT hr = D3D::device->CreateBlendState(&desc, &res);
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Creating D3D blend state failed: %s", DX11::HRText(hr).text);
  return Publish(slot, std::move(res));
}

ID3D11RasterizerState* StateCache::Get(RasterizationState state)
{
  retro_atomic_ptr_t* const slot = atomic_slot_map_slot(m_raster, &state.hex, sizeof(state.hex));
  if (auto* cached = static_cast<ID3D11RasterizerState*>(retro_atomic_load_acquire_ptr(slot)))
    return cached;

  static constexpr D3D11_CULL_MODE cull_modes[4] = {D3D11_CULL_NONE, D3D11_CULL_BACK,
                                                    D3D11_CULL_FRONT, D3D11_CULL_BACK};

  D3D11_RASTERIZER_DESC desc = {};
  desc.FillMode = D3D11_FILL_SOLID;
  desc.CullMode = cull_modes[u32(state.cull_mode)];
  desc.ScissorEnable = TRUE;

  ComPtr<ID3D11RasterizerState> res;
  HRESULT hr = D3D::device->CreateRasterizerState(&desc, &res);
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Creating D3D rasterizer state failed: %s",
             DX11::HRText(hr).text);
  return Publish(slot, std::move(res));
}

ID3D11DepthStencilState* StateCache::Get(DepthState state)
{
  retro_atomic_ptr_t* const slot = atomic_slot_map_slot(m_depth, &state.hex, sizeof(state.hex));
  if (auto* cached = static_cast<ID3D11DepthStencilState*>(retro_atomic_load_acquire_ptr(slot)))
    return cached;

  D3D11_DEPTH_STENCIL_DESC depthdc = CD3D11_DEPTH_STENCIL_DESC(CD3D11_DEFAULT());

  depthdc.DepthEnable = TRUE;
  depthdc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  depthdc.DepthFunc = D3D11_COMPARISON_GREATER;
  depthdc.StencilEnable = FALSE;
  depthdc.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
  depthdc.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;

  // Less/greater are swapped due to inverted depth.
  const D3D11_COMPARISON_FUNC d3dCmpFuncs[8] = {
      D3D11_COMPARISON_NEVER,         D3D11_COMPARISON_GREATER, D3D11_COMPARISON_EQUAL,
      D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_LESS,    D3D11_COMPARISON_NOT_EQUAL,
      D3D11_COMPARISON_LESS_EQUAL,    D3D11_COMPARISON_ALWAYS};

  if (state.test_enable)
  {
    depthdc.DepthEnable = TRUE;
    depthdc.DepthWriteMask =
        state.update_enable ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    depthdc.DepthFunc = d3dCmpFuncs[u32(state.func)];
  }
  else
  {
    // if the test is disabled write is disabled too
    depthdc.DepthEnable = FALSE;
    depthdc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  }

  ComPtr<ID3D11DepthStencilState> res;
  HRESULT hr = D3D::device->CreateDepthStencilState(&depthdc, &res);
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Creating D3D depth stencil state failed: %s",
             DX11::HRText(hr).text);
  return Publish(slot, std::move(res));
}

D3D11_PRIMITIVE_TOPOLOGY StateCache::GetPrimitiveTopology(PrimitiveType primitive)
{
  static constexpr D3D11_PRIMITIVE_TOPOLOGY primitives[4] = {
      D3D11_PRIMITIVE_TOPOLOGY_POINTLIST, D3D11_PRIMITIVE_TOPOLOGY_LINELIST,
      D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP};
  return primitives[static_cast<u32>(primitive)];
}

}  // namespace DX11
