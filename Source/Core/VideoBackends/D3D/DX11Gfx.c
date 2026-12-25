/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/D3D/DX11Gfx.h"

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "VideoBackends/D3D/DX11Context.h"
#include "VideoBackends/D3D/DX11Objects.h"
#include "VideoBackends/D3D/DX11State.h"
#include "VideoBackends/D3D/DX11Texture.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfigC.h"

#define DEV (g_dx11.device)
#define CTX (g_dx11.context)

/* TexelBufferFormat: how many there are, and one's element in bytes */
#define NUM_TEXEL_FORMATS  4
#define TEXEL_SIZE(format) (1u << (format))

/* 64 was too few in SMS, 128 enough */
#define NUM_QUERIES 512u

/* The bounding box's four values */
#define NUM_BBOX_VALUES 4
#define BBOX_BYTES      (NUM_BBOX_VALUES * (UINT)sizeof(int32_t))

static struct gfx_backend_ops s_ops;

/* The device's */
static struct
{
   struct gfx_links         links;
   struct gfx_framebuffer **framebuffer;  /* VideoCommon's record of the one drawn into */
   void                    *output;
   float                    backbuffer_scale;
   D3D11_VIEWPORT           viewport;
   D3D11_RECT               scissor;
} s_gfx;

/* The vertex manager's. A batch's vertices and indices are decoded straight into the buffers,
 * mapped from the batch's start to its commit. */
static struct
{
   ID3D11Buffer             *vertices;
   ID3D11Buffer             *indices;
   uint32_t                  vertex_cursor;
   uint32_t                  index_cursor;
   bool                      mapped;
   ID3D11Buffer             *vertex_constants;
   ID3D11Buffer             *geometry_constants;
   ID3D11Buffer             *pixel_constants;
   ID3D11Buffer             *texels;
   ID3D11ShaderResourceView *texel_views[NUM_TEXEL_FORMATS];
   uint32_t                  texel_offset;
} s_vm;

struct active_query
{
   ID3D11Query *query;
   uint32_t     group;  /* enum gfx_query_group */
};

/* The queries the context has yet to be asked the results of, from first on */
static struct
{
   struct active_query queries[NUM_QUERIES];
   uint32_t            first;
} s_queries;

static struct
{
   ID3D11Buffer              *buffer;
   ID3D11Buffer              *staging;
   ID3D11UnorderedAccessView *uav;
} s_bbox;

/* ---- the device */

static void dx11_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *base)
{
   const dx11_pipeline_t *pipeline = (const dx11_pipeline_t*)base;
   (void)self;
   if (!pipeline)
      return;
   dx11_state_set_rasterizer(pipeline->rasterizer);
   dx11_state_set_depth(pipeline->depth);
   dx11_state_set_blend(pipeline->blend);
   dx11_state_set_topology(pipeline->topology);
   dx11_state_set_input_layout(pipeline->input_layout);
   dx11_state_set_vertex_shader(pipeline->vertex_shader);
   dx11_state_set_geometry_shader(pipeline->geometry_shader);
   dx11_state_set_pixel_shader(pipeline->pixel_shader);
   dx11_state_set_integer_rtv(pipeline->logic_op);
}

static void dx11_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   (void)self;
   s_gfx.scissor.left   = rect->left;
   s_gfx.scissor.top    = rect->top;
   s_gfx.scissor.right  = MAX(rect->right, rect->left + 1);
   s_gfx.scissor.bottom = MAX(rect->bottom, rect->top + 1);
   CTX->lpVtbl->RSSetScissorRects(CTX, 1, &s_gfx.scissor);
}

static void dx11_set_viewport(struct gfx_device *self, float x, float y, float width,
      float height, float near_depth, float far_depth)
{
   (void)self;
   s_gfx.viewport.TopLeftX = x;
   s_gfx.viewport.TopLeftY = y;
   s_gfx.viewport.Width    = width;
   s_gfx.viewport.Height   = height;
   s_gfx.viewport.MinDepth = near_depth;
   s_gfx.viewport.MaxDepth = far_depth;
   CTX->lpVtbl->RSSetViewports(CTX, 1, &s_gfx.viewport);
}

