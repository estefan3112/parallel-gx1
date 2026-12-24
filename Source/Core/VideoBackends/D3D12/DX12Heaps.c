/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's descriptor heaps, samplers and stream
 * buffers (DX12Heaps.h). */

#include <stdlib.h>
#include <string.h>

#include <compat/intrinsics.h>

#include "VideoBackends/D3D12/DX12Heaps.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/GfxState.h"

struct dx12_fence_values dx12_fence;

/* IID_ID3D12DescriptorHeap and IID_ID3D12Resource, without dxguid */
static const GUID s_iid_descriptor_heap =
   {0x8efb471d, 0x616c, 0x4f49, {0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51}};
static const GUID s_iid_resource =
   {0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

/* GetCPU/GPUDescriptorHandleForHeapStart return a struct, which the C
 * declarations of older SDKs get wrong: called as the ABI has them, by a
 * pointer to where the handle goes */
typedef void (STDMETHODCALLTYPE *dx12_any_fn)(void);
typedef void (STDMETHODCALLTYPE *dx12_heap_cpu_start_fn)(ID3D12DescriptorHeap *heap,
      D3D12_CPU_DESCRIPTOR_HANDLE *out);
typedef void (STDMETHODCALLTYPE *dx12_heap_gpu_start_fn)(ID3D12DescriptorHeap *heap,
      D3D12_GPU_DESCRIPTOR_HANDLE *out);

static D3D12_CPU_DESCRIPTOR_HANDLE dx12_heap_cpu_start(ID3D12DescriptorHeap *heap)
{
   D3D12_CPU_DESCRIPTOR_HANDLE out;
   ((dx12_heap_cpu_start_fn)(dx12_any_fn)heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(heap,
         &out);
   return out;
}

static D3D12_GPU_DESCRIPTOR_HANDLE dx12_heap_gpu_start(ID3D12DescriptorHeap *heap)
{
   D3D12_GPU_DESCRIPTOR_HANDLE out;
   ((dx12_heap_gpu_start_fn)(dx12_any_fn)heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(heap,
         &out);
   return out;
}

static void dx12_heaps_failed(const char *what, HRESULT hr)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "%s failed: 0x%08lX", what, (unsigned long)hr);
}

/* A heap of num_descriptors of type, made shader-visible by flags */
static ID3D12DescriptorHeap *dx12_heap_make(ID3D12Device *device,
      D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t num_descriptors,
      D3D12_DESCRIPTOR_HEAP_FLAGS flags, const char *what)
{
   D3D12_DESCRIPTOR_HEAP_DESC desc;
   ID3D12DescriptorHeap *heap = NULL;
   HRESULT hr;
   desc.Type           = type;
   desc.NumDescriptors = num_descriptors;
   desc.Flags          = flags;
   desc.NodeMask       = 0;
   hr = device->lpVtbl->CreateDescriptorHeap(device, &desc, &s_iid_descriptor_heap,
         (void**)&heap);
   if (FAILED(hr))
   {
      dx12_heaps_failed(what, hr);
      return NULL;
   }
   return heap;
}

static void dx12_heap_release(ID3D12DescriptorHeap **heap)
{
   if (*heap)
      (*heap)->lpVtbl->Release(*heap);
   *heap = NULL;
}

bool dx12_descriptor_heap_create(struct dx12_descriptor_heap *h, ID3D12Device *device,
      D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t num_descriptors)
{
   uint32_t word;
   h->heap = dx12_heap_make(device, type, num_descriptors, D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
         "Creating a descriptor heap");
   if (!h->heap)
      return false;
   h->heap_base_cpu   = dx12_heap_cpu_start(h->heap);
   h->num_descriptors = num_descriptors;
   h->increment_size  = device->lpVtbl->GetDescriptorHandleIncrementSize(device, type);

   /* every descriptor free */
   free(h->free_slots);
   h->free_slot_words = (num_descriptors + 63) / 64;
   h->free_slots      = (uint64_t*)malloc(h->free_slot_words * sizeof(uint64_t));
   if (!h->free_slots)
   {
      h->free_slot_words = 0;
      return false;
   }
   for (word = 0; word < h->free_slot_words; word++)
      h->free_slots[word] = ~(uint64_t)0;
   if (num_descriptors % 64)
      h->free_slots[h->free_slot_words - 1] = ((uint64_t)1 << (num_descriptors % 64)) - 1;
   return true;
}

void dx12_descriptor_heap_destroy(struct dx12_descriptor_heap *h)
{
   free(h->free_slots);
   h->free_slots      = NULL;
   h->free_slot_words = 0;
   dx12_heap_release(&h->heap);
}

bool dx12_descriptor_heap_allocate(struct dx12_descriptor_heap *h,
      struct dx12_descriptor_handle *handle)
{
   uint32_t word;
   for (word = 0; word < h->free_slot_words; word++)
   {
      const uint64_t free_bits = h->free_slots[word];
      uint32_t index;
      if (!free_bits)
         continue;
      index                  = word * 64 + compat_ctz_u64(free_bits);
      h->free_slots[word]    = free_bits & (free_bits - 1);
      handle->index          = index;
      handle->cpu_handle.ptr = h->heap_base_cpu.ptr + (SIZE_T)index * h->increment_size;
      handle->gpu_handle.ptr = 0;
      return true;
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Out of fixed descriptors");
   return false;
}

void dx12_descriptor_heap_free(struct dx12_descriptor_heap *h, uint32_t index)
{
   if (index < h->num_descriptors)
      h->free_slots[index / 64] |= (uint64_t)1 << (index % 64);
}

/* A sampler's description from its state's words (RenderState.h's
 * SamplerState) */
static void dx12_sampler_desc(D3D12_SAMPLER_DESC *desc, const struct gfx_sampler_state *state)
{
   static const D3D12_FILTER filters[8] = {
      /* by mip, min, mag linear */
      D3D12_FILTER_MIN_MAG_MIP_POINT,              /* none */
      D3D12_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT, /* mag */
      D3D12_FILTER_MIN_LINEAR_MAG_MIP_POINT,       /* min */
      D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT,       /* min mag */
      D3D12_FILTER_MIN_MAG_POINT_MIP_LINEAR,       /* mip */
      D3D12_FILTER_MIN_POINT_MAG_MIP_LINEAR,       /* mip mag */
      D3D12_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR, /* mip min */
      D3D12_FILTER_MIN_MAG_MIP_LINEAR              /* all */
   };
   /* wrap 3 is never set; clamped as 0 is */
   static const D3D12_TEXTURE_ADDRESS_MODE address_modes[4] = {
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
      D3D12_TEXTURE_ADDRESS_MODE_MIRROR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP
   };
   const uint32_t tm0        = state->tm0;
   const uint32_t tm1        = state->tm1;
   const uint32_t anisotropy = TM0_ANISOTROPY(tm0);
   /* bits 0, 1, 2: min, mag, mip linear */
   desc->Filter         = filters[TM0_MIP_LINEAR(tm0) << 2 | TM0_MIN_LINEAR(tm0) << 1
      | TM0_MAG_LINEAR(tm0)];
   desc->AddressU       = address_modes[TM0_WRAP_U(tm0)];
   desc->AddressV       = address_modes[TM0_WRAP_V(tm0)];
   desc->AddressW       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias     = TM0_LOD_BIAS(tm0);
   desc->MaxAnisotropy  = 0;
   desc->ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
   desc->BorderColor[0] = 0.f;
   desc->BorderColor[1] = 0.f;
   desc->BorderColor[2] = 0.f;
   desc->BorderColor[3] = 0.f;
   desc->MinLOD         = TM1_MIN_LOD(tm1);
   desc->MaxLOD         = TM1_MAX_LOD(tm1);
   if (anisotropy)
   {
      desc->Filter        = D3D12_FILTER_ANISOTROPIC;
      desc->MaxAnisotropy = 1u << anisotropy;
   }
}

bool dx12_sampler_heap_create(struct dx12_sampler_heap *h, ID3D12Device *device,
      uint32_t num_descriptors)
{
   h->heap = dx12_heap_make(device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, num_descriptors,
         D3D12_DESCRIPTOR_HEAP_FLAG_NONE, "Creating the sampler descriptor heap");
   if (!h->heap)
      return false;
   h->num_descriptors = num_descriptors;
   free(h->samplers);
   h->samplers        = (struct dx12_sampler_cache_entry*)malloc(
         num_descriptors * sizeof(*h->samplers));
   h->sampler_count   = 0;
   h->current_offset  = 0;
   if (!h->samplers)
      return false;
   h->increment_size  = device->lpVtbl->GetDescriptorHandleIncrementSize(device,
         D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
   h->heap_base_cpu   = dx12_heap_cpu_start(h->heap);
   return true;
}

void dx12_sampler_heap_destroy(struct dx12_sampler_heap *h)
{
   free(h->samplers);
   h->samplers = NULL;
   dx12_heap_release(&h->heap);
}

bool dx12_sampler_heap_lookup(struct dx12_sampler_heap *h, const struct gfx_sampler_state *ss,
      D3D12_CPU_DESCRIPTOR_HANDLE *handle)
{
   D3D12_SAMPLER_DESC desc;
   D3D12_CPU_DESCRIPTOR_HANDLE made;
   ID3D12Device *device;
   const uint64_t key = ss->tm0 | (uint64_t)ss->tm1 << 32;
   uint32_t low       = 0;
   uint32_t high      = h->sampler_count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (h->samplers[mid].key < key)
         low  = mid + 1;
      else
         high = mid;
   }
   if (low < h->sampler_count && h->samplers[low].key == key)
   {
      *handle = h->samplers[low].handle;
      return true;
   }

   if (h->current_offset == h->num_descriptors)
   {
      /* the descriptors are copied before a command list runs, so the heap
       * can be emptied at any time */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Out of samplers, resetting CPU heap");
      dx12_sampler_heap_clear(h);
      low = 0;
   }

   dx12_sampler_desc(&desc, ss);
   made.ptr = h->heap_base_cpu.ptr + (SIZE_T)h->current_offset * h->increment_size;
   device   = dx12_device();
   device->lpVtbl->CreateSampler(device, &desc, made);
   memmove(h->samplers + low + 1, h->samplers + low,
         (h->sampler_count - low) * sizeof(*h->samplers));
   h->samplers[low].key    = key;
   h->samplers[low].handle = made;
   h->sampler_count++;
   h->current_offset++;
   *handle = made;
   return true;
}

void dx12_sampler_heap_clear(struct dx12_sampler_heap *h)
{
   h->sampler_count  = 0;
   h->current_offset = 0;
}

bool dx12_descriptor_allocator_create(struct dx12_descriptor_allocator *a,
      ID3D12Device *device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t num_descriptors)
{
   a->heap = dx12_heap_make(device, type, num_descriptors,
         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
         "Creating a descriptor heap for a linear allocator");
   if (!a->heap)
      return false;
   a->num_descriptors = num_descriptors;
   a->current_offset  = 0;
   a->increment_size  = device->lpVtbl->GetDescriptorHandleIncrementSize(device, type);
   a->heap_base_cpu   = dx12_heap_cpu_start(a->heap);
   a->heap_base_gpu   = dx12_heap_gpu_start(a->heap);
   return true;
}

void dx12_descriptor_allocator_destroy(struct dx12_descriptor_allocator *a)
{
   dx12_heap_release(&a->heap);
}

bool dx12_descriptor_allocator_allocate(struct dx12_descriptor_allocator *a,
      uint32_t num_handles, struct dx12_descriptor_handle *out_base_handle)
{
   if (a->current_offset + num_handles > a->num_descriptors)
      return false;
   out_base_handle->index          = a->current_offset;
   out_base_handle->cpu_handle.ptr = a->heap_base_cpu.ptr
      + (SIZE_T)a->current_offset * a->increment_size;
   out_base_handle->gpu_handle.ptr = a->heap_base_gpu.ptr
      + (UINT64)a->current_offset * a->increment_size;
   a->current_offset              += num_handles;
   return true;
}

bool dx12_sampler_allocator_create(struct dx12_sampler_allocator *a, ID3D12Device *device)
{
   a->group_count = 0;
   return dx12_descriptor_allocator_create(&a->base, device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
         D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE);
}

bool dx12_sampler_allocator_group(struct dx12_sampler_allocator *a,
      struct dx12_sampler_heap *samplers, const struct dx12_sampler_set *sss,
      D3D12_GPU_DESCRIPTOR_HANDLE *handle)
{
   static const UINT source_sizes[DX12_SAMPLERS] = {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
   };
   static const UINT dest_size = DX12_SAMPLERS;
   D3D12_CPU_DESCRIPTOR_HANDLE source_handles[DX12_SAMPLERS];
   struct dx12_descriptor_handle allocation;
   ID3D12Device *device;
   uint32_t i;
   uint32_t low  = 0;
   uint32_t high = a->group_count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (memcmp(&a->groups[mid].states, sss, sizeof(*sss)) < 0)
         low  = mid + 1;
      else
         high = mid;
   }
   if (low < a->group_count && !memcmp(&a->groups[low].states, sss, sizeof(*sss)))
   {
      *handle = a->groups[low].handle;
      return true;
   }

   if (a->group_count == DX12_SAMPLER_GROUPS)
      return false;
   if (!dx12_descriptor_allocator_allocate(&a->base, DX12_SAMPLERS, &allocation))
      return false;
   for (i = 0; i < DX12_SAMPLERS; i++)
      if (!dx12_sampler_heap_lookup(samplers, &sss->states[i], &source_handles[i]))
         return false;
   device = dx12_device();
   device->lpVtbl->CopyDescriptors(device, 1, &allocation.cpu_handle, &dest_size,
         DX12_SAMPLERS, source_handles, source_sizes, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

   for (i = a->group_count; i > low; i--)
      a->groups[i] = a->groups[i - 1];
   a->groups[low].states = *sss;
   a->groups[low].handle = allocation.gpu_handle;
   a->group_count++;
   *handle = allocation.gpu_handle;
   return true;
}

bool dx12_sampler_allocator_should_reset(const struct dx12_sampler_allocator *a)
{
   /* reset once more than half the heap is used: few sampler sets a frame
    * then cost no copying */
   return a->group_count >= D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE / 2;
}

void dx12_sampler_allocator_reset(struct dx12_sampler_allocator *a)
{
   a->base.current_offset = 0;
   a->group_count         = 0;
}

void dx12_stream_buffer_init(struct dx12_stream_buffer *b)
{
   b->gpu_pointer          = 0;
   b->buffer               = NULL;
   b->host_pointer         = NULL;
   b->size                 = 0;
   b->current_offset       = 0;
   b->current_gpu_position = 0;
   b->last_allocation_size = 0;
   dx12_tracked_fences_init(&b->tracked_fences, 64);
}

void dx12_stream_buffer_destroy(struct dx12_stream_buffer *b)
{
   dx12_tracked_fences_free(&b->tracked_fences);
   if (b->host_pointer)
   {
      D3D12_RANGE written;
      written.Begin = 0;
      written.End   = b->size;
      b->buffer->lpVtbl->Unmap(b->buffer, 0, &written);
      b->host_pointer = NULL;
   }
   /* made and gone at shutdown: released now, not deferred */
   if (b->buffer)
      b->buffer->lpVtbl->Release(b->buffer);
   b->buffer = NULL;
}

bool dx12_stream_buffer_allocate(struct dx12_stream_buffer *b, uint32_t size, bool cpu_cached)
{
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   D3D12_RANGE read_range;
   ID3D12Device *device = dx12_device();
   HRESULT hr           = E_FAIL;

   desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc.Alignment          = 0;
   desc.Width              = size;
   desc.Height             = 1;
   desc.DepthOrArraySize   = 1;
   desc.MipLevels          = 1;
   desc.Format             = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count   = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   heap.CreationNodeMask     = 0;
   heap.VisibleNodeMask      = 0;
   if (cpu_cached)
   {
      heap.Type                 = D3D12_HEAP_TYPE_CUSTOM;
      heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
      heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
      hr = device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &s_iid_resource, (void**)&b->buffer);
   }
   if (FAILED(hr))
   {
      heap.Type                 = D3D12_HEAP_TYPE_UPLOAD;
      heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
      hr = device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &s_iid_resource, (void**)&b->buffer);
   }
   if (FAILED(hr))
   {
      dx12_heaps_failed("Allocating a stream buffer", hr);
      b->buffer = NULL;
      return false;
   }

   read_range.Begin = 0;
   read_range.End   = 0;
   hr = b->buffer->lpVtbl->Map(b->buffer, 0, &read_range, (void**)&b->host_pointer);
   if (FAILED(hr))
   {
      dx12_heaps_failed("Mapping a stream buffer", hr);
      b->host_pointer = NULL;
      return false;
   }

   b->size                 = size;
   b->gpu_pointer          = b->buffer->lpVtbl->GetGPUVirtualAddress(b->buffer);
   b->current_offset       = 0;
   b->current_gpu_position = 0;
   dx12_tracked_fences_clear(&b->tracked_fences);
   return true;
}

