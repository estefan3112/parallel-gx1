// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/D3D12/DX12Context.h"

#include <cstdlib>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dxgi1_6.h>
#include <queue>
#include <retro_miscellaneous.h>

#include "Common/Assert.h"
#include "Common/DynamicLibrary.h"
#include "Common/StringUtil.h"

#include "VideoBackends/D3D12/Common.h"
#include "VideoBackends/D3D12/DX12Gfx.h"
#include "VideoBackends/D3D12/DX12Objects.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoCommon/Constants.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/VideoConfig.h"

namespace DX12
{
DXContext* g_dx_context = nullptr;

// Private D3D12 state
static common_dynamic_library_t s_d3d12_library;
static decltype(&D3D12SerializeRootSignature) s_d3d12_serialize_root_signature;

DXContext::DXContext()
{
  dx12_fence.current = 0;
  dx12_fence.completed = 0;
  dx12_stream_buffer_init(&m_texture_upload_buffer);
}

DXContext::~DXContext()
{
  if (m_fence_event)
    CloseHandle(m_fence_event);
  for (CommandListResources& res : m_command_lists)
  {
    std::free(res.pending_resources);
    std::free(res.pending_descriptors);
    dx12_descriptor_allocator_destroy(&res.descriptor_allocator);
    dx12_descriptor_allocator_destroy(&res.sampler_allocator.base);
  }
  dx12_stream_buffer_destroy(&m_texture_upload_buffer);
  dx12_cmdlist = nullptr;
  dx12_descriptors = nullptr;
  dx12_sampler_groups = nullptr;
  dx12_sampler_cache = nullptr;
  dx12_gpu_heaps[0] = nullptr;
  dx12_gpu_heaps[1] = nullptr;
  dx12_sampler_heap_destroy(&m_sampler_heap_manager);
  dx12_descriptor_heap_destroy(&m_dsv_heap_manager);
  dx12_descriptor_heap_destroy(&m_rtv_heap_manager);
  dx12_descriptor_heap_destroy(&m_descriptor_heap_manager);
}

u64 DXContext::GetAAModes()
{
  ID3D12Device* const device = m_device.Get();
  const DXGI_FORMAT target_format =
      d3d_texture_format(static_cast<u32>(FramebufferManager::GetEFBColorFormat()), false);
  u64 aa_modes = 0;
  for (u32 samples = 1; samples < D3D12_MAX_MULTISAMPLE_SAMPLE_COUNT; ++samples)
  {
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS multisample_quality_levels = {};
    multisample_quality_levels.Format = target_format;
    multisample_quality_levels.SampleCount = samples;

    device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                                &multisample_quality_levels, sizeof(multisample_quality_levels));

    if (multisample_quality_levels.NumQualityLevels > 0)
      aa_modes |= AAModeBit(samples);
  }

  return aa_modes;
}

bool DXContext::SupportsTextureFormat(DXGI_FORMAT format)
{
  constexpr u32 required =
    static_cast<u32>(D3D12_FORMAT_SUPPORT1_TEXTURE2D) |
    static_cast<u32>(D3D12_FORMAT_SUPPORT1_TEXTURECUBE) |
    static_cast<u32>(D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);

  D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {format};
  return SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support,
                                                 sizeof(support))) &&
         (support.Support1 & required) == required;
}

bool DXContext::CreateGlobalResources()
{
  return g_dx_context->CreateDescriptorHeaps() && g_dx_context->CreateRootSignatures() &&
         g_dx_context->CreateTextureUploadBuffer() && g_dx_context->CreateCommandLists();
}

void DXContext::Destroy()
{
  delete g_dx_context;
  g_dx_context = nullptr;

  s_d3d12_serialize_root_signature = nullptr;
  common_dynamic_library_close(&s_d3d12_library);
}