void dx11_gfx_restore_context(void)
{
   dx11_state_restore();
   CTX->lpVtbl->RSSetViewports(CTX, 1, &s_gfx.viewport);
   CTX->lpVtbl->RSSetScissorRects(CTX, 1, &s_gfx.scissor);
}

static void dx11_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   dx11_state_apply();
   CTX->lpVtbl->Draw(CTX, num_vertices, base_vertex);
}

static void dx11_draw_indexed(struct gfx_device *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex)
{
   (void)self;
   dx11_state_apply();
   CTX->lpVtbl->DrawIndexed(CTX, num_indices, base_index, (INT)base_vertex);
}

static void dx11_dispatch_compute_shader(struct gfx_device *self,
      const struct gfx_shader *shader, uint32_t groupsize_x, uint32_t groupsize_y,
      uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
   (void)self;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groupsize_z;
   dx11_state_set_compute_shader((ID3D11ComputeShader*)((const dx11_shader_t*)shader)->shader);
   dx11_state_sync_compute();
   CTX->lpVtbl->Dispatch(CTX, groups_x, groups_y, groups_z);
}

static void dx11_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   const dx11_framebuffer_t *fb = (const dx11_framebuffer_t*)framebuffer;
   (void)self;
   /* by what is bound too: one made at the address of the one that went is not it */
   if (*s_gfx.framebuffer == framebuffer && g_dx11_state.pending.framebuffer == fb)
      return;
   /* not left bound as a texture and as a render target */
   dx11_framebuffer_unbind(fb);
   dx11_state_set_framebuffer(fb);
   *s_gfx.framebuffer = framebuffer;
}

static void dx11_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   dx11_set_framebuffer(self, framebuffer);
   dx11_state_apply();
   dx11_framebuffer_clear((const dx11_framebuffer_t*)framebuffer, color, depth);
}

static bool dx11_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   struct gfx_framebuffer *fb = gfx_output_acquire(s_gfx.output);
   if (!fb)
      return false;
   dx11_set_and_clear_framebuffer(self, fb, clear_color, 0.0f);
   return true;
}

static void dx11_present_backbuffer(struct gfx_device *self)
{
   (void)self;
   gfx_output_present(s_gfx.output);
}

static bool dx11_present_texture(struct gfx_device *self, const struct gfx_texture *texture,
      uint32_t width, uint32_t height)
{
   (void)self;
   return gfx_output_present_texture(s_gfx.output, texture, width, height);
}

static bool dx11_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   return gfx_output_is_texture_held(s_gfx.output, texture);
}

static void dx11_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *texture)
{
   (void)self;
   dx11_state_set_texture(index, texture ? ((const dx11_texture_t*)texture)->srv : NULL);
}

static void dx11_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   (void)self;
   dx11_state_set_sampler(index, dx11_sampler_state(state));
}

static void dx11_set_compute_image_texture(struct gfx_device *self, uint32_t index,
      struct gfx_texture *texture, bool read, bool write)
{
   (void)self;
   (void)read;
   (void)write;
   dx11_state_set_compute_uav(index, texture ? ((const dx11_texture_t*)texture)->uav : NULL);
}

static void dx11_unbind_texture(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   if (dx11_state_unset_texture(((const dx11_texture_t*)texture)->srv) != 0)
      dx11_state_apply_textures();
}

static void dx11_flush(struct gfx_device *self)
{
   (void)self;
   CTX->lpVtbl->Flush(CTX);
}

static struct gfx_surface_info dx11_get_surface_info(const struct gfx_device *self)
{
   (void)self;
   return gfx_output_surface_info(s_gfx.output, s_gfx.backbuffer_scale);
}

static bool dx11_is_headless(const struct gfx_device *self)
{
   (void)self;
   return !s_gfx.output;
}

