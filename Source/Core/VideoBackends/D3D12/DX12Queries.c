/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's occlusion queries and bounding box
 * (DX12Queries.h). */

#include <string.h>

#include "VideoBackends/D3D12/DX12Queries.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoBackends/D3D12/DX12Textures.h"

/* Occlusion queries in flight: 64 were too few for some games, 128
 * enough */
#define DX12_QUERIES 512u
/* The native EFB the counts are scaled to */
#define DX12_EFB_WIDTH 640u
#define DX12_EFB_HEIGHT 528u
/* PerfQueryGroup and PerfQueryType */
#define PQG_ZCOMP_ZCOMPLOC 0
#define PQG_ZCOMP 1
#define PQG_EFB_COPY_CLOCKS 2
#define PQ_ZCOMP_INPUT_ZCOMPLOC 0
#define PQ_ZCOMP_OUTPUT_ZCOMPLOC 1
#define PQ_ZCOMP_INPUT 2
#define PQ_ZCOMP_OUTPUT 3
#define PQ_BLEND_INPUT 4
#define PQ_EFB_COPY_CLOCKS 5

/* The bounding box's four values, and room for this many updates a frame */
#define DX12_BBOX_VALUES 4u
#define DX12_BBOX_SIZE (DX12_BBOX_VALUES * 4u)
#define DX12_BBOX_UPDATES 128u

static const GUID s_iid_query_heap =
   {0x0d9658ae, 0xed45, 0x469e, {0xa6, 0x1d, 0x97, 0x0e, 0xc5, 0x83, 0xca, 0xb4}};
static const GUID s_iid_resource =
   {0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

/* A query's slot: resolved into the readback buffer by the command list
 * that signals fence_value */
struct dx12_query
{
   uint64_t fence_value;
   uint32_t group;
   bool     has_value;
   bool     resolved;
};

static struct
{
   struct dx12_query queries[DX12_QUERIES];
   ID3D12QueryHeap  *heap;
   ID3D12Resource   *readback;
   uint32_t          unresolved;
   uint32_t          resolve_pos;
   uint32_t          readback_pos;
   uint32_t          next_pos;
} s_pq;

static struct
{
   struct dx12_stream_buffer     upload;
   struct dx12_descriptor_handle descriptor;
   ID3D12Resource               *gpu;
   ID3D12Resource               *readback;
} s_bbox;

static void dx12_queries_failed(const char *what, HRESULT hr)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "%s failed: 0x%08lX", what, (unsigned long)hr);
}

static void dx12_release(ID3D12Resource **resource)
{
   if (*resource)
      (*resource)->lpVtbl->Release(*resource);
   *resource = NULL;
}

/* A buffer of size bytes in a heap of type, in state */
static ID3D12Resource *dx12_buffer(D3D12_HEAP_TYPE type, uint32_t size,
      D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, const char *what)
{
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   ID3D12Device *device     = dx12_device();
   ID3D12Resource *resource = NULL;
   HRESULT hr;
   heap.Type                 = type;
   heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   heap.CreationNodeMask     = 0;
   heap.VisibleNodeMask      = 0;
   desc.Dimension            = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc.Alignment            = 0;
   desc.Width                = size;
   desc.Height               = 1;
   desc.DepthOrArraySize     = 1;
   desc.MipLevels            = 1;
   desc.Format               = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count     = 1;
   desc.SampleDesc.Quality   = 0;
   desc.Layout               = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.Flags                = flags;
   hr = device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc, state,
         NULL, &s_iid_resource, (void**)&resource);
   if (FAILED(hr))
   {
      dx12_queries_failed(what, hr);
      return NULL;
   }
   return resource;
}

static void dx12_buffer_barrier(ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
      D3D12_RESOURCE_STATES after)
{
   D3D12_RESOURCE_BARRIER barrier;
   barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
   barrier.Transition.pResource   = resource;
   barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   barrier.Transition.StateBefore = before;
   barrier.Transition.StateAfter  = after;
   dx12_cmdlist->lpVtbl->ResourceBarrier(dx12_cmdlist, 1, &barrier);
}