bool DXContext::CreateFence()
{
  HRESULT hr =
      m_device->CreateFence(dx12_fence.completed, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to create fence: %s", DX12::HRText(hr).text);
  if (FAILED(hr))
    return false;

  m_fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  ASSERT_MSG(VIDEO, m_fence_event != nullptr, "Failed to create fence event");
  if (!m_fence_event)
    return false;

  return true;
}

bool DXContext::CreateDescriptorHeaps()
{
  static constexpr size_t MAX_SRVS = 16384;
  static constexpr size_t MAX_RTVS = 8192;
  static constexpr size_t MAX_DSVS = 128;
  static constexpr size_t MAX_SAMPLERS = 16384;

  if (!dx12_descriptor_heap_create(&m_descriptor_heap_manager, m_device.Get(),
                                   D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, MAX_SRVS) ||
      !dx12_descriptor_heap_create(&m_rtv_heap_manager, m_device.Get(),
                                   D3D12_DESCRIPTOR_HEAP_TYPE_RTV, MAX_RTVS) ||
      !dx12_descriptor_heap_create(&m_dsv_heap_manager, m_device.Get(),
                                   D3D12_DESCRIPTOR_HEAP_TYPE_DSV, MAX_DSVS) ||
      !dx12_sampler_heap_create(&m_sampler_heap_manager, m_device.Get(), MAX_SAMPLERS))
  {
    return false;
  }

  dx12_gpu_heaps[1] = m_sampler_heap_manager.heap;
  dx12_sampler_cache = &m_sampler_heap_manager;

  // Allocate null SRV descriptor for unbound textures.
  constexpr D3D12_SHADER_RESOURCE_VIEW_DESC null_srv_desc = {
      DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2D,
      D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};

  if (!dx12_descriptor_heap_allocate(&m_descriptor_heap_manager, &m_null_srv_descriptor))
  {
    PanicAlert("Failed to allocate null descriptor");
    return false;
  }

  m_device->CreateShaderResourceView(nullptr, &null_srv_desc, m_null_srv_descriptor.cpu_handle);
  return true;
}

static void SetRootParamConstant(D3D12_ROOT_PARAMETER* rp, u32 shader_reg, u32 num_values,
                                 D3D12_SHADER_VISIBILITY visibility)
{
  rp->ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  rp->Constants.Num32BitValues = num_values;
  rp->Constants.ShaderRegister = shader_reg;
  rp->Constants.RegisterSpace = 0;
  rp->ShaderVisibility = visibility;
}

static void SetRootParamCBV(D3D12_ROOT_PARAMETER* rp, u32 shader_reg,
                            D3D12_SHADER_VISIBILITY visibility)
{
  rp->ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  rp->Descriptor.ShaderRegister = shader_reg;
  rp->Descriptor.RegisterSpace = 0;
  rp->ShaderVisibility = visibility;
}

static void SetRootParamTable(D3D12_ROOT_PARAMETER* rp, D3D12_DESCRIPTOR_RANGE* dr,
                              D3D12_DESCRIPTOR_RANGE_TYPE rt, u32 start_shader_reg,
                              u32 num_shader_regs, D3D12_SHADER_VISIBILITY visibility)
{
  dr->RangeType = rt;
  dr->NumDescriptors = num_shader_regs;
  dr->BaseShaderRegister = start_shader_reg;
  dr->RegisterSpace = 0;
  dr->OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

  rp->ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  rp->DescriptorTable.pDescriptorRanges = dr;
  rp->DescriptorTable.NumDescriptorRanges = 1;
  rp->ShaderVisibility = visibility;
}

static bool BuildRootSignature(ID3D12Device* device, ID3D12RootSignature** sig_ptr,
                               const D3D12_ROOT_PARAMETER* params, u32 num_params)
{
  D3D12_ROOT_SIGNATURE_DESC desc = {};
  desc.pParameters = params;
  desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS;
  desc.NumParameters = num_params;

  ComPtr<ID3DBlob> root_signature_blob;
  ComPtr<ID3DBlob> root_signature_error_blob;

  HRESULT hr = s_d3d12_serialize_root_signature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                &root_signature_blob, &root_signature_error_blob);
  if (FAILED(hr))
  {
    PanicAlert("Failed to serialize root signature: %s\n%s",
               static_cast<const char*>(root_signature_error_blob->GetBufferPointer()),
               DX12::HRText(hr).text);
    return false;
  }

  hr = device->CreateRootSignature(0, root_signature_blob->GetBufferPointer(),
                                   root_signature_blob->GetBufferSize(), IID_PPV_ARGS(sig_ptr));
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to create root signature: %s", DX12::HRText(hr).text);
  return true;
}