static uint32_t dx12_align_up(uint32_t value, uint32_t alignment)
{
   return (value + alignment - 1) / alignment * alignment;
}

/* Where the queue has read up to, by the fences it passed */
static void dx12_stream_buffer_update_gpu_position(struct dx12_stream_buffer *b)
{
   const uint64_t completed = dx12_fence.completed;
   while (!dx12_tracked_fences_empty(&b->tracked_fences)
         && completed >= dx12_tracked_fences_front(&b->tracked_fences)->fence)
   {
      b->current_gpu_position = dx12_tracked_fences_front(&b->tracked_fences)->offset;
      dx12_tracked_fences_pop_front(&b->tracked_fences);
   }
}

/* The offset written up to, by the fence the command list being recorded
 * will signal */
static void dx12_stream_buffer_update_fence_position(struct dx12_stream_buffer *b)
{
   struct dx12_tracked_fence tracked;
   if (b->current_offset == b->current_gpu_position)
      return;
   tracked.fence = dx12_fence.current;
   if (!dx12_tracked_fences_empty(&b->tracked_fences)
         && dx12_tracked_fences_back(&b->tracked_fences)->fence == tracked.fence)
   {
      dx12_tracked_fences_back(&b->tracked_fences)->offset = b->current_offset;
      return;
   }
   dx12_stream_buffer_update_gpu_position(b);
   tracked.offset = b->current_offset;
   dx12_tracked_fences_push_back_growing(&b->tracked_fences, &tracked);
}

