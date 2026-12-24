/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's textures, framebuffers and staging textures
 * (DX12Textures.h). */

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "VideoBackends/D3D12/DX12Textures.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoCommon/GfxFormat.h"

/* Uploads above this go through a buffer of their own, released after
 * the copy, not the upload stream buffer: four of them would fill it */
#define DX12_STAGING_UPLOAD_THRESHOLD (1024u * 1024u * 4u)

/* IID_ID3D12Resource, without dxguid */
static const GUID s_iid_resource =
   {0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

ID3D12GraphicsCommandList *dx12_cmdlist;
struct dx12_descriptor_allocator *dx12_descriptors;
struct dx12_sampler_allocator *dx12_sampler_groups;
ID3D12DescriptorHeap *dx12_gpu_heaps[2];
struct dx12_sampler_heap *dx12_sampler_cache;

/* A load lent to its writer: one at a time, as they all go through the
 * upload stream buffer */
static struct
{
   uint32_t offset;
   uint32_t size;
   uint32_t stride;
   uint32_t level;
   uint32_t layer;
   uint32_t width;
   uint32_t height;
} s_lent_load;

static uint32_t dx12_align_up(uint32_t value, uint32_t alignment)
{
   return (value + alignment - 1) / alignment * alignment;
}

static void dx12_textures_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s", what);
}

static void dx12_textures_failed(const char *what, HRESULT hr)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "%s failed: 0x%08lX", what, (unsigned long)hr);
}

static D3D12_BOX dx12_box(const struct gfx_rect *rc)
{
   D3D12_BOX box;
   box.left   = (UINT)rc->left;
   box.top    = (UINT)rc->top;
   box.front  = 0;
   box.right  = (UINT)rc->right;
   box.bottom = (UINT)rc->bottom;
   box.back   = 1;
   return box;
}

static void dx12_buffer_desc(D3D12_RESOURCE_DESC *desc, uint32_t size)
{
   desc->Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc->Alignment          = 0;
   desc->Width              = size;
   desc->Height             = 1;
   desc->DepthOrArraySize   = 1;
   desc->MipLevels          = 1;
   desc->Format             = DXGI_FORMAT_UNKNOWN;
   desc->SampleDesc.Count   = 1;
   desc->SampleDesc.Quality = 0;
   desc->Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   desc->Flags              = D3D12_RESOURCE_FLAG_NONE;
}

static void dx12_heap_properties(D3D12_HEAP_PROPERTIES *heap, D3D12_HEAP_TYPE type)
{
   heap->Type                 = type;
   heap->CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap->MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   heap->CreationNodeMask     = 0;
   heap->VisibleNodeMask      = 0;
}

static ID3D12Resource *dx12_make_resource(const D3D12_HEAP_PROPERTIES *heap,
      const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES state,
      const D3D12_CLEAR_VALUE *clear, const char *what)
{
   ID3D12Device *device     = dx12_device();
   ID3D12Resource *resource = NULL;
   HRESULT hr = device->lpVtbl->CreateCommittedResource(device, heap, D3D12_HEAP_FLAG_NONE, desc,
         state, clear, &s_iid_resource, (void**)&resource);
   if (FAILED(hr))
   {
      dx12_textures_failed(what, hr);
      return NULL;
   }
   return resource;
}

static uint32_t dx12_subresource(const struct dx12_texture *tex, uint32_t level, uint32_t layer)
{
   return level + layer * tex->base.config.levels;
}

static void dx12_copy_location_index(D3D12_TEXTURE_COPY_LOCATION *loc, ID3D12Resource *resource,
      uint32_t subresource)
{
   loc->pResource        = resource;
   loc->Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   loc->SubresourceIndex = subresource;
}

static void dx12_copy_location_footprint(D3D12_TEXTURE_COPY_LOCATION *loc,
      ID3D12Resource *resource, uint64_t offset, DXGI_FORMAT format, uint32_t width,
      uint32_t height, uint32_t row_pitch)
{
   loc->pResource                          = resource;
   loc->Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   loc->PlacedFootprint.Offset             = offset;
   loc->PlacedFootprint.Footprint.Format   = format;
   loc->PlacedFootprint.Footprint.Width    = width;
   loc->PlacedFootprint.Footprint.Height   = height;
   loc->PlacedFootprint.Footprint.Depth    = 1;
   loc->PlacedFootprint.Footprint.RowPitch = row_pitch;
}