static void dx11_device_delete(struct gfx_device *self)
{
   gfx_output_delete(s_gfx.output);
   s_gfx.output = NULL;
   dx11_state_cache_destroy();
   gfx_default_ops.device_delete(self);
}

/* ---- the vertex manager */

static ID3D11Buffer *buffer_create(UINT size, UINT bind_flags, const char *what)
{
   ID3D11Buffer *buffer = NULL;
   D3D11_BUFFER_DESC desc;
   desc.ByteWidth           = size;
   desc.Usage               = D3D11_USAGE_DYNAMIC;
   desc.BindFlags           = bind_flags;
   desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
   desc.MiscFlags           = 0;
   desc.StructureByteStride = 0;
   if (DX11_FAILED(DEV->lpVtbl->CreateBuffer(DEV, &desc, NULL, &buffer), what))
      return NULL;
   return buffer;
}

static ID3D11Buffer *constant_buffer_create(uint32_t size)
{
   /* in sixteens */
   ID3D11Buffer *buffer = buffer_create(common_align_up_u32(size, 16u),
         D3D11_BIND_CONSTANT_BUFFER, "Failed to create shader constant buffer");
   if (buffer)
      dx11_set_debug_name(buffer, "constant buffer");
   return buffer;
}

static void constant_buffer_update(ID3D11Buffer *buffer, const void *data, uint32_t size)
{
   D3D11_MAPPED_SUBRESOURCE map;
   if (FAILED(CTX->lpVtbl->Map(CTX, (ID3D11Resource*)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0,
               &map)))
      return;
   memcpy(map.pData, data, size);
   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)buffer, 0);
}

static void buffers_unmap(void)
{
   if (!s_vm.mapped)
      return;
   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_vm.vertices, 0);
   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_vm.indices, 0);
   s_vm.mapped = false;
}

static bool dx11_vertex_manager_initialize(struct gfx_vertex_manager *self)
{
   /* by TexelBufferFormat */
   static const DXGI_FORMAT texel_formats[NUM_TEXEL_FORMATS] = {
      DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R8G8B8A8_UINT,
      DXGI_FORMAT_R32G32_UINT
   };
   uint32_t i;
   if (!gfx_default_ops.vertex_manager_initialize(self))
      return false;

   s_vm.vertices = buffer_create(GFX_VERTEX_STREAM_SIZE, D3D11_BIND_VERTEX_BUFFER,
         "Failed to create vertex buffer");
   s_vm.indices  = buffer_create(GFX_INDEX_STREAM_SIZE, D3D11_BIND_INDEX_BUFFER,
         "Failed to create index buffer");
   if (!s_vm.vertices || !s_vm.indices)
      return false;
   dx11_set_debug_name(s_vm.vertices, "VertexManager vertex buffer");
   dx11_set_debug_name(s_vm.indices, "VertexManager index buffer");

   s_vm.vertex_constants   = constant_buffer_create(s_gfx.links.vertex.size);
   s_vm.geometry_constants = constant_buffer_create(s_gfx.links.geometry.size);
   s_vm.pixel_constants    = constant_buffer_create(s_gfx.links.pixel.size);
   if (!s_vm.vertex_constants || !s_vm.geometry_constants || !s_vm.pixel_constants)
      return false;

   s_vm.texels = buffer_create(GFX_TEXEL_STREAM_SIZE, D3D11_BIND_SHADER_RESOURCE,
         "Creating texel buffer failed");
   if (!s_vm.texels)
      return false;

   /* a view of it for each format */
   for (i = 0; i < NUM_TEXEL_FORMATS; i++)
   {
      D3D11_SHADER_RESOURCE_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format              = texel_formats[i];
      desc.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
      desc.Buffer.FirstElement = 0;
      desc.Buffer.NumElements  = GFX_TEXEL_STREAM_SIZE / TEXEL_SIZE(i);
      if (DX11_FAILED(DEV->lpVtbl->CreateShaderResourceView(DEV, (ID3D11Resource*)s_vm.texels,
                  &desc, &s_vm.texel_views[i]), "Failed to create SRV for texel buffer"))
         return false;
   }
   return true;
}