bool DXContext::CreateRootSignatures()
{
  return CreateGXRootSignature() && CreateUtilityRootSignature() && CreateComputeRootSignature();
}

bool DXContext::CreateGXRootSignature()
{
  // GX:
  //  - 4 constant buffers (bindings 0-3), 0/1/2 visible in PS, 3 visible in VS, 1 visible in GS.
  //  - VideoCommon::MAX_PIXEL_SHADER_SAMPLERS textures (visible in PS).
  //  - VideoCommon::MAX_PIXEL_SHADER_SAMPLERS samplers (visible in PS).
  //  - 1 UAV (visible in PS).

  D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
  D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
  u32 param_count = 0;
  SetRootParamCBV(&params[param_count], 0, D3D12_SHADER_VISIBILITY_PIXEL);
  param_count++;
  SetRootParamTable(&params[param_count], &ranges[param_count], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0,
                    VideoCommon::MAX_PIXEL_SHADER_SAMPLERS, D3D12_SHADER_VISIBILITY_PIXEL);
  param_count++;
  SetRootParamTable(&params[param_count], &ranges[param_count], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                    0, VideoCommon::MAX_PIXEL_SHADER_SAMPLERS, D3D12_SHADER_VISIBILITY_PIXEL);
  param_count++;
  SetRootParamCBV(&params[param_count], 0, D3D12_SHADER_VISIBILITY_VERTEX);
  param_count++;
  SetRootParamCBV(&params[param_count], 1, D3D12_SHADER_VISIBILITY_VERTEX);
  param_count++;
  SetRootParamCBV(&params[param_count], 2, D3D12_SHADER_VISIBILITY_VERTEX);
  param_count++;
  if (g_ActiveConfig.UseVSForLinePointExpand())
    SetRootParamCBV(&params[param_count], 3, D3D12_SHADER_VISIBILITY_VERTEX);
  else
    SetRootParamCBV(&params[param_count], 0, D3D12_SHADER_VISIBILITY_GEOMETRY);
  param_count++;
  SetRootParamTable(&params[param_count], &ranges[param_count], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3,
                    1, D3D12_SHADER_VISIBILITY_VERTEX);
  param_count++;
  SetRootParamConstant(&params[param_count], 4, 1, D3D12_SHADER_VISIBILITY_VERTEX);
  param_count++;

  SetRootParamCBV(&params[param_count], 2, D3D12_SHADER_VISIBILITY_PIXEL);
  param_count++;

  // Since these must be contiguous, pixel lighting goes to bbox if not enabled.
  if (g_ActiveConfig.bBBoxEnable)
  {
    SetRootParamTable(&params[param_count], &ranges[param_count], D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                      2, 1, D3D12_SHADER_VISIBILITY_PIXEL);
    param_count++;
  }
  if (g_ActiveConfig.bEnablePixelLighting)
  {
    SetRootParamCBV(&params[param_count], 1, D3D12_SHADER_VISIBILITY_PIXEL);
    param_count++;
  }

  return BuildRootSignature(m_device.Get(), &m_gx_root_signature, params, param_count);
}

bool DXContext::CreateUtilityRootSignature()
{
  // Utility:
  //  - 1 constant buffer (binding 0, visible in VS/PS).
  //  - 8 textures (visible in PS).
  //  - 8 samplers (visible in PS).

  D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
  D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
  SetRootParamCBV(&params[ROOT_PARAMETER_PS_CBV], 0, D3D12_SHADER_VISIBILITY_ALL);
  SetRootParamTable(&params[ROOT_PARAMETER_PS_SRV], &ranges[ROOT_PARAMETER_PS_SRV],
                    D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 8, D3D12_SHADER_VISIBILITY_PIXEL);
  SetRootParamTable(&params[ROOT_PARAMETER_PS_SAMPLERS], &ranges[ROOT_PARAMETER_PS_SAMPLERS],
                    D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 8, D3D12_SHADER_VISIBILITY_PIXEL);
  return BuildRootSignature(m_device.Get(), &m_utility_root_signature, params, 3);
}