bool dx12_perf_query_initialize(struct gfx_perf_query *self)
{
   D3D12_QUERY_HEAP_DESC desc;
   ID3D12Device *device = dx12_device();
   HRESULT hr;
   (void)self;
   memset(&s_pq.queries, 0, sizeof(s_pq.queries));
   s_pq.unresolved   = 0;
   s_pq.resolve_pos  = 0;
   s_pq.readback_pos = 0;
   s_pq.next_pos     = 0;
   desc.Type         = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
   desc.Count        = DX12_QUERIES;
   desc.NodeMask     = 0;
   hr = device->lpVtbl->CreateQueryHeap(device, &desc, &s_iid_query_heap, (void**)&s_pq.heap);
   if (FAILED(hr))
   {
      dx12_queries_failed("Creating the query heap", hr);
      s_pq.heap = NULL;
      return false;
   }
   s_pq.readback = dx12_buffer(D3D12_HEAP_TYPE_READBACK, DX12_QUERIES * sizeof(uint64_t),
         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, "Creating the query buffer");
   return s_pq.readback != NULL;
}

void dx12_perf_query_release(void)
{
   dx12_release(&s_pq.readback);
   if (s_pq.heap)
      s_pq.heap->lpVtbl->Release(s_pq.heap);
   s_pq.heap = NULL;
}

static uint32_t dx12_query_count(const struct gfx_perf_query *self)
{
   return (uint32_t)retro_atomic_load_acquire_int(
         (retro_atomic_int_t*)&self->query_count);
}

/* count queries from resolve_pos into the readback buffer, ready with
 * the command list being recorded */
static void dx12_resolve_queries(uint32_t count)
{
   uint32_t i;
   if (!count)
      return;
   dx12_cmdlist->lpVtbl->ResolveQueryData(dx12_cmdlist, s_pq.heap, D3D12_QUERY_TYPE_OCCLUSION,
         s_pq.resolve_pos, count, s_pq.readback, s_pq.resolve_pos * sizeof(uint64_t));
   for (i = 0; i < count; i++)
   {
      struct dx12_query *q = &s_pq.queries[s_pq.resolve_pos + i];
      q->fence_value = dx12_fence.current;
      q->resolved    = true;
   }
   s_pq.resolve_pos  = (s_pq.resolve_pos + count) % DX12_QUERIES;
   s_pq.unresolved  -= count;
}

/* count results from readback_pos into the groups' sums */
static void dx12_accumulate_queries(struct gfx_perf_query *self, uint32_t count)
{
   D3D12_RANGE read_range;
   D3D12_RANGE write_range;
   uint32_t efb_width, efb_height, samples;
   uint8_t *mapped;
   uint32_t i;
   HRESULT hr;
   read_range.Begin = s_pq.readback_pos * sizeof(uint64_t);
   read_range.End   = (s_pq.readback_pos + count) * sizeof(uint64_t);
   hr = s_pq.readback->lpVtbl->Map(s_pq.readback, 0, &read_range, (void**)&mapped);
   if (FAILED(hr))
   {
      dx12_queries_failed("Mapping the query readback buffer", hr);
      return;
   }
   dx12_efb_size(&efb_width, &efb_height, &samples);
   for (i = 0; i < count; i++)
   {
      const uint32_t index  = (s_pq.readback_pos + i) % DX12_QUERIES;
      struct dx12_query *q = &s_pq.queries[index];
      uint64_t result;
      q->fence_value = 0;
      q->resolved    = false;
      q->has_value   = false;
      memcpy(&result, mapped + index * sizeof(uint64_t), sizeof(result));
      /* counted at the native picture's size */
      result = result * DX12_EFB_WIDTH / efb_width * DX12_EFB_HEIGHT / efb_height;
      if (samples > 1)
         result /= samples;
      retro_atomic_fetch_add_int(&self->results[q->group], (int)(uint32_t)result);
   }
   write_range.Begin = 0;
   write_range.End   = 0;
   s_pq.readback->lpVtbl->Unmap(s_pq.readback, 0, &write_range);
   s_pq.readback_pos = (s_pq.readback_pos + count) % DX12_QUERIES;
   retro_atomic_fetch_sub_int(&self->query_count, (int)count);
}

/* The resolved results the queue has written, waiting for them if
 * blocking */
static void dx12_readback_queries(struct gfx_perf_query *self, bool blocking)
{
   uint64_t completed     = dx12_fence.completed;
   const uint32_t pending = dx12_query_count(self);
   uint32_t count         = 0;
   uint32_t i;
   for (i = 0; i < pending; i++)
   {
      const uint32_t index        = (s_pq.readback_pos + count) % DX12_QUERIES;
      const struct dx12_query *q = &s_pq.queries[index];
      if (!q->resolved)
         break;
      if (q->fence_value > completed)
      {
         if (!blocking)
            break;
         dx12_wait_for_fence(q->fence_value);
         completed = dx12_fence.completed;
      }
      /* wrapped: the ones before the end first */
      if (index < s_pq.readback_pos)
      {
         dx12_accumulate_queries(self, count);
         count = 0;
      }
      count++;
   }
   if (count)
      dx12_accumulate_queries(self, count);
}

