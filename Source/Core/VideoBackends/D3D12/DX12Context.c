/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's context (DX12Context.h). */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/D3D12/DX12Context.h"

#include "Common/CommonFuncs.h"
#include "Common/DynamicLibrary.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D12/DX12Gfx.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoBackends/D3D12/DX12Objects.h"
#include "VideoBackends/D3D12/DX12Textures.h"

/* MinGW-w64 headers before 12.0 do not define it */
#ifndef D3D12_MAX_MULTISAMPLE_SAMPLE_COUNT
#define D3D12_MAX_MULTISAMPLE_SAMPLE_COUNT 32
#endif
#ifndef DXGI_ERROR_DEVICE_REMOVED
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005L)
#endif

/* One being recorded while the others run */
#define DX12_COMMAND_LISTS 3
/* Textures larger go up through a staging buffer of their own */
#define DX12_TEXTURE_UPLOAD_BUFFER_SIZE (32u * 1024u * 1024u)
#define DX12_MAX_SRVS     16384
#define DX12_MAX_RTVS     8192
#define DX12_MAX_DSVS     128
#define DX12_MAX_SAMPLERS 16384
/* VideoCommon::MAX_PIXEL_SHADER_SAMPLERS */
#define DX12_PIXEL_SAMPLERS 16
/* the per-list descriptors: 8 for each of as many draws as a frame has */
#define DX12_TEMPORARY_SLOTS (8192 * 8)

/* IIDs, without dxguid */
static const GUID s_iid_fence =
   {0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}};
static const GUID s_iid_command_allocator =
   {0x6102dee4, 0xaf59, 0x4b09, {0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24}};
static const GUID s_iid_graphics_command_list =
   {0x5b160d0f, 0xac1b, 0x4185, {0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55}};
static const GUID s_iid_root_signature =
   {0xc54a6b66, 0x72df, 0x4ee8, {0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14}};

typedef HRESULT (WINAPI *dx12_serialize_root_signature_fn)(const D3D12_ROOT_SIGNATURE_DESC *desc,
      D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **blob, ID3DBlob **error_blob);

struct dx12_pending_descriptor
{
   struct dx12_descriptor_heap *heap;
   uint32_t                     index;
};

/* What a command list keeps until the GPU is past it */
struct dx12_command_list_resources
{
   ID3D12CommandAllocator         *allocator;
   ID3D12GraphicsCommandList      *list;
   struct dx12_descriptor_allocator descriptor_allocator;
   struct dx12_sampler_allocator   sampler_allocator;
   /* released once the GPU is past the list; the storage is kept */
   ID3D12Resource                **pending_resources;
   uint32_t                        num_pending_resources;
   uint32_t                        pending_resources_capacity;
   struct dx12_pending_descriptor *pending_descriptors;
   uint32_t                        num_pending_descriptors;
   uint32_t                        pending_descriptors_capacity;
   uint64_t                        ready_fence_value;
};

struct dx12_context
{
   ID3D12Device                      *device;
   ID3D12CommandQueue                *queue;
   ID3D12Fence                       *fence;
   HANDLE                             fence_event;
   struct dx12_command_list_resources lists[DX12_COMMAND_LISTS];
   uint32_t                           current;
   struct dx12_descriptor_heap        srv_heap;
   struct dx12_descriptor_heap        rtv_heap;
   struct dx12_descriptor_heap        dsv_heap;
   struct dx12_sampler_heap           sampler_heap;
   struct dx12_descriptor_handle      null_srv;
   unsigned                           shader_model;
   ID3D12RootSignature               *gx_root_signature;
   ID3D12RootSignature               *utility_root_signature;
   ID3D12RootSignature               *compute_root_signature;
   struct dx12_stream_buffer          upload_buffer;
   struct dx12_context_config         config;
   void                             (*before_execute)(void *opaque);
   void                              *before_execute_opaque;
};

static struct dx12_context *s_ctx;
static common_dynamic_library_t s_d3d12_library;
static dx12_serialize_root_signature_fn s_serialize_root_signature;