bool DXContext::CreateComputeRootSignature()
{
  // Compute:
  //  - 1 constant buffer (binding 0).
  //  - 8 textures.
  //  - 8 samplers.
  //  - 1 UAV.

  D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
  D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
  SetRootParamCBV(&params[CS_ROOT_PARAMETER_CBV], 0, D3D12_SHADER_VISIBILITY_ALL);
  SetRootParamTable(&params[CS_ROOT_PARAMETER_SRV], &ranges[CS_ROOT_PARAMETER_CBV],
                    D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 8, D3D12_SHADER_VISIBILITY_ALL);
  SetRootParamTable(&params[CS_ROOT_PARAMETER_SAMPLERS], &ranges[CS_ROOT_PARAMETER_SAMPLERS],
                    D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 8, D3D12_SHADER_VISIBILITY_ALL);
  SetRootParamTable(&params[CS_ROOT_PARAMETER_UAV], &ranges[CS_ROOT_PARAMETER_UAV],
                    D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 1, D3D12_SHADER_VISIBILITY_ALL);
  return BuildRootSignature(m_device.Get(), &m_compute_root_signature, params, 4);
}

bool DXContext::CreateTextureUploadBuffer()
{
  if (!dx12_stream_buffer_allocate(&m_texture_upload_buffer, TEXTURE_UPLOAD_BUFFER_SIZE, true))
  {
    PanicAlert("Failed to create texture upload buffer");
    return false;
  }

  return true;
}

bool DXContext::CreateCommandLists()
{
  static constexpr size_t MAX_DRAWS_PER_FRAME = 8192;
  static constexpr size_t TEMPORARY_SLOTS = MAX_DRAWS_PER_FRAME * 8;

  for (u32 i = 0; i < NUM_COMMAND_LISTS; i++)
  {
    CommandListResources& res = m_command_lists[i];
    HRESULT hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  IID_PPV_ARGS(&res.command_allocator));
    ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to create command allocator: %s",
               DX12::HRText(hr).text);
    if (FAILED(hr))
      return false;

    hr = m_device->CreateCommandList(1, D3D12_COMMAND_LIST_TYPE_DIRECT, res.command_allocator.Get(),
                                     nullptr, IID_PPV_ARGS(&res.command_list));
    ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to create command list: %s", DX12::HRText(hr).text);
    if (FAILED(hr))
    {
      return false;
    }

    // Close the command list, since the first thing we do is reset them.
    hr = res.command_list->Close();
    ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Closing new command list failed: %s", DX12::HRText(hr).text);
    if (FAILED(hr))
      return false;

    if (!dx12_descriptor_allocator_create(&res.descriptor_allocator, m_device.Get(),
                                          D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                          TEMPORARY_SLOTS) ||
        !dx12_sampler_allocator_create(&res.sampler_allocator, m_device.Get()))
    {
      return false;
    }
  }

  MoveToNextCommandList();
  return true;
}

void DXContext::MoveToNextCommandList()
{
  m_current_command_list = (m_current_command_list + 1) % NUM_COMMAND_LISTS;
  dx12_fence.current++;

  // We may have to wait if this command list hasn't finished on the GPU.
  CommandListResources& res = m_command_lists[m_current_command_list];
  WaitForFence(res.ready_fence_value);

  // Begin command list.
  res.command_allocator->Reset();
  res.command_list->Reset(res.command_allocator.Get(), nullptr);
  res.descriptor_allocator.current_offset = 0;
  if (dx12_sampler_allocator_should_reset(&res.sampler_allocator))
    dx12_sampler_allocator_reset(&res.sampler_allocator);
  dx12_gpu_heaps[0] = res.descriptor_allocator.heap;
  dx12_gpu_heaps[1] = res.sampler_allocator.base.heap;
  dx12_descriptors = &res.descriptor_allocator;
  dx12_sampler_groups = &res.sampler_allocator;
  res.ready_fence_value = dx12_fence.current;
  dx12_cmdlist = res.command_list.Get();
}