static void dx11_vertex_manager_delete(struct gfx_vertex_manager *self)
{
   uint32_t i;
   if (CTX)
      buffers_unmap();
   for (i = 0; i < NUM_TEXEL_FORMATS; i++)
      DX11_RELEASE(s_vm.texel_views[i]);
   DX11_RELEASE(s_vm.texels);
   DX11_RELEASE(s_vm.pixel_constants);
   DX11_RELEASE(s_vm.geometry_constants);
   DX11_RELEASE(s_vm.vertex_constants);
   DX11_RELEASE(s_vm.indices);
   DX11_RELEASE(s_vm.vertices);
   memset(&s_vm, 0, sizeof(s_vm));
   gfx_default_ops.vertex_manager_delete(self);
}

static void dx11_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *uniforms,
      uint32_t uniforms_size)
{
   (void)self;
   /* the one buffer for all three stages */
   gfx_vertex_manager_invalidate_constants();
   constant_buffer_update(s_vm.vertex_constants, uniforms, uniforms_size);
   dx11_state_set_vertex_constants(s_vm.vertex_constants);
   dx11_state_set_geometry_constants(s_vm.vertex_constants);
   dx11_state_set_pixel_constants(s_vm.vertex_constants, NULL);
}

/* The texel buffer mapped with room for size bytes at its offset: from its start again when
 * there is none, else leaving what was written alone */
static bool texels_map(uint32_t size, D3D11_MAPPED_SUBRESOURCE *map)
{
   const bool restart = s_vm.texel_offset + size > GFX_TEXEL_STREAM_SIZE;
   const HRESULT hr   = CTX->lpVtbl->Map(CTX, (ID3D11Resource*)s_vm.texels, 0,
         restart ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, map);
   if (DX11_FAILED(hr, "Failed to map texel buffer"))
      return false;
   if (restart)
      s_vm.texel_offset = 0;
   return true;
}

static bool dx11_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t data_size, uint32_t format, uint32_t *out_offset)
{
   const uint32_t elem_size = TEXEL_SIZE(format);
   D3D11_MAPPED_SUBRESOURCE map;
   (void)self;
   if (data_size > GFX_TEXEL_STREAM_SIZE)
      return false;

   s_vm.texel_offset = common_align_up_u32(s_vm.texel_offset, elem_size);
   if (!texels_map(data_size, &map))
      return false;

   *out_offset = s_vm.texel_offset / elem_size;
   memcpy((uint8_t*)map.pData + s_vm.texel_offset, data, data_size);
   s_vm.texel_offset += data_size;

   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_vm.texels, 0);
   dx11_state_set_texture(0, s_vm.texel_views[format]);
   return true;
}

static bool dx11_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t data_size, uint32_t format, uint32_t *out_offset, const void *palette_data,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   const uint32_t elem_size         = TEXEL_SIZE(format);
   const uint32_t palette_elem_size = TEXEL_SIZE(palette_format);
   const uint32_t reserve_size      = data_size + palette_size + palette_elem_size;
   const uint32_t palette_at        = common_align_up_u32(data_size, palette_elem_size);
   D3D11_MAPPED_SUBRESOURCE map;
   (void)self;
   if (reserve_size > GFX_TEXEL_STREAM_SIZE)
      return false;

   s_vm.texel_offset = common_align_up_u32(s_vm.texel_offset, elem_size);
   if (!texels_map(reserve_size, &map))
      return false;

   memcpy((uint8_t*)map.pData + s_vm.texel_offset, data, data_size);
   memcpy((uint8_t*)map.pData + s_vm.texel_offset + palette_at, palette_data, palette_size);
   *out_offset         = s_vm.texel_offset / elem_size;
   *out_palette_offset = (s_vm.texel_offset + palette_at) / palette_elem_size;
   s_vm.texel_offset  += palette_at + palette_size;

   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_vm.texels, 0);
   dx11_state_set_texture(0, s_vm.texel_views[format]);
   dx11_state_set_texture(1, s_vm.texel_views[palette_format]);
   return true;
}