#define DX12_RELEASE(object) \
   do \
   { \
      if (object) \
         (object)->lpVtbl->Release(object); \
      (object) = NULL; \
   } while (0)

/* ASSERT_MSG's alert: a yes to go on, else a crash. what is followed by
 * hr's text where it has one. */
static void dx12_context_assert(const char *what, const HRESULT *hr, const char *condition,
      int line, const char *function)
{
   common_hresult_text_t text;
   text.text[0] = '\0';
   if (hr)
      text = dx12_hr_text(*hr);
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, line,
            "An error occurred.\n\n%s%s%s\n\n"
            "  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
            "Ignore and continue?",
            what, hr ? ": " : "", text.text, condition, __FILE__, line, function))
      Crash();
}

#define DX12_CHECK_HR(hr, what, function) \
   do \
   { \
      if (FAILED(hr)) \
      { \
         const HRESULT checked_hr = (hr); \
         dx12_context_assert(what, &checked_hr, "SUCCEEDED(hr)", __LINE__, function); \
      } \
   } while (0)

static void dx12_context_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, "%s",
         what);
}

static void dx12_context_error(const char *what)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__, "%s", what);
}

/* src after what dst holds, cut to fit */
static void dx12_append(char *dst, size_t size, const char *src)
{
   size_t len = strlen(dst);
   while (*src && len + 1 < size)
      dst[len++] = *src++;
   dst[len] = '\0';
}

common_hresult_text_t dx12_hr_text(HRESULT hr)
{
   common_hresult_text_t out = common_hr_text(hr);
   if (hr == DXGI_ERROR_DEVICE_REMOVED && s_ctx && s_ctx->device)
   {
      const common_hresult_text_t reason =
         common_hr_text(s_ctx->device->lpVtbl->GetDeviceRemovedReason(s_ctx->device));
      dx12_append(out.text, sizeof(out.text), "\nDevice removal reason: ");
      dx12_append(out.text, sizeof(out.text), reason.text);
   }
   return out;
}

/* ---- what the other units take from the context */

ID3D12Device *dx12_device(void)
{
   return s_ctx->device;
}

struct dx12_descriptor_heap *dx12_heap(enum dx12_heap_kind kind)
{
   return kind == DX12_HEAP_SRV ? &s_ctx->srv_heap :
          kind == DX12_HEAP_RTV ? &s_ctx->rtv_heap : &s_ctx->dsv_heap;
}

struct dx12_stream_buffer *dx12_upload_buffer(void)
{
   return &s_ctx->upload_buffer;
}

ID3D12RootSignature *dx12_root_signature(enum dx12_root which)
{
   return which == DX12_ROOT_GX ? s_ctx->gx_root_signature :
          which == DX12_ROOT_UTILITY ? s_ctx->utility_root_signature :
          s_ctx->compute_root_signature;
}

bool dx12_context_exists(void)
{
   return s_ctx != NULL;
}

unsigned dx12_shader_model(void)
{
   return s_ctx->shader_model;
}

D3D12_CPU_DESCRIPTOR_HANDLE dx12_null_srv(void)
{
   return s_ctx->null_srv.cpu_handle;
}

ID3D12Fence *dx12_fence_object(void)
{
   return s_ctx->fence;
}

void dx12_context_set_before_execute(void (*callback)(void *opaque), void *opaque)
{
   s_ctx->before_execute        = callback;
   s_ctx->before_execute_opaque = opaque;
}

bool dx12_fence_value_done(uint64_t value)
{
   return s_ctx->fence->lpVtbl->GetCompletedValue(s_ctx->fence) >= value;
}