/* The shader resource view, in the texture's descriptor */
static bool dx12_texture_make_srv(struct dx12_texture *tex)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;
   ID3D12Device *device;
   const struct gfx_texture_config *c = &tex->base.config;
   const bool ms                      = c->samples > 1;
   if (!dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_SRV), &tex->srv))
   {
      dx12_textures_alert("Failed to allocate SRV descriptor");
      return false;
   }

   desc.Format                  = d3d_srv_format(c->format);
   desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   switch (c->type)
   {
      case GFX_TEXTYPE_CUBE_MAP:
         desc.ViewDimension                       = D3D12_SRV_DIMENSION_TEXTURECUBE;
         desc.TextureCube.MostDetailedMip         = 0;
         desc.TextureCube.MipLevels               = c->levels;
         desc.TextureCube.ResourceMinLODClamp     = 0.f;
         break;
      case GFX_TEXTYPE_2D_ARRAY:
      case GFX_TEXTYPE_2D:
         if (ms)
         {
            desc.ViewDimension = c->type == GFX_TEXTYPE_2D ? D3D12_SRV_DIMENSION_TEXTURE2DMS
               : D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = 0;
            desc.Texture2DMSArray.ArraySize       = c->layers;
         }
         else
         {
            desc.ViewDimension = c->type == GFX_TEXTYPE_2D ? D3D12_SRV_DIMENSION_TEXTURE2D
               : D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MostDetailedMip     = 0;
            desc.Texture2DArray.MipLevels           = c->levels;
            desc.Texture2DArray.FirstArraySlice     = 0;
            desc.Texture2DArray.ArraySize           = c->layers;
            desc.Texture2DArray.PlaneSlice          = 0;
            desc.Texture2DArray.ResourceMinLODClamp = 0.f;
         }
         break;
      default:
         dx12_textures_alert("Failed to allocate SRV - unhandled type");
         return false;
   }
   device = dx12_device();
   device->lpVtbl->CreateShaderResourceView(device, tex->resource, &desc, tex->srv.cpu_handle);
   return true;
}

/* The unordered access view a compute image is written through */
static bool dx12_texture_make_uav(struct dx12_texture *tex)
{
   D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
   ID3D12Device *device;
   if (!dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_SRV), &tex->uav))
   {
      dx12_textures_alert("Failed to allocate UAV descriptor");
      return false;
   }
   desc.Format                         = d3d_srv_format(tex->base.config.format);
   desc.ViewDimension                  = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
   desc.Texture2DArray.MipSlice        = 0;
   desc.Texture2DArray.FirstArraySlice = 0;
   desc.Texture2DArray.ArraySize       = tex->base.config.layers;
   desc.Texture2DArray.PlaneSlice      = 0;
   device = dx12_device();
   device->lpVtbl->CreateUnorderedAccessView(device, tex->resource, NULL, &desc,
         tex->uav.cpu_handle);
   return true;
}