static void dx11_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   const uint32_t max_vertex_bytes = s_gfx.links.max_vertex_bytes;
   D3D11_MAPPED_SUBRESOURCE vertex_map;
   D3D11_MAPPED_SUBRESOURCE index_map;
   D3D11_MAP vertex_map_type = D3D11_MAP_WRITE_NO_OVERWRITE;
   D3D11_MAP index_map_type  = D3D11_MAP_WRITE_NO_OVERWRITE;
   uint32_t vertex_cursor    = s_vm.vertex_cursor;
   uint32_t index_cursor     = s_vm.index_cursor;
   uint8_t *vertices;

   /* a batch dropped unsent still holds them */
   buffers_unmap();
   dx11_state_unbind_input_buffers();

   if (vertex_stride > 0 && (vertex_cursor % vertex_stride) != 0)
      vertex_cursor += vertex_stride - (vertex_cursor % vertex_stride);
   if (vertex_cursor + max_vertex_bytes > GFX_VERTEX_STREAM_SIZE)
   {
      vertex_cursor   = 0;
      vertex_map_type = D3D11_MAP_WRITE_DISCARD;
   }
   if (index_cursor + s_gfx.links.max_indices * sizeof(uint16_t) > GFX_INDEX_STREAM_SIZE)
   {
      index_cursor   = 0;
      index_map_type = D3D11_MAP_WRITE_DISCARD;
   }

   if (FAILED(CTX->lpVtbl->Map(CTX, (ID3D11Resource*)s_vm.vertices, 0, vertex_map_type, 0,
               &vertex_map)))
   {
      gfx_default_ops.reset_buffer(self, vertex_stride);
      return;
   }
   if (FAILED(CTX->lpVtbl->Map(CTX, (ID3D11Resource*)s_vm.indices, 0, index_map_type, 0,
               &index_map)))
   {
      CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_vm.vertices, 0);
      gfx_default_ops.reset_buffer(self, vertex_stride);
      return;
   }

   s_vm.mapped        = true;
   s_vm.vertex_cursor = vertex_cursor;
   s_vm.index_cursor  = index_cursor;
   vertices           = (uint8_t*)vertex_map.pData + vertex_cursor;
   gfx_vertex_manager_set_buffer(self, vertices, vertices, vertices + max_vertex_bytes,
         (uint16_t*)(void*)((uint8_t*)index_map.pData + index_cursor));
}

static void dx11_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   (void)self;
   *out_base_vertex = vertex_stride > 0 ? s_vm.vertex_cursor / vertex_stride : 0;
   *out_base_index  = s_vm.index_cursor / (uint32_t)sizeof(uint16_t);

   buffers_unmap();
   s_vm.vertex_cursor += num_vertices * vertex_stride;
   s_vm.index_cursor  += num_indices * (uint32_t)sizeof(uint16_t);

   dx11_state_set_vertex_buffer(s_vm.vertices, vertex_stride, 0);
   dx11_state_set_index_buffer(s_vm.indices);
}

static void stage_upload(ID3D11Buffer *buffer, const struct gfx_stage_constants *stage)
{
   if (!*stage->dirty)
      return;
   constant_buffer_update(buffer, stage->data, stage->size);
   *stage->dirty = false;
}

static void dx11_upload_uniforms(struct gfx_vertex_manager *self)
{
   (void)self;
   stage_upload(s_vm.vertex_constants, &s_gfx.links.vertex);
   stage_upload(s_vm.geometry_constants, &s_gfx.links.geometry);
   stage_upload(s_vm.pixel_constants, &s_gfx.links.pixel);

   /* the pixel shader lights with the vertex shader's constants */
   dx11_state_set_pixel_constants(s_vm.pixel_constants,
         g_ActiveConfig.bEnablePixelLighting ? s_vm.vertex_constants : NULL);
   dx11_state_set_vertex_constants(s_vm.vertex_constants);
   dx11_state_set_geometry_constants(s_vm.geometry_constants);
}

/* ---- the queries */