/* Waits on as few fences as free num_bytes */
static bool dx12_stream_buffer_wait_for_space(struct dx12_stream_buffer *b, uint32_t num_bytes)
{
   struct dx12_tracked_fence waited;
   uint32_t new_offset       = 0;
   uint32_t new_gpu_position = 0;
   const size_t count        = dx12_tracked_fences_count(&b->tracked_fences);
   size_t gone;
   size_t i;
   for (i = 0; i < count; i++)
   {
      const uint32_t gpu_position = dx12_tracked_fences_at(&b->tracked_fences, i)->offset;
      /* the last resort: a command list run with nothing more written, so
       * once its fence passes the whole buffer is free */
      if (b->current_offset == gpu_position)
      {
         new_offset       = 0;
         new_gpu_position = 0;
         break;
      }
      if (b->current_offset > gpu_position)
      {
         /* in front of the queue: the rest of the buffer, or from its start
          * up to (and not onto) where the queue is */
         if (b->size - b->current_offset >= num_bytes)
         {
            new_offset       = b->current_offset;
            new_gpu_position = gpu_position;
            break;
         }
         if (gpu_position > num_bytes)
         {
            new_offset       = 0;
            new_gpu_position = gpu_position;
            break;
         }
      }
      else if (gpu_position - b->current_offset > num_bytes)
      {
         /* behind the queue: up to (and not onto) where it is */
         new_offset       = b->current_offset;
         new_gpu_position = gpu_position;
         break;
      }
   }

   /* none, or the command list being recorded is to run first */
   if (i == count
         || dx12_tracked_fences_at(&b->tracked_fences, i)->fence == dx12_fence.current)
      return false;

   waited = *dx12_tracked_fences_at(&b->tracked_fences, i);
   dx12_wait_for_fence(waited.fence);
   /* the fences up to this one, or all of them when it lines the queue up
    * with the offset */
   gone = b->current_offset == waited.offset ? dx12_tracked_fences_count(&b->tracked_fences)
      : i + 1;
   while (gone--)
      dx12_tracked_fences_pop_front(&b->tracked_fences);
   b->current_offset       = new_offset;
   b->current_gpu_position = new_gpu_position;
   return true;
}