uint64_t dx12_context_aa_modes(DXGI_FORMAT target)
{
   ID3D12Device *device = s_ctx->device;
   uint64_t aa_modes    = 0;
   uint32_t samples;
   for (samples = 1; samples < D3D12_MAX_MULTISAMPLE_SAMPLE_COUNT; ++samples)
   {
      D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels;
      memset(&levels, 0, sizeof(levels));
      levels.Format      = target;
      levels.SampleCount = samples;
      device->lpVtbl->CheckFeatureSupport(device, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
            &levels, sizeof(levels));
      /* AAModeBit */
      if (levels.NumQualityLevels > 0 && samples <= 64)
         aa_modes |= (uint64_t)1 << (samples - 1);
   }
   return aa_modes;
}

bool dx12_supports_texture_format(DXGI_FORMAT format)
{
   const UINT required = (UINT)D3D12_FORMAT_SUPPORT1_TEXTURE2D
      | (UINT)D3D12_FORMAT_SUPPORT1_TEXTURECUBE | (UINT)D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
   D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
   support.Format   = format;
   support.Support1 = D3D12_FORMAT_SUPPORT1_NONE;
   support.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
   return SUCCEEDED(s_ctx->device->lpVtbl->CheckFeatureSupport(s_ctx->device,
            D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
      && ((UINT)support.Support1 & required) == required;
}

/* ---- fences and command lists */

static void dx12_destroy_pending(struct dx12_command_list_resources *res)
{
   uint32_t i;
   for (i = 0; i < res->num_pending_descriptors; i++)
      dx12_descriptor_heap_free(res->pending_descriptors[i].heap,
            res->pending_descriptors[i].index);
   res->num_pending_descriptors = 0;
   for (i = 0; i < res->num_pending_resources; i++)
      res->pending_resources[i]->lpVtbl->Release(res->pending_resources[i]);
   res->num_pending_resources = 0;
}

void dx12_wait_for_fence(uint64_t fence)
{
   ID3D12Fence *f = s_ctx->fence;
   uint32_t index, i;
   if (dx12_fence.completed >= fence)
      return;

   /* without blocking first, then on the event */
   dx12_fence.completed = f->lpVtbl->GetCompletedValue(f);
   if (dx12_fence.completed < fence)
   {
      const HRESULT hr = f->lpVtbl->SetEventOnCompletion(f, fence, s_ctx->fence_event);
      DX12_CHECK_HR(hr, "Failed to set fence event on completion", "WaitForFence");
      WaitForSingleObject(s_ctx->fence_event, INFINITE);
      dx12_fence.completed = f->lpVtbl->GetCompletedValue(f);
   }

   /* what as many lists as the GPU is past held */
   index = (s_ctx->current + 1) % DX12_COMMAND_LISTS;
   for (i = 0; i < DX12_COMMAND_LISTS; i++)
   {
      struct dx12_command_list_resources *res = &s_ctx->lists[index];
      if (dx12_fence.completed < res->ready_fence_value)
         break;
      dx12_destroy_pending(res);
      index = (index + 1) % DX12_COMMAND_LISTS;
   }
}

static void dx12_move_to_next_command_list(void)
{
   struct dx12_command_list_resources *res;
   s_ctx->current = (s_ctx->current + 1) % DX12_COMMAND_LISTS;
   dx12_fence.current++;

   /* the list may still be running */
   res = &s_ctx->lists[s_ctx->current];
   dx12_wait_for_fence(res->ready_fence_value);

   res->allocator->lpVtbl->Reset(res->allocator);
   res->list->lpVtbl->Reset(res->list, res->allocator, NULL);
   res->descriptor_allocator.current_offset = 0;
   if (dx12_sampler_allocator_should_reset(&res->sampler_allocator))
      dx12_sampler_allocator_reset(&res->sampler_allocator);
   dx12_gpu_heaps[0]      = res->descriptor_allocator.heap;
   dx12_gpu_heaps[1]      = res->sampler_allocator.base.heap;
   dx12_descriptors       = &res->descriptor_allocator;
   dx12_sampler_groups    = &res->sampler_allocator;
   res->ready_fence_value = dx12_fence.current;
   dx12_cmdlist           = res->list;
}

void dx12_context_execute(bool wait)
{
   struct dx12_command_list_resources *res = &s_ctx->lists[s_ctx->current];
   ID3D12CommandList *lists[1];
   HRESULT hr;

   if (s_ctx->before_execute)
      s_ctx->before_execute(s_ctx->before_execute_opaque);

   hr = res->list->lpVtbl->Close(res->list);
   DX12_CHECK_HR(hr, "Failed to close command list", "ExecuteCommandList");
   lists[0] = (ID3D12CommandList*)res->list;
   s_ctx->queue->lpVtbl->ExecuteCommandLists(s_ctx->queue, 1, lists);

   /* the fence passes the list's value when the GPU is done with it */
   hr = s_ctx->queue->lpVtbl->Signal(s_ctx->queue, s_ctx->fence, dx12_fence.current);
   DX12_CHECK_HR(hr, "Failed to signal fence", "ExecuteCommandList");

   dx12_move_to_next_command_list();
   if (wait)
      dx12_wait_for_fence(res->ready_fence_value);
}

void dx12_defer_resource(ID3D12Resource *resource)
{
   struct dx12_command_list_resources *res = &s_ctx->lists[s_ctx->current];
   if (res->num_pending_resources == res->pending_resources_capacity)
   {
      const uint32_t capacity =
         res->pending_resources_capacity ? res->pending_resources_capacity * 2 : 64;
      void *grown = realloc(res->pending_resources, capacity * sizeof(ID3D12Resource*));
      if (!grown)
      {
         dx12_context_alert("Out of memory deferring a resource's destruction");
         return;
      }
      res->pending_resources          = (ID3D12Resource**)grown;
      res->pending_resources_capacity = capacity;
   }
   resource->lpVtbl->AddRef(resource);
   res->pending_resources[res->num_pending_resources++] = resource;
}

void dx12_defer_descriptor(struct dx12_descriptor_heap *heap, uint32_t index)
{
   struct dx12_command_list_resources *res = &s_ctx->lists[s_ctx->current];
   if (res->num_pending_descriptors == res->pending_descriptors_capacity)
   {
      const uint32_t capacity =
         res->pending_descriptors_capacity ? res->pending_descriptors_capacity * 2 : 64;
      void *grown =
         realloc(res->pending_descriptors, capacity * sizeof(struct dx12_pending_descriptor));
      if (!grown)
      {
         dx12_context_alert("Out of memory deferring a descriptor's release");
         return;
      }
      res->pending_descriptors          = (struct dx12_pending_descriptor*)grown;
      res->pending_descriptors_capacity = capacity;
   }
   res->pending_descriptors[res->num_pending_descriptors].heap  = heap;
   res->pending_descriptors[res->num_pending_descriptors].index = index;
   res->num_pending_descriptors++;
}

void dx12_reset_sampler_allocators(void)
{
   unsigned i;
   for (i = 0; i < DX12_COMMAND_LISTS; i++)
      dx12_sampler_allocator_reset(&s_ctx->lists[i].sampler_allocator);
}

static bool dx12_create_fence(void)
{
   ID3D12Device *device = s_ctx->device;
   const HRESULT hr     = device->lpVtbl->CreateFence(device, dx12_fence.completed,
         D3D12_FENCE_FLAG_NONE, &s_iid_fence, (void**)&s_ctx->fence);
   DX12_CHECK_HR(hr, "Failed to create fence", "CreateFence");
   if (FAILED(hr))
      return false;

   s_ctx->fence_event = CreateEvent(NULL, FALSE, FALSE, NULL);
   if (!s_ctx->fence_event)
   {
      dx12_context_assert("Failed to create fence event", NULL, "m_fence_event != nullptr",
            __LINE__, "CreateFence");
      return false;
   }
   return true;
}

static bool dx12_create_command_lists(void)
{
   ID3D12Device *device = s_ctx->device;
   unsigned i;
   for (i = 0; i < DX12_COMMAND_LISTS; i++)
   {
      struct dx12_command_list_resources *res = &s_ctx->lists[i];
      HRESULT hr;
      DX12_RELEASE(res->allocator);
      hr = device->lpVtbl->CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
            &s_iid_command_allocator, (void**)&res->allocator);
      DX12_CHECK_HR(hr, "Failed to create command allocator", "CreateCommandLists");
      if (FAILED(hr))
         return false;

      DX12_RELEASE(res->list);
      hr = device->lpVtbl->CreateCommandList(device, 1, D3D12_COMMAND_LIST_TYPE_DIRECT,
            res->allocator, NULL, &s_iid_graphics_command_list, (void**)&res->list);
      DX12_CHECK_HR(hr, "Failed to create command list", "CreateCommandLists");
      if (FAILED(hr))
         return false;

      /* closed, as each is reset before it is recorded */
      hr = res->list->lpVtbl->Close(res->list);
      DX12_CHECK_HR(hr, "Closing new command list failed", "CreateCommandLists");
      if (FAILED(hr))
         return false;

      if (!dx12_descriptor_allocator_create(&res->descriptor_allocator, device,
               D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, DX12_TEMPORARY_SLOTS)
            || !dx12_sampler_allocator_create(&res->sampler_allocator, device))
         return false;
   }
   dx12_move_to_next_command_list();
   return true;
}

static bool dx12_create_descriptor_heaps(void)
{
   ID3D12Device *device = s_ctx->device;
   D3D12_SHADER_RESOURCE_VIEW_DESC null_srv;
   if (!dx12_descriptor_heap_create(&s_ctx->srv_heap, device,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, DX12_MAX_SRVS)
         || !dx12_descriptor_heap_create(&s_ctx->rtv_heap, device,
            D3D12_DESCRIPTOR_HEAP_TYPE_RTV, DX12_MAX_RTVS)
         || !dx12_descriptor_heap_create(&s_ctx->dsv_heap, device,
            D3D12_DESCRIPTOR_HEAP_TYPE_DSV, DX12_MAX_DSVS)
         || !dx12_sampler_heap_create(&s_ctx->sampler_heap, device, DX12_MAX_SAMPLERS))
      return false;

   /* where samplers are made, to be copied into the lists' own heaps */
   dx12_sampler_cache = &s_ctx->sampler_heap;

   /* what unbound textures read */
   if (!dx12_descriptor_heap_allocate(&s_ctx->srv_heap, &s_ctx->null_srv))
   {
      dx12_context_alert("Failed to allocate null descriptor");
      return false;
   }
   memset(&null_srv, 0, sizeof(null_srv));
   null_srv.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
   null_srv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
   null_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   device->lpVtbl->CreateShaderResourceView(device, NULL, &null_srv, s_ctx->null_srv.cpu_handle);
   return true;
}

/* ---- root signatures */

static void dx12_root_constant(D3D12_ROOT_PARAMETER *rp, UINT reg, UINT num_values,
      D3D12_SHADER_VISIBILITY visibility)
{
   rp->ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   rp->Constants.Num32BitValues = num_values;
   rp->Constants.ShaderRegister = reg;
   rp->Constants.RegisterSpace  = 0;
   rp->ShaderVisibility         = visibility;
}

static void dx12_root_cbv(D3D12_ROOT_PARAMETER *rp, UINT reg, D3D12_SHADER_VISIBILITY visibility)
{
   rp->ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
   rp->Descriptor.ShaderRegister = reg;
   rp->Descriptor.RegisterSpace  = 0;
   rp->ShaderVisibility          = visibility;
}

static void dx12_root_table(D3D12_ROOT_PARAMETER *rp, D3D12_DESCRIPTOR_RANGE *dr,
      D3D12_DESCRIPTOR_RANGE_TYPE type, UINT first_reg, UINT num_regs,
      D3D12_SHADER_VISIBILITY visibility)
{
   dr->RangeType                         = type;
   dr->NumDescriptors                    = num_regs;
   dr->BaseShaderRegister                = first_reg;
   dr->RegisterSpace                     = 0;
   dr->OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
   rp->ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   rp->DescriptorTable.pDescriptorRanges   = dr;
   rp->DescriptorTable.NumDescriptorRanges = 1;
   rp->ShaderVisibility                    = visibility;
}

static bool dx12_build_root_signature(ID3D12RootSignature **out,
      const D3D12_ROOT_PARAMETER *params, UINT num_params)
{
   ID3D12Device *device = s_ctx->device;
   D3D12_ROOT_SIGNATURE_DESC desc;
   ID3DBlob *blob       = NULL;
   ID3DBlob *error_blob = NULL;
   HRESULT hr;

   /* the one replaced goes first, as the C++ ComPtr's & let it go */
   DX12_RELEASE(*out);
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = num_params;
   desc.pParameters   = params;
   desc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS;

   hr = s_serialize_root_signature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error_blob);
   if (FAILED(hr))
   {
      const common_hresult_text_t text = dx12_hr_text(hr);
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to serialize root signature: %s\n%s",
            (const char*)error_blob->lpVtbl->GetBufferPointer(error_blob), text.text);
      DX12_RELEASE(error_blob);
      DX12_RELEASE(blob);
      return false;
   }

   hr = device->lpVtbl->CreateRootSignature(device, 0, blob->lpVtbl->GetBufferPointer(blob),
         blob->lpVtbl->GetBufferSize(blob), &s_iid_root_signature, (void**)out);
   DX12_CHECK_HR(hr, "Failed to create root signature", "BuildRootSignature");
   DX12_RELEASE(error_blob);
   DX12_RELEASE(blob);
   return true;
}