static void dx12_partial_flush(struct gfx_perf_query *self, bool resolve, bool blocking)
{
   /* a command list run writes the unresolved ones to the buffer */
   if (resolve && s_pq.unresolved)
      dx12_execute(false);
   dx12_readback_queries(self, blocking);
}

void dx12_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   /* blocks with no free slot, else keeps half of them free */
   const uint32_t count = dx12_query_count(self);
   if (count > DX12_QUERIES / 2)
      dx12_partial_flush(self, s_pq.unresolved > DX12_QUERIES / 2, count == DX12_QUERIES);

   /* the state applied first: a query is not left open over a command
    * list run, which binding may need to make; the caller has bound what
    * the draw needs */
   dx12_apply_state();
   if (group == PQG_ZCOMP_ZCOMPLOC || group == PQG_ZCOMP)
   {
      struct dx12_query *q = &s_pq.queries[s_pq.next_pos];
      q->has_value = true;
      q->group     = group;
      dx12_cmdlist->lpVtbl->BeginQuery(dx12_cmdlist, s_pq.heap, D3D12_QUERY_TYPE_OCCLUSION,
            s_pq.next_pos);
   }
}

void dx12_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   if (group != PQG_ZCOMP_ZCOMPLOC && group != PQG_ZCOMP)
      return;
   dx12_cmdlist->lpVtbl->EndQuery(dx12_cmdlist, s_pq.heap, D3D12_QUERY_TYPE_OCCLUSION,
         s_pq.next_pos);
   s_pq.next_pos = (s_pq.next_pos + 1) % DX12_QUERIES;
   retro_atomic_fetch_add_int(&self->query_count, 1);
   s_pq.unresolved++;
}

void dx12_reset_query(struct gfx_perf_query *self)
{
   uint32_t i;
   retro_atomic_store_release_int(&self->query_count, 0);
   s_pq.unresolved   = 0;
   s_pq.resolve_pos  = 0;
   s_pq.readback_pos = 0;
   s_pq.next_pos     = 0;
   for (i = 0; i < GFX_PERF_QUERY_GROUPS; i++)
      retro_atomic_store_release_int(&self->results[i], 0);
   for (i = 0; i < DX12_QUERIES; i++)
   {
      s_pq.queries[i].fence_value = 0;
      s_pq.queries[i].resolved    = false;
      s_pq.queries[i].has_value   = false;
   }
}

uint32_t dx12_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   uint32_t result = 0;
#define DX12_RESULT(g) ((uint32_t)retro_atomic_load_acquire_int(&self->results[g]))
   if (type == PQ_ZCOMP_INPUT_ZCOMPLOC || type == PQ_ZCOMP_OUTPUT_ZCOMPLOC)
      result = DX12_RESULT(PQG_ZCOMP_ZCOMPLOC);
   else if (type == PQ_ZCOMP_INPUT || type == PQ_ZCOMP_OUTPUT)
      result = DX12_RESULT(PQG_ZCOMP);
   else if (type == PQ_BLEND_INPUT)
      result = DX12_RESULT(PQG_ZCOMP) + DX12_RESULT(PQG_ZCOMP_ZCOMPLOC);
   else if (type == PQ_EFB_COPY_CLOCKS)
      result = DX12_RESULT(PQG_EFB_COPY_CLOCKS);
#undef DX12_RESULT
   return result / 4;
}

void dx12_flush_results(struct gfx_perf_query *self)
{
   while (dx12_query_count(self))
      dx12_partial_flush(self, true, true);
}

bool dx12_is_flushed(const struct gfx_perf_query *self)
{
   return dx12_query_count(self) == 0;
}

/* The resolves for the queries still unresolved, ahead of a command list
 * run (also as the queries' slots wrap) */
void dx12_resolve_pending_queries(void)
{
   if (s_pq.resolve_pos + s_pq.unresolved > DX12_QUERIES)
      dx12_resolve_queries(DX12_QUERIES - s_pq.resolve_pos);
   dx12_resolve_queries(s_pq.unresolved);
}