static bool dx11_perf_query_initialize(struct gfx_perf_query *self)
{
   uint32_t i;
   s_queries.first = 0;
   for (i = 0; i < NUM_QUERIES; i++)
   {
      D3D11_QUERY_DESC desc;
      desc.Query     = D3D11_QUERY_OCCLUSION;
      desc.MiscFlags = 0;
      DEV->lpVtbl->CreateQuery(DEV, &desc, &s_queries.queries[i].query);
   }
   gfx_query_reset(self);
   return true;
}

static void dx11_perf_query_delete(struct gfx_perf_query *self)
{
   uint32_t i;
   for (i = 0; i < NUM_QUERIES; i++)
      DX11_RELEASE(s_queries.queries[i].query);
   gfx_default_ops.perf_query_delete(self);
}

/* A query's count of samples, as pixels the native EFB would have counted: its result, and
 * the query is pending no longer */
static void query_take(struct gfx_perf_query *self, uint64_t count)
{
   const struct active_query *entry = &s_queries.queries[s_queries.first];
   uint64_t native_count;
   uint32_t width, height;
   s_gfx.links.efb_size(&width, &height);
   native_count = gfx_query_native_count(count, width, height);
   /* of pixels, not samples */
   if (g_ActiveConfig.iMultisamples > 1)
      native_count /= g_ActiveConfig.iMultisamples;
   gfx_query_add_result(self, entry->group, (uint32_t)native_count);
   s_queries.first = (s_queries.first + 1) % NUM_QUERIES;
   retro_atomic_fetch_sub_int(&self->query_count, 1);
}

/* The oldest pending query's result, waited for */
static void query_flush_one(struct gfx_perf_query *self)
{
   ID3D11Asynchronous *query =
      (ID3D11Asynchronous*)s_queries.queries[s_queries.first].query;
   UINT64 result = 0;
   HRESULT hr    = S_FALSE;
   while (hr != S_OK)
      hr = CTX->lpVtbl->GetData(CTX, query, &result, sizeof(result), 0);
   query_take(self, result);
}

/* The results that are there already */
static void queries_flush_ready(struct gfx_perf_query *self)
{
   while (gfx_query_count(self) != 0)
   {
      ID3D11Asynchronous *query =
         (ID3D11Asynchronous*)s_queries.queries[s_queries.first].query;
      UINT64 result = 0;
      if (CTX->lpVtbl->GetData(CTX, query, &result, sizeof(result),
               D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
         break;
      query_take(self, result);
   }
}

static void dx11_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   uint32_t count = gfx_query_count(self);
   struct active_query *entry;
   if (count > NUM_QUERIES / 2)
   {
      queries_flush_ready(self);
      count = gfx_query_count(self);
   }
   if (count == NUM_QUERIES)
   {
      query_flush_one(self);
      count = gfx_query_count(self);
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Flushed query buffer early!");
   }
   if (!gfx_query_is_drawn(group))
      return;
   entry = &s_queries.queries[(s_queries.first + count) % NUM_QUERIES];
   CTX->lpVtbl->Begin(CTX, (ID3D11Asynchronous*)entry->query);
   entry->group = group;
   retro_atomic_fetch_add_int(&self->query_count, 1);
}

static void dx11_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   const struct active_query *entry;
   if (!gfx_query_is_drawn(group))
      return;
   entry = &s_queries.queries[(s_queries.first + gfx_query_count(self) + NUM_QUERIES - 1)
      % NUM_QUERIES];
   CTX->lpVtbl->End(CTX, (ID3D11Asynchronous*)entry->query);
}

static void dx11_reset_query(struct gfx_perf_query *self)
{
   gfx_query_reset(self);
}

static uint32_t dx11_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   return gfx_query_result(self, type);
}

static void dx11_flush_results(struct gfx_perf_query *self)
{
   while (gfx_query_count(self) != 0)
      query_flush_one(self);
}

static bool dx11_is_flushed(const struct gfx_perf_query *self)
{
   return gfx_query_count(self) == 0;
}

/* ---- the bounding box */