struct gfx_texture *dx12_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   D3D12_CLEAR_VALUE clear;
   struct dx12_texture *tex;
   ID3D12Resource *resource;
   const bool target                   = (config->flags & GFX_TEXFLAG_RENDER_TARGET) != 0;
   const bool depth                    = gfx_format_is_depth(config->format);
   D3D12_RESOURCE_STATES state         = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   D3D12_RESOURCE_FLAGS flags          = D3D12_RESOURCE_FLAG_NONE;
   (void)self;

   if (target)
   {
      state  = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
      flags |= depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL
         : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   }
   if (config->flags & GFX_TEXFLAG_COMPUTE_IMAGE)
      flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

   dx12_heap_properties(&heap, D3D12_HEAP_TYPE_DEFAULT);
   desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   desc.Alignment          = 0;
   desc.Width              = config->width;
   desc.Height             = config->height;
   desc.DepthOrArraySize   = (UINT16)config->layers;
   desc.MipLevels          = (UINT16)config->levels;
   desc.Format             = d3d_texture_format(config->format, target);
   desc.SampleDesc.Count   = config->samples;
   desc.SampleDesc.Quality = 0;
   desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
   desc.Flags              = flags;
   if (target)
   {
      clear.Format = depth ? d3d_dsv_format(config->format)
         : d3d_rtv_format(config->format, false);
      clear.Color[0] = 0.f;
      clear.Color[1] = 0.f;
      clear.Color[2] = 0.f;
      clear.Color[3] = 0.f;
   }

   resource = dx12_make_resource(&heap, &desc, state, target ? &clear : NULL,
         "Creating a D3D12 texture resource");
   if (!resource)
      return NULL;
   tex = (struct dx12_texture*)malloc(sizeof(*tex));
   if (!tex)
   {
      resource->lpVtbl->Release(resource);
      return NULL;
   }
   tex->base.config        = *config;
   tex->resource           = resource;
   tex->srv.cpu_handle.ptr = 0;
   tex->srv.gpu_handle.ptr = 0;
   tex->srv.index          = 0;
   tex->uav                = tex->srv;
   tex->state              = state;
   if (name_len)
   {
      wchar_t wide_name[256];
      common_utf8_to_wchar(wide_name, sizeof(wide_name) / sizeof(wide_name[0]), name, name_len);
      resource->lpVtbl->SetName(resource, wide_name);
   }
   if (!dx12_texture_make_srv(tex)
         || ((config->flags & GFX_TEXFLAG_COMPUTE_IMAGE) && !dx12_texture_make_uav(tex)))
   {
      dx12_texture_delete(&tex->base);
      return NULL;
   }
   return &tex->base;
}

void dx12_texture_delete(struct gfx_texture *texture)
{
   struct dx12_texture *tex = (struct dx12_texture*)texture;
   if (!tex)
      return;
   if (tex->uav.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_SRV), tex->uav.index);
   if (tex->srv.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_SRV), tex->srv.index);
   /* the deferral holds a reference of its own */
   dx12_defer_resource(tex->resource);
   tex->resource->lpVtbl->Release(tex->resource);
   free(tex);
}