/* GX: the pixel stage's constants, textures and samplers; the vertex
 * stage's constants (three, a fourth where it expands lines and points,
 * else the geometry stage's), its vertices, base vertex and motion vector
 * block; the custom pixel constants; then the bounding box's UAV and the
 * per-pixel lighting constants where each is on, contiguous */
static bool dx12_create_gx_root_signature(void)
{
   const struct dx12_context_config *c = &s_ctx->config;
   const bool vs_expand = *c->supports_vs_line_point_expand
      && (!*c->supports_geometry_shaders || *c->prefer_vs_line_point_expand);
   D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
   D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
   UINT n = 0;
   dx12_root_cbv(&params[n++], 0, D3D12_SHADER_VISIBILITY_PIXEL);
   dx12_root_table(&params[n], &ranges[n], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0,
         DX12_PIXEL_SAMPLERS, D3D12_SHADER_VISIBILITY_PIXEL);
   n++;
   dx12_root_table(&params[n], &ranges[n], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0,
         DX12_PIXEL_SAMPLERS, D3D12_SHADER_VISIBILITY_PIXEL);
   n++;
   dx12_root_cbv(&params[n++], 0, D3D12_SHADER_VISIBILITY_VERTEX);
   dx12_root_cbv(&params[n++], 1, D3D12_SHADER_VISIBILITY_VERTEX);
   dx12_root_cbv(&params[n++], 2, D3D12_SHADER_VISIBILITY_VERTEX);
   if (vs_expand)
      dx12_root_cbv(&params[n++], 3, D3D12_SHADER_VISIBILITY_VERTEX);
   else
      dx12_root_cbv(&params[n++], 0, D3D12_SHADER_VISIBILITY_GEOMETRY);
   dx12_root_table(&params[n], &ranges[n], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 1,
         D3D12_SHADER_VISIBILITY_VERTEX);
   n++;
   dx12_root_constant(&params[n++], 4, 1, D3D12_SHADER_VISIBILITY_VERTEX);
   dx12_root_cbv(&params[n++], 5, D3D12_SHADER_VISIBILITY_VERTEX);
   dx12_root_cbv(&params[n++], 2, D3D12_SHADER_VISIBILITY_PIXEL);
   if (*c->bbox)
   {
      dx12_root_table(&params[n], &ranges[n], D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 1,
            D3D12_SHADER_VISIBILITY_PIXEL);
      n++;
   }
   if (*c->pixel_lighting)
      dx12_root_cbv(&params[n++], 1, D3D12_SHADER_VISIBILITY_PIXEL);
   return dx12_build_root_signature(&s_ctx->gx_root_signature, params, n);
}