static bool dx11_bounding_box_initialize(struct gfx_bounding_box *self)
{
   static const int32_t initial_values[NUM_BBOX_VALUES] = {0, 0, 0, 0};
   D3D11_BUFFER_DESC desc;
   D3D11_SUBRESOURCE_DATA data;
   D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc;
   HRESULT hr;
   (void)self;

   /* the one the shaders write, */
   desc.ByteWidth           = BBOX_BYTES;
   desc.Usage               = D3D11_USAGE_DEFAULT;
   desc.BindFlags           = D3D11_BIND_UNORDERED_ACCESS;
   desc.CPUAccessFlags      = 0;
   desc.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
   desc.StructureByteStride = sizeof(int32_t);
   data.pSysMem             = initial_values;
   data.SysMemPitch         = BBOX_BYTES;
   data.SysMemSlicePitch    = 0;
   hr = DEV->lpVtbl->CreateBuffer(DEV, &desc, &data, &s_bbox.buffer);
   if (DX11_FAILED(hr, "Failed to create BoundingBox Buffer"))
      return false;
   dx11_set_debug_name(s_bbox.buffer, "BoundingBox Buffer");

   /* and the one it is read back through */
   desc.Usage          = D3D11_USAGE_STAGING;
   desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   desc.BindFlags      = 0;
   desc.MiscFlags      = 0;
   hr = DEV->lpVtbl->CreateBuffer(DEV, &desc, NULL, &s_bbox.staging);
   if (DX11_FAILED(hr, "Failed to create BoundingBox Staging Buffer"))
      return false;
   dx11_set_debug_name(s_bbox.staging, "BoundingBox Staging Buffer");

   /* written by every pixel at once: through an unordered access view */
   memset(&uav_desc, 0, sizeof(uav_desc));
   uav_desc.Format              = DXGI_FORMAT_R32_TYPELESS;
   uav_desc.ViewDimension       = D3D11_UAV_DIMENSION_BUFFER;
   uav_desc.Buffer.FirstElement = 0;
   uav_desc.Buffer.NumElements  = NUM_BBOX_VALUES;
   uav_desc.Buffer.Flags        = D3D11_BUFFER_UAV_FLAG_RAW;
   hr = DEV->lpVtbl->CreateUnorderedAccessView(DEV, (ID3D11Resource*)s_bbox.buffer, &uav_desc,
         &s_bbox.uav);
   if (DX11_FAILED(hr, "Failed to create BoundingBox UAV"))
      return false;
   dx11_set_debug_name(s_bbox.uav, "BoundingBox UAV");
   dx11_state_set_om_uav(s_bbox.uav);
   return true;
}

static void dx11_bounding_box_delete(struct gfx_bounding_box *self)
{
   DX11_RELEASE(s_bbox.uav);
   DX11_RELEASE(s_bbox.staging);
   DX11_RELEASE(s_bbox.buffer);
   gfx_default_ops.bounding_box_delete(self);
}

static void dx11_bounding_box_read(struct gfx_bounding_box *self, uint32_t index,
      uint32_t length, int32_t *values)
{
   D3D11_MAPPED_SUBRESOURCE map;
   (void)self;
   memset(values, 0, sizeof(int32_t) * length);
   CTX->lpVtbl->CopyResource(CTX, (ID3D11Resource*)s_bbox.staging,
         (ID3D11Resource*)s_bbox.buffer);
   if (FAILED(CTX->lpVtbl->Map(CTX, (ID3D11Resource*)s_bbox.staging, 0, D3D11_MAP_READ, 0,
               &map)))
      return;
   memcpy(values, (const uint8_t*)map.pData + sizeof(int32_t) * index,
         sizeof(int32_t) * length);
   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)s_bbox.staging, 0);
}

static void dx11_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   D3D11_BOX box;
   (void)self;
   box.left   = index * (UINT)sizeof(int32_t);
   box.top    = 0;
   box.front  = 0;
   box.right  = (index + length) * (UINT)sizeof(int32_t);
   box.bottom = 1;
   box.back   = 1;
   CTX->lpVtbl->UpdateSubresource(CTX, (ID3D11Resource*)s_bbox.buffer, 0, &box, values, 0, 0);
}