/* The copy from upload memory; the texture is in COPY_DEST already */
static void dx12_texture_copy_from_upload(struct dx12_texture *tex, ID3D12Resource *buffer,
      uint32_t offset, uint32_t stride, uint32_t level, uint32_t layer, uint32_t width,
      uint32_t height)
{
   D3D12_TEXTURE_COPY_LOCATION dst;
   D3D12_TEXTURE_COPY_LOCATION src;
   D3D12_BOX box;
   const uint32_t block  = gfx_format_block_size(tex->base.config.format);
   const uint32_t width_ = dx12_align_up(width, block);
   const uint32_t height_ = dx12_align_up(height, block);
   dx12_copy_location_index(&dst, tex->resource, dx12_subresource(tex, level, layer));
   dx12_copy_location_footprint(&src, buffer, offset,
         d3d_texture_format(tex->base.config.format, false), width_, height_, stride);
   box.left   = 0;
   box.top    = 0;
   box.front  = 0;
   box.right  = width_;
   box.bottom = height_;
   box.back   = 1;
   dx12_cmdlist->lpVtbl->CopyTextureRegion(dx12_cmdlist, &dst, 0, 0, 0, &src, &box);

   /* after the last level, writes are likely done with: back to reading */
   if (level == tex->base.config.levels - 1)
      dx12_texture_transition(tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

/* Room in the upload stream buffer, running the command list being
 * recorded once if there is none */
static bool dx12_upload_reserve(struct dx12_stream_buffer *upload, uint32_t size)
{
   if (dx12_stream_buffer_reserve(upload, size, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT))
      return true;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Executing command list while waiting for space in texture upload buffer");
   dx12_execute(false);
   return dx12_stream_buffer_reserve(upload, size, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
}

void dx12_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   struct dx12_texture *tex     = (struct dx12_texture*)texture;
   const uint32_t format        = tex->base.config.format;
   const uint32_t block         = gfx_format_block_size(format);
   const uint32_t num_rows      = dx12_align_up(height, block) / block;
   const uint32_t source_stride = gfx_format_stride(format, row_length);
   const uint32_t upload_stride = dx12_align_up(source_stride,
         D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
   const uint32_t upload_size   = upload_stride * num_rows;
   const size_t written         = buffer_size < upload_size ? buffer_size : upload_size;
   ID3D12Resource *staging      = NULL;
   ID3D12Resource *upload_resource;
   uint8_t *upload_ptr;
   uint32_t upload_offset;

   /* both ways copy into COPY_DEST: one transition for all the levels */
   dx12_texture_transition(tex, D3D12_RESOURCE_STATE_COPY_DEST);

   if (upload_size > DX12_STAGING_UPLOAD_THRESHOLD)
   {
      D3D12_HEAP_PROPERTIES heap;
      D3D12_RESOURCE_DESC desc;
      D3D12_RANGE read_range;
      HRESULT hr;
      dx12_heap_properties(&heap, D3D12_HEAP_TYPE_UPLOAD);
      dx12_buffer_desc(&desc, upload_size);
      staging = dx12_make_resource(&heap, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
            "Creating a texture upload buffer");
      if (!staging)
      {
         dx12_textures_alert("Failed to allocate temporary texture upload buffer");
         return;
      }
      read_range.Begin = 0;
      read_range.End   = 0;
      hr = staging->lpVtbl->Map(staging, 0, &read_range, (void**)&upload_ptr);
      if (FAILED(hr))
      {
         dx12_textures_failed("Mapping a temporary texture upload buffer", hr);
         staging->lpVtbl->Release(staging);
         return;
      }
      /* released once the copy has run */
      dx12_defer_resource(staging);
      upload_resource = staging;
      upload_offset   = 0;
   }
   else
   {
      struct dx12_stream_buffer *upload = dx12_upload_buffer();
      if (!dx12_upload_reserve(upload, upload_size))
      {
         dx12_textures_alert("Failed to allocate texture upload buffer");
         return;
      }
      upload_resource = upload->buffer;
      upload_ptr      = upload->host_pointer + upload->current_offset;
      upload_offset   = upload->current_offset;
   }

   /* row by row where the pitches differ */
   if (source_stride != upload_stride)
   {
      const uint32_t copy_size = source_stride < upload_stride ? source_stride : upload_stride;
      const uint8_t *src       = buffer;
      uint8_t *dst             = upload_ptr;
      uint32_t i;
      for (i = 0; i < num_rows; i++)
      {
         memcpy(dst, src, copy_size);
         src += source_stride;
         dst += upload_stride;
      }
   }
   else
      memcpy(upload_ptr, buffer, written);

   if (staging)
   {
      D3D12_RANGE write_range;
      write_range.Begin = 0;
      write_range.End   = written;
      staging->lpVtbl->Unmap(staging, 0, &write_range);
      staging->lpVtbl->Release(staging);
   }
   else
      dx12_stream_buffer_commit(dx12_upload_buffer(), upload_size);

   dx12_texture_copy_from_upload(tex, upload_resource, upload_offset, upload_stride, level, layer,
         width, height);
}

uint8_t *dx12_texture_lend_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   struct dx12_texture *tex          = (struct dx12_texture*)texture;
   struct dx12_stream_buffer *upload = dx12_upload_buffer();
   const uint32_t stride             = gfx_format_stride(tex->base.config.format, row_length);

   /* the writer's rows are where the copy reads them only at the pitch
    * alignment */
   if ((stride % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) != 0 || size > DX12_STAGING_UPLOAD_THRESHOLD)
      return NULL;

   dx12_texture_transition(tex, D3D12_RESOURCE_STATE_COPY_DEST);
   if (!dx12_upload_reserve(upload, (uint32_t)size))
      return NULL;

   s_lent_load.offset = upload->current_offset;
   s_lent_load.size   = (uint32_t)size;
   s_lent_load.stride = stride;
   s_lent_load.level  = level;
   s_lent_load.layer  = layer;
   s_lent_load.width  = width;
   s_lent_load.height = height;
   return upload->host_pointer + upload->current_offset;
}

void dx12_texture_commit_load(struct gfx_texture *texture)
{
   struct dx12_stream_buffer *upload = dx12_upload_buffer();
   dx12_stream_buffer_commit(upload, s_lent_load.size);
   dx12_texture_copy_from_upload((struct dx12_texture*)texture, upload->buffer,
         s_lent_load.offset, s_lent_load.stride, s_lent_load.level, s_lent_load.layer,
         s_lent_load.width, s_lent_load.height);
}

void dx12_texture_copy_rectangle(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   struct dx12_texture *tex = (struct dx12_texture*)texture;
   /* the source's state is put back after: it is the texture's own */
   struct dx12_texture *from              = (struct dx12_texture*)src;
   const D3D12_RESOURCE_STATES old_state  = from->state;
   D3D12_TEXTURE_COPY_LOCATION dst_loc;
   D3D12_TEXTURE_COPY_LOCATION src_loc;
   const D3D12_BOX box = dx12_box(src_rect);
   dx12_copy_location_index(&dst_loc, tex->resource, dx12_subresource(tex, dst_level, dst_layer));
   dx12_copy_location_index(&src_loc, from->resource,
         dx12_subresource(from, src_level, src_layer));
   dx12_texture_transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE);
   dx12_texture_transition(tex, D3D12_RESOURCE_STATE_COPY_DEST);
   /* the whole subresource without a box: a depth texture is copied only whole */
   dx12_cmdlist->lpVtbl->CopyTextureRegion(dx12_cmdlist, &dst_loc, (UINT)dst_rect->left,
         (UINT)dst_rect->top, 0, &src_loc,
         src_rect->left == 0 && src_rect->top == 0 && src_level == 0
               && (uint32_t)src_rect->right == from->base.config.width
               && (uint32_t)src_rect->bottom == from->base.config.height ? NULL : &box);
   /* the destination's comes back with dx12_texture_finished_rendering */
   dx12_texture_transition(from, old_state);
}

void dx12_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   struct dx12_texture *tex              = (struct dx12_texture*)texture;
   struct dx12_texture *from             = (struct dx12_texture*)src;
   const D3D12_RESOURCE_STATES old_state = from->state;
   (void)rect;
   dx12_texture_transition(from, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
   dx12_texture_transition(tex, D3D12_RESOURCE_STATE_RESOLVE_DEST);
   dx12_cmdlist->lpVtbl->ResolveSubresource(dx12_cmdlist, tex->resource,
         dx12_subresource(tex, level, layer), from->resource,
         dx12_subresource(from, level, layer), d3d_texture_format(tex->base.config.format, false));
   dx12_texture_transition(from, old_state);
}

void dx12_texture_finished_rendering(struct gfx_texture *texture)
{
   dx12_texture_transition((struct dx12_texture*)texture,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

/* A render target view of attachment, of format */
static bool dx12_framebuffer_make_rtv(struct dx12_framebuffer *fb,
      const struct gfx_texture *attachment, struct dx12_descriptor_handle *handle,
      DXGI_FORMAT format)
{
   D3D12_RENDER_TARGET_VIEW_DESC desc;
   ID3D12Device *device;
   if (!dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_RTV), handle))
      return false;
   desc.Format = format;
   if (fb->base.samples > 1)
   {
      desc.ViewDimension                    = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
      desc.Texture2DMSArray.FirstArraySlice = 0;
      desc.Texture2DMSArray.ArraySize       = fb->base.layers;
   }
   else
   {
      desc.ViewDimension                  = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray.MipSlice        = 0;
      desc.Texture2DArray.FirstArraySlice = 0;
      desc.Texture2DArray.ArraySize       = fb->base.layers;
      desc.Texture2DArray.PlaneSlice      = 0;
   }
   device = dx12_device();
   device->lpVtbl->CreateRenderTargetView(device,
         ((const struct dx12_texture*)attachment)->resource, &desc, handle->cpu_handle);
   return true;
}

static bool dx12_framebuffer_make_dsv(struct dx12_framebuffer *fb)
{
   D3D12_DEPTH_STENCIL_VIEW_DESC desc;
   ID3D12Device *device;
   if (!dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_DSV), &fb->dsv))
   {
      dx12_textures_alert("Failed to allocate DSV descriptor");
      return false;
   }
   desc.Format = d3d_dsv_format(fb->base.depth_format);
   desc.Flags  = D3D12_DSV_FLAG_NONE;
   if (fb->base.samples > 1)
   {
      desc.ViewDimension                    = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
      desc.Texture2DMSArray.FirstArraySlice = 0;
      desc.Texture2DMSArray.ArraySize       = fb->base.layers;
   }
   else
   {
      desc.ViewDimension                  = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray.MipSlice        = 0;
      desc.Texture2DArray.FirstArraySlice = 0;
      desc.Texture2DArray.ArraySize       = fb->base.layers;
   }
   device = dx12_device();
   device->lpVtbl->CreateDepthStencilView(device,
         ((struct dx12_texture*)fb->base.depth_attachment)->resource, &desc, fb->dsv.cpu_handle);
   return true;
}