/* Utility: a constant buffer for both stages, 8 textures and samplers */
static bool dx12_create_utility_root_signature(void)
{
   D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
   D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
   dx12_root_cbv(&params[ROOT_PARAMETER_PS_CBV], 0, D3D12_SHADER_VISIBILITY_ALL);
   dx12_root_table(&params[ROOT_PARAMETER_PS_SRV], &ranges[ROOT_PARAMETER_PS_SRV],
         D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 8, D3D12_SHADER_VISIBILITY_PIXEL);
   dx12_root_table(&params[ROOT_PARAMETER_PS_SAMPLERS], &ranges[ROOT_PARAMETER_PS_SAMPLERS],
         D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 8, D3D12_SHADER_VISIBILITY_PIXEL);
   return dx12_build_root_signature(&s_ctx->utility_root_signature, params, 3);
}

/* Compute: a constant buffer, 8 textures and samplers, a UAV */
static bool dx12_create_compute_root_signature(void)
{
   D3D12_ROOT_PARAMETER params[NUM_ROOT_PARAMETERS];
   D3D12_DESCRIPTOR_RANGE ranges[NUM_ROOT_PARAMETERS];
   dx12_root_cbv(&params[CS_ROOT_PARAMETER_CBV], 0, D3D12_SHADER_VISIBILITY_ALL);
   dx12_root_table(&params[CS_ROOT_PARAMETER_SRV], &ranges[CS_ROOT_PARAMETER_CBV],
         D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 8, D3D12_SHADER_VISIBILITY_ALL);
   dx12_root_table(&params[CS_ROOT_PARAMETER_SAMPLERS], &ranges[CS_ROOT_PARAMETER_SAMPLERS],
         D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 8, D3D12_SHADER_VISIBILITY_ALL);
   dx12_root_table(&params[CS_ROOT_PARAMETER_UAV], &ranges[CS_ROOT_PARAMETER_UAV],
         D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 1, D3D12_SHADER_VISIBILITY_ALL);
   return dx12_build_root_signature(&s_ctx->compute_root_signature, params, 4);
}

