/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's memory it hands out by the piece: descriptor
 * heaps (fixed slots, and per command list runs of them), the samplers
 * and sampler groups, and the stream buffers uniforms, vertices, texels
 * and uploads are written into. */

#ifndef VIDEOBACKENDS_D3D12_DX12HEAPS_H
#define VIDEOBACKENDS_D3D12_DX12HEAPS_H

#include <stddef.h>
#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <queues/retro_deque.h>

#include "VideoCommon/GfxBackend.h"

#ifndef D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE
#define D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE 2048
#endif

/* The pixel stage's samplers (VideoCommon::MAX_PIXEL_SHADER_SAMPLERS) */
#define DX12_SAMPLERS 16
/* The sampler groups a shader-visible sampler heap holds */
#define DX12_SAMPLER_GROUPS (D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE / DX12_SAMPLERS)

RETRO_BEGIN_DECLS

/* The queue's fence, kept by the context: the value the command list
 * being recorded will signal, and the last value the queue was seen to
 * pass */
struct dx12_fence_values
{
   uint64_t current;
   uint64_t completed;
};

extern struct dx12_fence_values dx12_fence;

/* What the context gives these: its device, and a wait until the queue
 * passes fence */
ID3D12Device *dx12_device(void);
void dx12_wait_for_fence(uint64_t fence);

/* A descriptor: set (cpu_handle.ptr not 0) once handed out */
struct dx12_descriptor_handle
{
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle;
   uint32_t                    index;
};

/* A CPU heap of descriptors made once and freed one by one */
struct dx12_descriptor_heap
{
   D3D12_CPU_DESCRIPTOR_HANDLE heap_base_cpu;
   ID3D12DescriptorHeap       *heap;
   /* one bit per descriptor, set while it is free */
   uint64_t                   *free_slots;
   uint32_t                    num_descriptors;
   uint32_t                    increment_size;
   uint32_t                    free_slot_words;
};

/* The samplers made, each made once: a CPU heap, kept sorted by state */
struct dx12_sampler_cache_entry
{
   uint64_t                    key;
   D3D12_CPU_DESCRIPTOR_HANDLE handle;
};

struct dx12_sampler_heap
{
   D3D12_CPU_DESCRIPTOR_HANDLE      heap_base_cpu;
   ID3D12DescriptorHeap            *heap;
   struct dx12_sampler_cache_entry *samplers;
   uint32_t                         num_descriptors;
   uint32_t                         increment_size;
   uint32_t                         current_offset;
   uint32_t                         sampler_count;
};

/* A shader-visible heap handed out in runs, emptied whole */
struct dx12_descriptor_allocator
{
   D3D12_CPU_DESCRIPTOR_HANDLE heap_base_cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE heap_base_gpu;
   ID3D12DescriptorHeap       *heap;
   uint32_t                    increment_size;
   uint32_t                    num_descriptors;
   uint32_t                    current_offset;
};

/* The pixel stage's samplers, as SamplerState is laid out */
struct dx12_sampler_set
{
   struct gfx_sampler_state states[DX12_SAMPLERS];
};

struct dx12_sampler_group
{
   struct dx12_sampler_set     states;
   D3D12_GPU_DESCRIPTOR_HANDLE handle;
};

/* A shader-visible sampler heap of groups, each made once, sorted by
 * their states' bytes */
struct dx12_sampler_allocator
{
   struct dx12_descriptor_allocator base;
   struct dx12_sampler_group        groups[DX12_SAMPLER_GROUPS];
   uint32_t                         group_count;
};

/* A fence and where the buffer was written up to when it was current */
struct dx12_tracked_fence
{
   uint64_t fence;
   uint32_t offset;
};

RETRO_DEQUE_DEFINE(dx12_tracked_fences, struct dx12_tracked_fence);

/* A mapped buffer written front to back and around again, behind the
 * queue's fences */
struct dx12_stream_buffer
{
   D3D12_GPU_VIRTUAL_ADDRESS gpu_pointer;
   ID3D12Resource           *buffer;
   uint8_t                  *host_pointer;
   dx12_tracked_fences_t     tracked_fences;
   uint32_t                  size;
   uint32_t                  current_offset;
   uint32_t                  current_gpu_position;
   uint32_t                  last_allocation_size;
};

bool dx12_descriptor_heap_create(struct dx12_descriptor_heap *h, ID3D12Device *device,
      D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t num_descriptors);
void dx12_descriptor_heap_destroy(struct dx12_descriptor_heap *h);
/* The lowest free descriptor */
bool dx12_descriptor_heap_allocate(struct dx12_descriptor_heap *h,
      struct dx12_descriptor_handle *handle);
void dx12_descriptor_heap_free(struct dx12_descriptor_heap *h, uint32_t index);

bool dx12_sampler_heap_create(struct dx12_sampler_heap *h, ID3D12Device *device,
      uint32_t num_descriptors);
void dx12_sampler_heap_destroy(struct dx12_sampler_heap *h);
/* The descriptor of a sampler of state ss, made the first time */
bool dx12_sampler_heap_lookup(struct dx12_sampler_heap *h, const struct gfx_sampler_state *ss,
      D3D12_CPU_DESCRIPTOR_HANDLE *handle);
void dx12_sampler_heap_clear(struct dx12_sampler_heap *h);

bool dx12_descriptor_allocator_create(struct dx12_descriptor_allocator *a,
      ID3D12Device *device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t num_descriptors);
void dx12_descriptor_allocator_destroy(struct dx12_descriptor_allocator *a);
/* num_handles descriptors in a run, the first in *out_base_handle */
bool dx12_descriptor_allocator_allocate(struct dx12_descriptor_allocator *a,
      uint32_t num_handles, struct dx12_descriptor_handle *out_base_handle);

bool dx12_sampler_allocator_create(struct dx12_sampler_allocator *a, ID3D12Device *device);
/* The group of the samplers sss names, copied from the sampler heap the
 * first time; false when the allocator is full (it is to be reset) */
bool dx12_sampler_allocator_group(struct dx12_sampler_allocator *a,
      struct dx12_sampler_heap *samplers, const struct dx12_sampler_set *sss,
      D3D12_GPU_DESCRIPTOR_HANDLE *handle);
/* Whether more than half the heap is used */
bool dx12_sampler_allocator_should_reset(const struct dx12_sampler_allocator *a);
void dx12_sampler_allocator_reset(struct dx12_sampler_allocator *a);

void dx12_stream_buffer_init(struct dx12_stream_buffer *b);
void dx12_stream_buffer_destroy(struct dx12_stream_buffer *b);
/* cpu_cached: CPU-cached system memory, for memory written in place
 * (texels decoded into it); the upload heap when the device has none */
bool dx12_stream_buffer_allocate(struct dx12_stream_buffer *b, uint32_t size, bool cpu_cached);
/* Room for num_bytes at alignment at current_offset; false when it needs
 * the command list being recorded to run first */
bool dx12_stream_buffer_reserve(struct dx12_stream_buffer *b, uint32_t num_bytes,
      uint32_t alignment);
void dx12_stream_buffer_commit(struct dx12_stream_buffer *b, uint32_t final_num_bytes);

RETRO_END_DECLS

#endif