struct gfx_framebuffer *dx12_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment)
{
   struct dx12_framebuffer *fb;
   const struct gfx_texture *either = color_attachment ? color_attachment : depth_attachment;
   (void)self;
   if (!gfx_framebuffer_validate(color_attachment, depth_attachment))
      return NULL;
   fb = (struct dx12_framebuffer*)calloc(1, sizeof(*fb));
   if (!fb)
      return NULL;
   fb->base.color_attachment = color_attachment;
   fb->base.depth_attachment = depth_attachment;
   fb->base.color_format     = color_attachment ? color_attachment->config.format
      : GFX_TEXFMT_UNDEFINED;
   fb->base.depth_format     = depth_attachment ? depth_attachment->config.format
      : GFX_TEXFMT_UNDEFINED;
   fb->base.width            = either->config.width;
   fb->base.height           = either->config.height;
   fb->base.layers           = either->config.layers;
   fb->base.samples          = either->config.samples;
   if (color_attachment)
   {
      const DXGI_FORMAT format     = d3d_rtv_format(fb->base.color_format, false);
      const DXGI_FORMAT int_format = d3d_rtv_format(fb->base.color_format, true);
      if (!dx12_framebuffer_make_rtv(fb, color_attachment, &fb->rtv, format))
      {
         dx12_textures_alert("Failed to allocate RTV descriptor");
         dx12_framebuffer_delete(&fb->base);
         return NULL;
      }
      /* the integer view only where its format is another */
      if (int_format != format
            && !dx12_framebuffer_make_rtv(fb, color_attachment, &fb->int_rtv, int_format))
      {
         dx12_framebuffer_delete(&fb->base);
         return NULL;
      }
   }
   if (depth_attachment && !dx12_framebuffer_make_dsv(fb))
   {
      dx12_framebuffer_delete(&fb->base);
      return NULL;
   }
   return &fb->base;
}