void DXContext::ExecuteCommandList(bool wait_for_completion)
{
  CommandListResources& res = m_command_lists[m_current_command_list];

  if (m_before_execute)
    m_before_execute(m_before_execute_opaque);

  // Close and queue command list.
  HRESULT hr = res.command_list->Close();
  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to close command list: %s", DX12::HRText(hr).text);
  ID3D12CommandList* const execute_lists[1]{res.command_list.Get()};
  m_command_queue->ExecuteCommandLists(static_cast<UINT>(ARRAY_SIZE(execute_lists)), execute_lists);

  // Update fence when GPU has completed.
  hr = m_command_queue->Signal(m_fence.Get(), dx12_fence.current);

  ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to signal fence: %s", DX12::HRText(hr).text);

  MoveToNextCommandList();
  if (wait_for_completion)
    WaitForFence(res.ready_fence_value);
}

void DXContext::DeferResourceDestruction(ID3D12Resource* resource)
{
  CommandListResources& res = m_command_lists[m_current_command_list];
  if (res.num_pending_resources == res.pending_resources_capacity)
  {
    const u32 capacity = res.pending_resources_capacity ? res.pending_resources_capacity * 2 : 64;
    void* const grown = std::realloc(res.pending_resources, capacity * sizeof(ID3D12Resource*));
    if (!grown)
    {
      PanicAlert("Out of memory deferring a resource's destruction");
      return;
    }
    res.pending_resources = static_cast<ID3D12Resource**>(grown);
    res.pending_resources_capacity = capacity;
  }
  resource->AddRef();
  res.pending_resources[res.num_pending_resources++] = resource;
}

void DXContext::DeferDescriptorDestruction(dx12_descriptor_heap* manager, u32 index)
{
  CommandListResources& res = m_command_lists[m_current_command_list];
  if (res.num_pending_descriptors == res.pending_descriptors_capacity)
  {
    const u32 capacity =
        res.pending_descriptors_capacity ? res.pending_descriptors_capacity * 2 : 64;
    void* const grown = std::realloc(res.pending_descriptors,
                                     capacity * sizeof(CommandListResources::PendingDescriptor));
    if (!grown)
    {
      PanicAlert("Out of memory deferring a descriptor's release");
      return;
    }
    res.pending_descriptors = static_cast<CommandListResources::PendingDescriptor*>(grown);
    res.pending_descriptors_capacity = capacity;
  }
  res.pending_descriptors[res.num_pending_descriptors].manager = manager;
  res.pending_descriptors[res.num_pending_descriptors].index = index;
  res.num_pending_descriptors++;
}

void DXContext::ResetSamplerAllocators()
{
  for (CommandListResources& res : m_command_lists)
    dx12_sampler_allocator_reset(&res.sampler_allocator);
}

void DXContext::RecreateGXRootSignature()
{
  m_gx_root_signature.Reset();
  if (!CreateGXRootSignature())
    PanicAlert("Failed to re-create GX root signature.");
}

void DXContext::DestroyPendingResources(CommandListResources& cmdlist)
{
  for (u32 i = 0; i < cmdlist.num_pending_descriptors; i++)
    dx12_descriptor_heap_free(cmdlist.pending_descriptors[i].manager,
                              cmdlist.pending_descriptors[i].index);
  cmdlist.num_pending_descriptors = 0;

  for (u32 i = 0; i < cmdlist.num_pending_resources; i++)
    cmdlist.pending_resources[i]->Release();
  cmdlist.num_pending_resources = 0;
}

bool FenceValueDone(u64 fence_value)
{
  return g_dx_context->GetFence()->GetCompletedValue() >= fence_value;
}

void DXContext::WaitForFence(u64 fence)
{
  if (dx12_fence.completed >= fence)
    return;

  // Try non-blocking check.
  dx12_fence.completed = m_fence->GetCompletedValue();
  if (dx12_fence.completed < fence)
  {
    // Fall back to event.
    HRESULT hr = m_fence->SetEventOnCompletion(fence, m_fence_event);
    ASSERT_MSG(VIDEO, SUCCEEDED(hr), "Failed to set fence event on completion: %s",
               DX12::HRText(hr).text);
    WaitForSingleObject(m_fence_event, INFINITE);
    dx12_fence.completed = m_fence->GetCompletedValue();
  }

  // Release resources for as many command lists which have completed.
  u32 index = (m_current_command_list + 1) % NUM_COMMAND_LISTS;
  for (u32 i = 0; i < NUM_COMMAND_LISTS; i++)
  {
    CommandListResources& res = m_command_lists[index];
    if (dx12_fence.completed < res.ready_fence_value)
      break;

    DestroyPendingResources(res);
    index = (index + 1) % NUM_COMMAND_LISTS;
  }
}