void dx12_recreate_gx_root_signature(void)
{
   DX12_RELEASE(s_ctx->gx_root_signature);
   if (!dx12_create_gx_root_signature())
      dx12_context_alert("Failed to re-create GX root signature.");
}

/* ---- the context's life */

bool dx12_context_create_resources(void)
{
   if (!dx12_create_descriptor_heaps())
      return false;
   if (!dx12_create_gx_root_signature() || !dx12_create_utility_root_signature()
         || !dx12_create_compute_root_signature())
      return false;
   if (!dx12_stream_buffer_allocate(&s_ctx->upload_buffer, DX12_TEXTURE_UPLOAD_BUFFER_SIZE, true))
   {
      dx12_context_alert("Failed to create texture upload buffer");
      return false;
   }
   return true;
}

void dx12_context_destroy(void)
{
   struct dx12_context *ctx = s_ctx;
   int i;
   if (ctx)
   {
      /* what the lists still hold goes once the GPU is past the last one
       * run; the one being recorded never runs */
      if (ctx->fence && ctx->fence_event && dx12_fence.current > 0)
         dx12_wait_for_fence(dx12_fence.current - 1);
      if (ctx->fence_event)
         CloseHandle(ctx->fence_event);
      for (i = 0; i < DX12_COMMAND_LISTS; i++)
      {
         struct dx12_command_list_resources *res = &ctx->lists[i];
         dx12_destroy_pending(res);
         free(res->pending_resources);
         free(res->pending_descriptors);
         dx12_descriptor_allocator_destroy(&res->descriptor_allocator);
         dx12_descriptor_allocator_destroy(&res->sampler_allocator.base);
      }
      dx12_stream_buffer_destroy(&ctx->upload_buffer);
      dx12_cmdlist        = NULL;
      dx12_descriptors    = NULL;
      dx12_sampler_groups = NULL;
      dx12_sampler_cache  = NULL;
      dx12_gpu_heaps[0]   = NULL;
      dx12_gpu_heaps[1]   = NULL;
      dx12_sampler_heap_destroy(&ctx->sampler_heap);
      dx12_descriptor_heap_destroy(&ctx->dsv_heap);
      dx12_descriptor_heap_destroy(&ctx->rtv_heap);
      dx12_descriptor_heap_destroy(&ctx->srv_heap);
      /* the objects in the order the C++ members went */
      DX12_RELEASE(ctx->compute_root_signature);
      DX12_RELEASE(ctx->utility_root_signature);
      DX12_RELEASE(ctx->gx_root_signature);
      for (i = DX12_COMMAND_LISTS - 1; i >= 0; i--)
      {
         DX12_RELEASE(ctx->lists[i].list);
         DX12_RELEASE(ctx->lists[i].allocator);
      }
      DX12_RELEASE(ctx->fence);
      DX12_RELEASE(ctx->queue);
      DX12_RELEASE(ctx->device);
      free(ctx);
      s_ctx = NULL;
   }
   s_serialize_root_signature = NULL;
   common_dynamic_library_close(&s_d3d12_library);
}