struct gfx_framebuffer *dx12_create_framebuffer_mv(struct gfx_device *self,
      struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment,
      struct gfx_texture *mv_attachment)
{
   struct dx12_framebuffer *fb;
   /* beside the colour, as large and as sampled */
   if (!color_attachment || !mv_attachment
         || mv_attachment->config.width != color_attachment->config.width
         || mv_attachment->config.height != color_attachment->config.height
         || mv_attachment->config.layers != color_attachment->config.layers
         || mv_attachment->config.samples != color_attachment->config.samples)
      return NULL;
   fb = (struct dx12_framebuffer*)dx12_create_framebuffer(self, color_attachment,
         depth_attachment);
   if (!fb)
      return NULL;
   if (!dx12_framebuffer_make_rtv(fb, mv_attachment, &fb->mv_rtv,
            d3d_rtv_format(mv_attachment->config.format, false)))
   {
      dx12_textures_alert("Failed to allocate RTV descriptor");
      dx12_framebuffer_delete(&fb->base);
      return NULL;
   }
   fb->base.mv_attachment = mv_attachment;
   return &fb->base;
}

void dx12_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   struct dx12_framebuffer *fb = (struct dx12_framebuffer*)framebuffer;
   if (!fb)
      return;
   if (fb->mv_rtv.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_RTV), fb->mv_rtv.index);
   if (fb->dsv.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_DSV), fb->dsv.index);
   if (fb->int_rtv.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_RTV), fb->int_rtv.index);
   if (fb->rtv.cpu_handle.ptr)
      dx12_defer_descriptor(dx12_heap(DX12_HEAP_RTV), fb->rtv.index);
   free(fb);
}