/* ---- */

bool dx11_gfx_install(struct gfx_device *self, void *output, float backbuffer_scale)
{
   memset(&s_gfx, 0, sizeof(s_gfx));
   memset(&s_vm, 0, sizeof(s_vm));
   memset(&s_queries, 0, sizeof(s_queries));
   memset(&s_bbox, 0, sizeof(s_bbox));
   gfx_links_fill(&s_gfx.links);
   s_gfx.framebuffer      = gfx_device_framebuffer(self);
   s_gfx.output           = output;
   s_gfx.backbuffer_scale = backbuffer_scale;

   s_ops = gfx_default_ops;
   s_ops.set_pipeline                = dx11_set_pipeline;
   s_ops.set_texture                 = dx11_set_texture;
   s_ops.set_sampler_state           = dx11_set_sampler_state;
   s_ops.upload_uniforms             = dx11_upload_uniforms;
   s_ops.commit_buffer               = dx11_commit_buffer;
   s_ops.draw_indexed                = dx11_draw_indexed;
   s_ops.draw                        = dx11_draw;
   s_ops.reset_buffer                = dx11_reset_buffer;
   s_ops.enable_query                = dx11_enable_query;
   s_ops.disable_query               = dx11_disable_query;
   s_ops.set_viewport                = dx11_set_viewport;
   s_ops.set_scissor_rect            = dx11_set_scissor_rect;
   s_ops.set_compute_image_texture   = dx11_set_compute_image_texture;
   s_ops.unbind_texture              = dx11_unbind_texture;
   s_ops.set_framebuffer             = dx11_set_framebuffer;
   s_ops.set_and_discard_framebuffer = dx11_set_framebuffer;
   s_ops.set_and_clear_framebuffer   = dx11_set_and_clear_framebuffer;
   s_ops.dispatch_compute_shader     = dx11_dispatch_compute_shader;
   s_ops.upload_utility_uniforms     = dx11_upload_utility_uniforms;
   s_ops.upload_texel_buffer         = dx11_upload_texel_buffer;
   s_ops.upload_texel_buffer_palette = dx11_upload_texel_buffer_palette;
   s_ops.bind_backbuffer             = dx11_bind_backbuffer;
   s_ops.present_backbuffer          = dx11_present_backbuffer;
   s_ops.present_texture             = dx11_present_texture;
   s_ops.is_texture_held             = dx11_is_texture_held;
   /* a flush is all the wait for the GPU there is */
   s_ops.flush                       = dx11_flush;
   s_ops.wait_for_gpu_idle           = dx11_flush;
   s_ops.get_surface_info            = dx11_get_surface_info;
   s_ops.is_headless                 = dx11_is_headless;
   s_ops.device_delete               = dx11_device_delete;
   s_ops.vertex_manager_delete       = dx11_vertex_manager_delete;
   s_ops.vertex_manager_initialize   = dx11_vertex_manager_initialize;
   s_ops.bounding_box_delete         = dx11_bounding_box_delete;
   s_ops.bounding_box_initialize     = dx11_bounding_box_initialize;
   s_ops.bounding_box_read           = dx11_bounding_box_read;
   s_ops.bounding_box_write          = dx11_bounding_box_write;
   s_ops.perf_query_delete           = dx11_perf_query_delete;
   s_ops.perf_query_initialize       = dx11_perf_query_initialize;
   s_ops.reset_query                 = dx11_reset_query;
   s_ops.get_query_result            = dx11_get_query_result;
   s_ops.flush_results               = dx11_flush_results;
   s_ops.is_flushed                  = dx11_is_flushed;
   dx11_texture_fill_ops(&s_ops);
   dx11_objects_fill_ops(&s_ops);
   g_gfx_ops            = &s_ops;
   g_video_backend_kind = VIDEO_BACKEND_D3D11;

   return dx11_state_cache_create();
}