bool dx12_context_create(ID3D12Device *device, ID3D12CommandQueue *queue,
      const struct dx12_context_config *config)
{
   D3D12_FEATURE_DATA_SHADER_MODEL model;
   if (s_ctx && !common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__,
            __LINE__,
            "An error occurred.\n\n"
            "  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
            "Ignore and continue?",
            "!g_dx_context", __FILE__, __LINE__, "CreateWithExternalDevice"))
      Crash();

   s_serialize_root_signature = NULL;
   if (common_dynamic_library_open(&s_d3d12_library, "d3d12.dll"))
   {
      /* a function's address, as the library hands it over */
      void *symbol = common_dynamic_library_symbol(&s_d3d12_library,
            "D3D12SerializeRootSignature");
      memcpy(&s_serialize_root_signature, &symbol, sizeof(symbol));
   }
   if (!s_serialize_root_signature)
   {
      dx12_context_error("d3d12.dll could not be loaded.");
      common_dynamic_library_close(&s_d3d12_library);
      return false;
   }

   s_ctx = (struct dx12_context*)calloc(1, sizeof(*s_ctx));
   if (!s_ctx)
   {
      dx12_context_alert("Out of memory creating the Direct3D 12 context");
      common_dynamic_library_close(&s_d3d12_library);
      return false;
   }
   s_ctx->current      = DX12_COMMAND_LISTS - 1;
   s_ctx->shader_model = 50;
   s_ctx->config       = *config;
   dx12_fence.current   = 0;
   dx12_fence.completed = 0;
   dx12_stream_buffer_init(&s_ctx->upload_buffer);

   device->lpVtbl->AddRef(device);
   s_ctx->device = device;
   queue->lpVtbl->AddRef(queue);
   s_ctx->queue = queue;

   /* DXIL where the device runs shader model 6.0 */
   model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
   if (SUCCEEDED(device->lpVtbl->CheckFeatureSupport(device, D3D12_FEATURE_SHADER_MODEL, &model,
            sizeof(model)))
         && model.HighestShaderModel >= D3D_SHADER_MODEL_6_0)
      s_ctx->shader_model = 60;

   if (!dx12_create_fence())
   {
      dx12_context_error("Failed to create fence");
      dx12_context_destroy();
      return false;
   }
   if (!dx12_create_command_lists())
   {
      dx12_context_error("Failed to create command lists");
      dx12_context_destroy();
      return false;
   }
   return true;
}