void dx12_framebuffer_transition(const struct dx12_framebuffer *fb)
{
   if (fb->base.color_attachment)
      dx12_texture_transition((struct dx12_texture*)fb->base.color_attachment,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
   if (fb->base.mv_attachment)
      dx12_texture_transition((struct dx12_texture*)fb->base.mv_attachment,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
}

void dx12_framebuffer_discard(const struct dx12_framebuffer *fb)
{
   D3D12_DISCARD_REGION region;
   region.NumRects         = 0;
   region.pRects           = NULL;
   region.FirstSubresource = 0;
   region.NumSubresources  = 1;
   if (fb->base.color_attachment)
      dx12_cmdlist->lpVtbl->DiscardResource(dx12_cmdlist,
            ((struct dx12_texture*)fb->base.color_attachment)->resource, &region);
   if (fb->base.depth_attachment)
      dx12_cmdlist->lpVtbl->DiscardResource(dx12_cmdlist,
            ((struct dx12_texture*)fb->base.depth_attachment)->resource, &region);
   if (fb->base.mv_attachment)
      dx12_cmdlist->lpVtbl->DiscardResource(dx12_cmdlist,
            ((struct dx12_texture*)fb->base.mv_attachment)->resource, &region);
}

void dx12_framebuffer_clear_color(const struct dx12_framebuffer *fb, const float color[4],
      const D3D12_RECT *rect)
{
   if (fb->rtv.cpu_handle.ptr)
      dx12_cmdlist->lpVtbl->ClearRenderTargetView(dx12_cmdlist, fb->rtv.cpu_handle, color,
            rect ? 1 : 0, rect);
}

void dx12_framebuffer_clear_motion(const struct dx12_framebuffer *fb, const D3D12_RECT *rect)
{
   static const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
   if (fb->mv_rtv.cpu_handle.ptr)
      dx12_cmdlist->lpVtbl->ClearRenderTargetView(dx12_cmdlist, fb->mv_rtv.cpu_handle, none,
            rect ? 1 : 0, rect);
}

void dx12_framebuffer_clear_depth(const struct dx12_framebuffer *fb, float depth,
      const D3D12_RECT *rect)
{
   if (fb->base.depth_attachment)
      dx12_cmdlist->lpVtbl->ClearDepthStencilView(dx12_cmdlist, fb->dsv.cpu_handle,
            D3D12_CLEAR_FLAG_DEPTH, depth, 0, rect ? 1 : 0, rect);
}

struct gfx_staging_texture *dx12_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   struct dx12_staging_texture *staging;
   ID3D12Resource *resource;
   /* readback and mutable share the readback heap */
   const bool upload         = type == GFX_STAGING_UPLOAD;
   const uint32_t texel_size = gfx_format_texel_size(config->format);
   const uint32_t stride     = dx12_align_up(config->width * texel_size,
         D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
   const uint32_t size       = stride * config->height;
   (void)self;

   dx12_heap_properties(&heap, upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK);
   dx12_buffer_desc(&desc, size);
   /* readback stays in COPY_DEST, never read by the GPU; upload in
    * GENERIC_READ, never read by the CPU */
   resource = dx12_make_resource(&heap, &desc,
         upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, NULL,
         "Creating a staging texture resource");
   if (!resource)
      return NULL;
   staging = (struct dx12_staging_texture*)calloc(1, sizeof(*staging));
   if (!staging)
   {
      resource->lpVtbl->Release(resource);
      return NULL;
   }
   staging->base.type           = type;
   staging->base.config         = *config;
   staging->base.texel_size     = texel_size;
   staging->base.map_stride     = stride;
   /* an upload heap may stay mapped while the GPU copies from it */
   staging->base.persistent_map = upload;
   staging->resource            = resource;
   staging->buffer_size         = size;
   return &staging->base;
}

void dx12_staging_delete(struct gfx_staging_texture *staging)
{
   struct dx12_staging_texture *s = (struct dx12_staging_texture*)staging;
   if (!s)
      return;
   dx12_defer_resource(s->resource);
   s->resource->lpVtbl->Release(s->resource);
   free(s);
}

void dx12_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   struct dx12_staging_texture *s        = (struct dx12_staging_texture*)staging;
   struct dx12_texture *from             = (struct dx12_texture*)src;
   const D3D12_RESOURCE_STATES old_state = from->state;
   D3D12_TEXTURE_COPY_LOCATION dst_loc;
   D3D12_TEXTURE_COPY_LOCATION src_loc;
   const D3D12_BOX box = dx12_box(src_rect);
   dx12_texture_transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE);
   /* not copied into while mapped */
   dx12_staging_unmap(staging);
   dx12_copy_location_footprint(&dst_loc, s->resource, 0,
         d3d_texture_format(s->base.config.format, false), s->base.config.width,
         s->base.config.height, (uint32_t)s->base.map_stride);
   dx12_copy_location_index(&src_loc, from->resource,
         dx12_subresource(from, src_level, src_layer));
   dx12_cmdlist->lpVtbl->CopyTextureRegion(dx12_cmdlist, &dst_loc, (UINT)dst_rect->left,
         (UINT)dst_rect->top, 0, &src_loc, &box);
   dx12_texture_transition(from, old_state);
   /* ready once the command list being recorded has run */
   s->base.needs_flush    = true;
   s->base.transfer_fence = dx12_fence.current;
}