bool dx12_stream_buffer_reserve(struct dx12_stream_buffer *b, uint32_t num_bytes,
      uint32_t alignment)
{
   const uint32_t required_bytes = num_bytes + alignment;
   if (required_bytes > b->size)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Attempting to allocate %u bytes from a %u byte stream buffer",
            (unsigned)num_bytes, (unsigned)b->size);
      return false;
   }

   dx12_stream_buffer_update_fence_position(b);
   if (b->current_offset >= b->current_gpu_position)
   {
      /* in front of the queue: here, or from the start up to (and not onto)
       * where the queue is */
      if (required_bytes <= b->size - b->current_offset)
      {
         b->current_offset       = dx12_align_up(b->current_offset, alignment);
         b->last_allocation_size = num_bytes;
         return true;
      }
      if (required_bytes < b->current_gpu_position)
      {
         b->current_offset       = 0;
         b->last_allocation_size = num_bytes;
         return true;
      }
   }
   else if (required_bytes < b->current_gpu_position - b->current_offset)
   {
      b->current_offset       = dx12_align_up(b->current_offset, alignment);
      b->last_allocation_size = num_bytes;
      return true;
   }

   if (dx12_stream_buffer_wait_for_space(b, required_bytes))
   {
      b->current_offset       = dx12_align_up(b->current_offset, alignment);
      b->last_allocation_size = num_bytes;
      return true;
   }
   return false;
}

void dx12_stream_buffer_commit(struct dx12_stream_buffer *b, uint32_t final_num_bytes)
{
   b->current_offset += final_num_bytes;
}