bool dx12_bounding_box_initialize(struct gfx_bounding_box *self)
{
   D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
   ID3D12Device *device;
   (void)self;
   s_bbox.gpu = dx12_buffer(D3D12_HEAP_TYPE_DEFAULT, DX12_BBOX_SIZE,
         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON,
         "Creating the bounding box GPU buffer");
   if (!s_bbox.gpu
         || !dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_SRV), &s_bbox.descriptor))
      return false;
   uav.Format                      = DXGI_FORMAT_R32_SINT;
   uav.ViewDimension               = D3D12_UAV_DIMENSION_BUFFER;
   uav.Buffer.FirstElement         = 0;
   uav.Buffer.NumElements          = DX12_BBOX_VALUES;
   uav.Buffer.StructureByteStride  = 0;
   uav.Buffer.CounterOffsetInBytes = 0;
   uav.Buffer.Flags                = D3D12_BUFFER_UAV_FLAG_NONE;
   device = dx12_device();
   device->lpVtbl->CreateUnorderedAccessView(device, s_bbox.gpu, NULL, &uav,
         s_bbox.descriptor.cpu_handle);

   s_bbox.readback = dx12_buffer(D3D12_HEAP_TYPE_READBACK, DX12_BBOX_SIZE,
         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
         "Creating the bounding box CPU buffer");
   if (!s_bbox.readback)
      return false;
   dx12_stream_buffer_init(&s_bbox.upload);
   if (!dx12_stream_buffer_allocate(&s_bbox.upload, DX12_BBOX_SIZE * DX12_BBOX_UPDATES, false))
      return false;
   dx12_set_pixel_shader_uav(s_bbox.descriptor.cpu_handle);
   return true;
}

void dx12_bounding_box_release(void)
{
   dx12_stream_buffer_destroy(&s_bbox.upload);
   if (s_bbox.descriptor.cpu_handle.ptr)
      dx12_descriptor_heap_free(dx12_heap(DX12_HEAP_SRV), s_bbox.descriptor.index);
   s_bbox.descriptor.cpu_handle.ptr = 0;
   dx12_release(&s_bbox.readback);
   dx12_release(&s_bbox.gpu);
}

void dx12_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values)
{
   D3D12_RANGE read_range;
   D3D12_RANGE write_range;
   void *mapped;
   HRESULT hr;
   (void)self;
   /* to the readback buffer, and wait for the copy */
   dx12_buffer_barrier(s_bbox.gpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
         D3D12_RESOURCE_STATE_COPY_SOURCE);
   dx12_cmdlist->lpVtbl->CopyBufferRegion(dx12_cmdlist, s_bbox.readback, 0, s_bbox.gpu, 0,
         DX12_BBOX_SIZE);
   dx12_buffer_barrier(s_bbox.gpu, D3D12_RESOURCE_STATE_COPY_SOURCE,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   dx12_execute(true);

   memset(values, 0, sizeof(int32_t) * length);
   read_range.Begin = 0;
   read_range.End   = DX12_BBOX_SIZE;
   hr = s_bbox.readback->lpVtbl->Map(s_bbox.readback, 0, &read_range, &mapped);
   if (FAILED(hr))
   {
      dx12_queries_failed("Mapping the bounding box CPU buffer", hr);
      return;
   }
   memcpy(values, (const uint8_t*)mapped + sizeof(int32_t) * index, sizeof(int32_t) * length);
   write_range.Begin = 0;
   write_range.End   = 0;
   s_bbox.readback->lpVtbl->Unmap(s_bbox.readback, 0, &write_range);
}

void dx12_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   const uint32_t size = length * (uint32_t)sizeof(int32_t);
   uint32_t offset;
   (void)self;
   if (!dx12_stream_buffer_reserve(&s_bbox.upload, size, sizeof(int32_t)))
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Executing command list while waiting for space in bbox stream buffer");
      dx12_execute(false);
      if (!dx12_stream_buffer_reserve(&s_bbox.upload, size, sizeof(int32_t)))
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Failed to allocate bbox stream buffer space");
         return;
      }
   }
   offset = s_bbox.upload.current_offset;
   memcpy(s_bbox.upload.host_pointer + offset, values, size);
   dx12_stream_buffer_commit(&s_bbox.upload, size);
   dx12_buffer_barrier(s_bbox.gpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
         D3D12_RESOURCE_STATE_COPY_DEST);
   dx12_cmdlist->lpVtbl->CopyBufferRegion(dx12_cmdlist, s_bbox.gpu, index * sizeof(int32_t),
         s_bbox.upload.buffer, offset, size);
   dx12_buffer_barrier(s_bbox.gpu, D3D12_RESOURCE_STATE_COPY_DEST,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}