void dx12_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   struct dx12_staging_texture *s        = (struct dx12_staging_texture*)staging;
   struct dx12_texture *to               = (struct dx12_texture*)dst;
   const D3D12_RESOURCE_STATES old_state = to->state;
   D3D12_TEXTURE_COPY_LOCATION dst_loc;
   D3D12_TEXTURE_COPY_LOCATION src_loc;
   const D3D12_BOX box = dx12_box(src_rect);
   dx12_texture_transition(to, D3D12_RESOURCE_STATE_COPY_DEST);
   /* an upload heap stays mapped */
   if (s->base.type != GFX_STAGING_UPLOAD)
      dx12_staging_unmap(staging);
   dx12_copy_location_index(&dst_loc, to->resource, dx12_subresource(to, dst_level, dst_layer));
   dx12_copy_location_footprint(&src_loc, s->resource, 0,
         d3d_texture_format(s->base.config.format, false), s->base.config.width,
         s->base.config.height, (uint32_t)s->base.map_stride);
   dx12_cmdlist->lpVtbl->CopyTextureRegion(dx12_cmdlist, &dst_loc, (UINT)dst_rect->left,
         (UINT)dst_rect->top, 0, &src_loc, &box);
   dx12_texture_transition(to, old_state);
   s->base.needs_flush    = true;
   s->base.transfer_fence = dx12_fence.current;
}

bool dx12_staging_map(struct gfx_staging_texture *staging)
{
   struct dx12_staging_texture *s = (struct dx12_staging_texture*)staging;
   D3D12_RANGE read_range;
   HRESULT hr;
   if (s->base.map_pointer)
      return true;
   read_range.Begin = 0;
   read_range.End   = s->base.type == GFX_STAGING_UPLOAD ? 0 : s->buffer_size;
   hr = s->resource->lpVtbl->Map(s->resource, 0, &read_range, (void**)&s->base.map_pointer);
   if (FAILED(hr))
   {
      dx12_textures_failed("Map resource", hr);
      s->base.map_pointer = NULL;
      return false;
   }
   return true;
}

void dx12_staging_unmap(struct gfx_staging_texture *staging)
{
   struct dx12_staging_texture *s = (struct dx12_staging_texture*)staging;
   D3D12_RANGE write_range;
   if (!s->base.map_pointer)
      return;
   write_range.Begin = 0;
   write_range.End   = s->base.type != GFX_STAGING_UPLOAD ? 0 : s->buffer_size;
   s->resource->lpVtbl->Unmap(s->resource, 0, &write_range);
   s->base.map_pointer = NULL;
}

void dx12_staging_flush(struct gfx_staging_texture *staging)
{
   if (!staging->needs_flush)
      return;
   staging->needs_flush = false;
   /* the copy is in the command list being recorded: run it and wait,
    * the slowest way; else only wait for its fence */
   if (staging->transfer_fence == dx12_fence.current)
      dx12_execute(true);
   else
      dx12_wait_for_fence(staging->transfer_fence);
}