// a seperate function is needed to bind externally managed device to dolphin
bool DXContext::CreateWithExternalDevice(ID3D12Device* device, ID3D12CommandQueue* queue)
{
  ASSERT(!g_dx_context);

  if (!common_dynamic_library_open(&s_d3d12_library, "d3d12.dll") ||
      !(s_d3d12_serialize_root_signature =
            reinterpret_cast<decltype(s_d3d12_serialize_root_signature)>(
                common_dynamic_library_symbol(&s_d3d12_library, "D3D12SerializeRootSignature"))))
  {
    ERROR_LOG(VIDEO, "d3d12.dll could not be loaded.");
    common_dynamic_library_close(&s_d3d12_library);
    return false;
  }

  g_dx_context = new DXContext();

  device->AddRef();
  g_dx_context->m_device.Attach(device);

  queue->AddRef();
  g_dx_context->m_command_queue.Attach(queue);

  /* DXIL where the device runs shader model 6.0 */
  {
    D3D12_FEATURE_DATA_SHADER_MODEL model;
    model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model,
                                              sizeof(model))) &&
        model.HighestShaderModel >= D3D_SHADER_MODEL_6_0)
      g_dx_context->m_shader_model = 60;
  }

  if (!g_dx_context->CreateFence())
  {
    ERROR_LOG(VIDEO, "Failed to create fence");
    Destroy();
    return false;
  }

  if (!g_dx_context->CreateCommandLists())
  {
    ERROR_LOG(VIDEO, "Failed to create command lists");
    Destroy();
    return false;
  }

  return true;
}

common_hresult_text_t HRText(HRESULT hr)
{
  common_hresult_text_t out = common_hr_text(hr);
  if (hr == DXGI_ERROR_DEVICE_REMOVED && g_dx_context != nullptr &&
      g_dx_context->GetDevice() != nullptr)
  {
    const size_t len = strlen(out.text);
    snprintf(out.text + len, sizeof(out.text) - len, "\nDevice removal reason: %s",
             common_hr_text(g_dx_context->GetDevice()->GetDeviceRemovedReason()).text);
  }
  return out;
}

}  // namespace DX12

/* What the C parts of the backend take from the context (DX12Heaps.h) */
extern "C" {
ID3D12Device* dx12_device(void)
{
  return DX12::g_dx_context->GetDevice();
}

void dx12_wait_for_fence(uint64_t fence)
{
  DX12::g_dx_context->WaitForFence(fence);
}

dx12_descriptor_heap* dx12_heap(enum dx12_heap_kind kind)
{
  return kind == DX12_HEAP_SRV ? DX12::g_dx_context->GetDescriptorHeapManager() :
         kind == DX12_HEAP_RTV ? DX12::g_dx_context->GetRTVHeapManager() :
                                 DX12::g_dx_context->GetDSVHeapManager();
}

dx12_stream_buffer* dx12_upload_buffer(void)
{
  return DX12::g_dx_context->GetTextureUploadBuffer();
}

void dx12_defer_resource(ID3D12Resource* resource)
{
  DX12::g_dx_context->DeferResourceDestruction(resource);
}

void dx12_defer_descriptor(dx12_descriptor_heap* heap, uint32_t index)
{
  DX12::g_dx_context->DeferDescriptorDestruction(heap, index);
}

void dx12_context_execute(bool wait)
{
  DX12::g_dx_context->ExecuteCommandList(wait);
}

void dx12_reset_sampler_allocators(void)
{
  DX12::g_dx_context->ResetSamplerAllocators();
}

void dx12_recreate_gx_root_signature(void)
{
  DX12::g_dx_context->RecreateGXRootSignature();
}

ID3D12RootSignature* dx12_root_signature(enum dx12_root which)
{
  return which == DX12_ROOT_GX      ? DX12::g_dx_context->GetGXRootSignature() :
         which == DX12_ROOT_UTILITY ? DX12::g_dx_context->GetUtilityRootSignature() :
                                      DX12::g_dx_context->GetComputeRootSignature();
}
}
