/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's device and vertex manager (DX12Gfx.h). */

#include <string.h>

#include "VideoBackends/D3D12/DX12Gfx.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Heaps.h"
#include "VideoBackends/D3D12/DX12Objects.h"
#include "VideoBackends/D3D12/DX12Queries.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfigC.h"

#define DX12_SAMPLER_COUNT 16
/* The stream buffers' sizes (VertexManagerBase) */
#define DX12_VERTEX_STREAM_SIZE  (48u * 1024u * 1024u)
#define DX12_INDEX_STREAM_SIZE   (8u * 1024u * 1024u)
#define DX12_UNIFORM_STREAM_SIZE (64u * 1024u * 1024u)
#define DX12_TEXEL_STREAM_SIZE   (16u * 1024u * 1024u)
/* TexelBufferFormat: R8, R16, RGBA8, R32G32 */
#define DX12_TEXEL_FORMATS 4
#define DX12_TEXEL_SIZE(format) (1u << (format))

/* What is to be bound again before the next draw */
enum
{
   DIRTY_FRAMEBUFFER            = 1 << 0,
   DIRTY_PIPELINE               = 1 << 1,
   DIRTY_TEXTURES               = 1 << 2,
   DIRTY_SAMPLERS               = 1 << 3,
   DIRTY_VIEWPORT               = 1 << 4,
   DIRTY_SCISSOR_RECT           = 1 << 5,
   DIRTY_COMPUTE_IMAGE_TEXTURE  = 1 << 6,
   DIRTY_PS_UAV                 = 1 << 7,
   DIRTY_PS_CBV                 = 1 << 8,
   DIRTY_VS_CBV                 = 1 << 9,
   DIRTY_CUS_CBV                = 1 << 10,
   DIRTY_GS_CBV                 = 1 << 11,
   DIRTY_SRV_DESCRIPTOR         = 1 << 12,
   DIRTY_SAMPLER_DESCRIPTOR     = 1 << 13,
   DIRTY_UAV_DESCRIPTOR         = 1 << 14,
   DIRTY_VERTEX_BUFFER          = 1 << 15,
   DIRTY_INDEX_BUFFER           = 1 << 16,
   DIRTY_PRIMITIVE_TOPOLOGY     = 1 << 17,
   DIRTY_ROOT_SIGNATURE         = 1 << 18,
   DIRTY_COMPUTE_ROOT_SIGNATURE = 1 << 19,
   DIRTY_DESCRIPTOR_HEAPS       = 1 << 20,
   DIRTY_VS_SRV                 = 1 << 21,
   DIRTY_VS_SRV_DESCRIPTOR      = 1 << 22,
   DIRTY_MV_CBV                 = 1 << 23,
   DIRTY_ALL                    = (1 << 24) - 1
};

static struct
{
   struct gfx_links            links;
   struct gfx_framebuffer    **framebuffer;  /* VideoCommon's slots */
   const struct gfx_pipeline **pipeline;
   void                       *output;
   ID3D12RootSignature        *root_signature;
   struct dx12_texture        *compute_image_texture;
   D3D12_GPU_VIRTUAL_ADDRESS   constant_buffers[4];
   /* the draw's motion vector block */
   D3D12_GPU_VIRTUAL_ADDRESS   mv_constant_buffer;
   D3D12_CPU_DESCRIPTOR_HANDLE textures[DX12_SAMPLER_COUNT];
   D3D12_CPU_DESCRIPTOR_HANDLE vs_srv;
   D3D12_CPU_DESCRIPTOR_HANDLE ps_uav;
   D3D12_GPU_DESCRIPTOR_HANDLE vertex_srv_descriptor_base;
   D3D12_GPU_DESCRIPTOR_HANDLE srv_descriptor_base;
   D3D12_GPU_DESCRIPTOR_HANDLE sampler_descriptor_base;
   D3D12_GPU_DESCRIPTOR_HANDLE uav_descriptor_base;
   D3D12_GPU_DESCRIPTOR_HANDLE compute_uav_descriptor_base;
   D3D12_VERTEX_BUFFER_VIEW    vertex_buffer;
   D3D12_INDEX_BUFFER_VIEW     index_buffer;
   D3D12_VIEWPORT              viewport;
   D3D12_RECT                  scissor;
   struct dx12_sampler_set     samplers;
   D3D12_PRIMITIVE_TOPOLOGY    primitive_topology;
   float                       backbuffer_scale;
   uint32_t                    dirty;
   bool                        using_integer_rtv;
   bool                        using_mv_target;
} s_gfx;

static struct
{
   struct dx12_stream_buffer     vertices;
   struct dx12_stream_buffer     indices;
   struct dx12_stream_buffer     uniforms;
   struct dx12_stream_buffer     texels;
   struct dx12_descriptor_handle texel_views[DX12_TEXEL_FORMATS];
   struct dx12_descriptor_handle vertex_srv;
} s_vm;

static void dx12_gfx_warn(const char *what)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__, "%s", what);
}

static void dx12_gfx_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s", what);
}

/* Whether the pipeline reads its vertices through the vertex SRV */
static bool dx12_uses_dynamic_vertex_loader(const struct gfx_pipeline *pipeline)
{
   const uint32_t usage = pipeline->config.usage;
   return (g_backend_info.bSupportsDynamicVertexLoader && usage == GFX_PIPELINE_GX_UBER)
      || (usage != GFX_PIPELINE_UTILITY && video_config_vs_line_point_expand(&g_ActiveConfig));
}

void dx12_execute(bool wait)
{
   dx12_resolve_pending_queries();
   dx12_context_execute(wait);
   s_gfx.dirty = DIRTY_ALL;
}

static void dx12_set_root_signatures(void)
{
   const uint32_t dirty = s_gfx.dirty;
   if (dirty & DIRTY_ROOT_SIGNATURE)
      dx12_cmdlist->lpVtbl->SetGraphicsRootSignature(dx12_cmdlist, s_gfx.root_signature);
   if (dirty & DIRTY_COMPUTE_ROOT_SIGNATURE)
      dx12_cmdlist->lpVtbl->SetComputeRootSignature(dx12_cmdlist,
            dx12_root_signature(DX12_ROOT_COMPUTE));
   s_gfx.dirty &= ~(DIRTY_ROOT_SIGNATURE | DIRTY_COMPUTE_ROOT_SIGNATURE);
}

static void dx12_set_descriptor_heaps(void)
{
   if (!(s_gfx.dirty & DIRTY_DESCRIPTOR_HEAPS))
      return;
   dx12_cmdlist->lpVtbl->SetDescriptorHeaps(dx12_cmdlist, 2, dx12_gpu_heaps);
   s_gfx.dirty &= ~DIRTY_DESCRIPTOR_HEAPS;
}

static bool dx12_update_srv_table(void)
{
   static const UINT src_sizes[DX12_SAMPLER_COUNT] = {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
   };
   static const UINT dst_size = DX12_SAMPLER_COUNT;
   struct dx12_descriptor_handle dst;
   ID3D12Device *device;
   if (!dx12_descriptor_allocator_allocate(dx12_descriptors, DX12_SAMPLER_COUNT, &dst))
      return false;
   device = dx12_device();
   device->lpVtbl->CopyDescriptors(device, 1, &dst.cpu_handle, &dst_size, DX12_SAMPLER_COUNT,
         s_gfx.textures, src_sizes, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   s_gfx.srv_descriptor_base = dst.gpu_handle;
   s_gfx.dirty = (s_gfx.dirty & ~DIRTY_TEXTURES) | DIRTY_SRV_DESCRIPTOR;
   return true;
}

static bool dx12_update_sampler_table(void)
{
   if (!dx12_sampler_allocator_group(dx12_sampler_groups, dx12_sampler_cache, &s_gfx.samplers,
            &s_gfx.sampler_descriptor_base))
   {
      dx12_reset_sampler_allocators();
      return false;
   }
   s_gfx.dirty = (s_gfx.dirty & ~DIRTY_SAMPLERS) | DIRTY_SAMPLER_DESCRIPTOR;
   return true;
}

/* A descriptor in the command list's heap holding a copy of src */
static bool dx12_copy_one_descriptor(D3D12_CPU_DESCRIPTOR_HANDLE src,
      D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
{
   struct dx12_descriptor_handle handle;
   ID3D12Device *device;
   if (!dx12_descriptor_allocator_allocate(dx12_descriptors, 1, &handle))
      return false;
   device = dx12_device();
   device->lpVtbl->CopyDescriptorsSimple(device, 1, handle.cpu_handle, src,
         D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   *gpu = handle.gpu_handle;
   return true;
}

static bool dx12_update_uav_table(void)
{
   /* the UAV is read only with the bounding box on */
   if (!g_ActiveConfig.bBBoxEnable)
      return true;
   if (!dx12_copy_one_descriptor(s_gfx.ps_uav, &s_gfx.uav_descriptor_base))
      return false;
   s_gfx.dirty = (s_gfx.dirty & ~DIRTY_PS_UAV) | DIRTY_UAV_DESCRIPTOR;
   return true;
}

static bool dx12_update_vs_srv_table(void)
{
   /* a dispatch may come before any pipeline: the SRV waits for the draw
    * that binds one */
   const struct gfx_pipeline *pipeline = *s_gfx.pipeline;
   if (!pipeline || !dx12_uses_dynamic_vertex_loader(pipeline))
      return true;
   if (!dx12_copy_one_descriptor(s_gfx.vs_srv, &s_gfx.vertex_srv_descriptor_base))
      return false;
   s_gfx.dirty = (s_gfx.dirty & ~DIRTY_VS_SRV) | DIRTY_VS_SRV_DESCRIPTOR;
   return true;
}

static bool dx12_update_compute_uav_table(void)
{
   struct dx12_descriptor_handle handle;
   ID3D12Device *device;
   if (!dx12_descriptor_allocator_allocate(dx12_descriptors, 1, &handle))
      return false;
   device = dx12_device();
   if (s_gfx.compute_image_texture)
      device->lpVtbl->CopyDescriptorsSimple(device, 1, handle.cpu_handle,
            s_gfx.compute_image_texture->uav.cpu_handle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   else
   {
      D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav;
      memset(&null_uav, 0, sizeof(null_uav));
      device->lpVtbl->CreateUnorderedAccessView(device, NULL, NULL, &null_uav, handle.cpu_handle);
   }
   s_gfx.dirty                      &= ~DIRTY_COMPUTE_IMAGE_TEXTURE;
   s_gfx.compute_uav_descriptor_base = handle.gpu_handle;
   return true;
}

static void dx12_update_descriptor_tables(void)
{
   /* samplers run the whole command list: any of them may be in use */
   const bool textures_failed = (s_gfx.dirty & DIRTY_TEXTURES) && !dx12_update_srv_table();
   const bool samplers_failed = (s_gfx.dirty & DIRTY_SAMPLERS) && !dx12_update_sampler_table();
   const bool uav_failed      = (s_gfx.dirty & DIRTY_PS_UAV) && !dx12_update_uav_table();
   const bool vs_srv_failed   = (s_gfx.dirty & DIRTY_VS_SRV) && !dx12_update_vs_srv_table();
   if (!textures_failed && !samplers_failed && !uav_failed && !vs_srv_failed)
      return;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Executing command list while waiting for temporary %s",
         textures_failed ? "descriptors" : "samplers");
   dx12_execute(false);
   dx12_set_root_signatures();
   dx12_set_descriptor_heaps();
   dx12_update_srv_table();
   dx12_update_sampler_table();
   dx12_update_uav_table();
   dx12_update_vs_srv_table();
}

static void dx12_bind_framebuffer(struct dx12_framebuffer *fb)
{
   D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2];
   UINT num_rtvs = 0;
   dx12_framebuffer_transition(fb);
   if (fb->base.depth_attachment)
      dx12_texture_transition((struct dx12_texture*)fb->base.depth_attachment,
            D3D12_RESOURCE_STATE_DEPTH_WRITE);
   /* the motion vectors second, where the pipeline writes them */
   if (fb->base.color_attachment)
   {
      rtvs[num_rtvs++] = *dx12_framebuffer_rtvs(fb, s_gfx.using_integer_rtv);
      if (s_gfx.using_mv_target && fb->mv_rtv.cpu_handle.ptr)
         rtvs[num_rtvs++] = fb->mv_rtv.cpu_handle;
   }
   dx12_cmdlist->lpVtbl->OMSetRenderTargets(dx12_cmdlist, num_rtvs, num_rtvs ? rtvs : NULL,
         FALSE, fb->base.depth_attachment ? &fb->dsv.cpu_handle : NULL);
   *s_gfx.framebuffer = &fb->base;
   s_gfx.dirty       &= ~DIRTY_FRAMEBUFFER;
}

bool dx12_apply_state(void)
{
   const struct dx12_pipeline *pipeline = (const struct dx12_pipeline*)*s_gfx.pipeline;
   ID3D12GraphicsCommandList *cl;
   uint32_t dirty;
   if (!*s_gfx.framebuffer || !pipeline)
      return false;

   /* the tables may run the command list, with no descriptors left */
   dx12_set_root_signatures();
   dx12_set_descriptor_heaps();
   dx12_update_descriptor_tables();

   /* the bits cleared before the state is set: some (constant buffers)
    * are not set with a utility pipeline bound */
   dirty        = s_gfx.dirty;
   s_gfx.dirty &= ~(DIRTY_FRAMEBUFFER | DIRTY_PIPELINE | DIRTY_VIEWPORT | DIRTY_SCISSOR_RECT
         | DIRTY_PS_UAV | DIRTY_PS_CBV | DIRTY_VS_CBV | DIRTY_GS_CBV | DIRTY_SRV_DESCRIPTOR
         | DIRTY_SAMPLER_DESCRIPTOR | DIRTY_UAV_DESCRIPTOR | DIRTY_VERTEX_BUFFER
         | DIRTY_INDEX_BUFFER | DIRTY_PRIMITIVE_TOPOLOGY | DIRTY_VS_SRV_DESCRIPTOR);
   /* kept for a pipeline that reads it, where none has been */
   if (pipeline->base.config.usage != GFX_PIPELINE_UTILITY && s_gfx.mv_constant_buffer)
      s_gfx.dirty &= ~DIRTY_MV_CBV;
   if (!common_is_uwp())
      s_gfx.dirty &= ~DIRTY_CUS_CBV;

   cl = dx12_cmdlist;
   if (dirty & DIRTY_PIPELINE)
      cl->lpVtbl->SetPipelineState(cl, pipeline->pipeline);
   if (dirty & DIRTY_FRAMEBUFFER)
      dx12_bind_framebuffer((struct dx12_framebuffer*)*s_gfx.framebuffer);
   if (dirty & DIRTY_VIEWPORT)
      cl->lpVtbl->RSSetViewports(cl, 1, &s_gfx.viewport);
   if (dirty & DIRTY_SCISSOR_RECT)
      cl->lpVtbl->RSSetScissorRects(cl, 1, &s_gfx.scissor);
   if (dirty & DIRTY_VERTEX_BUFFER)
      cl->lpVtbl->IASetVertexBuffers(cl, 0, 1, &s_gfx.vertex_buffer);
   if (dirty & DIRTY_INDEX_BUFFER)
      cl->lpVtbl->IASetIndexBuffer(cl, &s_gfx.index_buffer);
   if (dirty & DIRTY_PRIMITIVE_TOPOLOGY)
      cl->lpVtbl->IASetPrimitiveTopology(cl, s_gfx.primitive_topology);
   if (dirty & DIRTY_SRV_DESCRIPTOR)
      cl->lpVtbl->SetGraphicsRootDescriptorTable(cl, ROOT_PARAMETER_PS_SRV,
            s_gfx.srv_descriptor_base);
   if (dirty & DIRTY_SAMPLER_DESCRIPTOR)
      cl->lpVtbl->SetGraphicsRootDescriptorTable(cl, ROOT_PARAMETER_PS_SAMPLERS,
            s_gfx.sampler_descriptor_base);

   if (pipeline->base.config.usage != GFX_PIPELINE_UTILITY)
   {
      if (dirty & DIRTY_VS_CBV)
      {
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_VS_CBV,
               s_gfx.constant_buffers[1]);
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_VS_CBV2,
               s_gfx.constant_buffers[1]);
         if (g_ActiveConfig.bEnablePixelLighting)
            cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, g_ActiveConfig.bBBoxEnable
                  ? ROOT_PARAMETER_PS_CBV2 : ROOT_PARAMETER_PS_UAV_OR_CBV2,
                  s_gfx.constant_buffers[1]);
      }
      if (dirty & DIRTY_CUS_CBV)
      {
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_VS_CUS_CBV,
               s_gfx.constant_buffers[2]);
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_PS_CUS_CBV,
               s_gfx.constant_buffers[2]);
      }
      if ((dirty & DIRTY_VS_SRV_DESCRIPTOR) && dx12_uses_dynamic_vertex_loader(&pipeline->base))
         cl->lpVtbl->SetGraphicsRootDescriptorTable(cl, ROOT_PARAMETER_VS_SRV,
               s_gfx.vertex_srv_descriptor_base);
      if (dirty & DIRTY_GS_CBV)
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_GS_CBV,
               s_gfx.constant_buffers[3]);
      if ((dirty & DIRTY_UAV_DESCRIPTOR) && g_ActiveConfig.bBBoxEnable)
         cl->lpVtbl->SetGraphicsRootDescriptorTable(cl, ROOT_PARAMETER_PS_UAV_OR_CBV2,
               s_gfx.uav_descriptor_base);
      if ((dirty & DIRTY_MV_CBV) && s_gfx.mv_constant_buffer)
         cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_VS_MV_CBV,
               s_gfx.mv_constant_buffer);
   }

   if (dirty & DIRTY_PS_CBV)
      cl->lpVtbl->SetGraphicsRootConstantBufferView(cl, ROOT_PARAMETER_PS_CBV,
            s_gfx.constant_buffers[0]);
   return true;
}

static void dx12_set_constant_buffer(uint32_t index, D3D12_GPU_VIRTUAL_ADDRESS address)
{
   if (s_gfx.constant_buffers[index] == address)
      return;
   s_gfx.constant_buffers[index] = address;
   s_gfx.dirty                  |= DIRTY_PS_CBV << index;
}

static void dx12_set_texture_descriptor(uint32_t index, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
   if (s_gfx.textures[index].ptr == handle.ptr)
      return;
   s_gfx.textures[index].ptr = handle.ptr;
   s_gfx.dirty              |= DIRTY_TEXTURES;
}

void dx12_set_pixel_shader_uav(D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
   if (s_gfx.ps_uav.ptr == handle.ptr)
      return;
   s_gfx.ps_uav = handle;
   s_gfx.dirty |= DIRTY_PS_UAV;
}

/* ---- the device's entries */

static void dx12_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *pipeline)
{
   const struct dx12_pipeline *p = (const struct dx12_pipeline*)pipeline;
   (void)self;
   if (*s_gfx.pipeline == pipeline)
      return;
   *s_gfx.pipeline = pipeline;
   s_gfx.dirty    |= DIRTY_PIPELINE;
   if (!p)
      return;
   if (p->root_signature != s_gfx.root_signature)
   {
      s_gfx.root_signature = p->root_signature;
      s_gfx.dirty         |= DIRTY_ROOT_SIGNATURE | DIRTY_PS_CBV | DIRTY_VS_CBV | DIRTY_GS_CBV
         | DIRTY_SRV_DESCRIPTOR | DIRTY_SAMPLER_DESCRIPTOR | DIRTY_UAV_DESCRIPTOR
         | DIRTY_VS_SRV_DESCRIPTOR | DIRTY_MV_CBV;
      if (!common_is_uwp())
         s_gfx.dirty |= DIRTY_CUS_CBV;
   }
   if (p->use_integer_rtv != s_gfx.using_integer_rtv)
   {
      s_gfx.using_integer_rtv = p->use_integer_rtv;
      s_gfx.dirty            |= DIRTY_FRAMEBUFFER;
   }
   if (p->use_mv_target != s_gfx.using_mv_target)
   {
      s_gfx.using_mv_target = p->use_mv_target;
      s_gfx.dirty          |= DIRTY_FRAMEBUFFER;
   }
   if (p->primitive_topology != s_gfx.primitive_topology)
   {
      s_gfx.primitive_topology = p->primitive_topology;
      s_gfx.dirty             |= DIRTY_PRIMITIVE_TOPOLOGY;
   }
}

static void dx12_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *texture)
{
   struct dx12_texture *tex = (struct dx12_texture*)texture;
   (void)self;
   if (s_gfx.textures[index].ptr == tex->srv.cpu_handle.ptr)
      return;
   s_gfx.textures[index].ptr = tex->srv.cpu_handle.ptr;
   dx12_texture_transition(tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   s_gfx.dirty |= DIRTY_TEXTURES;
}

static void dx12_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   struct gfx_sampler_state *slot = &s_gfx.samplers.states[index];
   (void)self;
   if (slot->tm0 == state->tm0 && slot->tm1 == state->tm1)
      return;
   *slot        = *state;
   s_gfx.dirty |= DIRTY_SAMPLERS;
}

static void dx12_set_compute_image_texture(struct gfx_device *self, uint32_t index,
      struct gfx_texture *texture, bool read, bool write)
{
   struct dx12_texture *tex = (struct dx12_texture*)texture;
   (void)self;
   (void)index;
   (void)read;
   (void)write;
   if (s_gfx.compute_image_texture == tex)
      return;
   s_gfx.compute_image_texture = tex;
   if (tex)
      dx12_texture_transition(tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   s_gfx.dirty |= DIRTY_COMPUTE_IMAGE_TEXTURE;
}

static void dx12_unbind_texture(struct gfx_device *self, const struct gfx_texture *texture)
{
   const SIZE_T srv = ((const struct dx12_texture*)texture)->srv.cpu_handle.ptr;
   unsigned i;
   (void)self;
   for (i = 0; i < DX12_SAMPLER_COUNT; i++)
   {
      if (s_gfx.textures[i].ptr == srv)
      {
         s_gfx.textures[i] = dx12_null_srv();
         s_gfx.dirty      |= DIRTY_TEXTURES;
      }
   }
   if (s_gfx.compute_image_texture == (const struct dx12_texture*)texture)
   {
      s_gfx.compute_image_texture = NULL;
      s_gfx.dirty                |= DIRTY_COMPUTE_IMAGE_TEXTURE;
   }
}

static void dx12_set_viewport(struct gfx_device *self, float x, float y, float width,
      float height, float near_depth, float far_depth)
{
   D3D12_VIEWPORT *vp = &s_gfx.viewport;
   (void)self;
   if (vp->TopLeftX == x && vp->TopLeftY == y && vp->Width == width && vp->Height == height
         && vp->MinDepth == near_depth && vp->MaxDepth == far_depth)
      return;
   vp->TopLeftX = x;
   vp->TopLeftY = y;
   vp->Width    = width;
   vp->Height   = height;
   vp->MinDepth = near_depth;
   vp->MaxDepth = far_depth;
   s_gfx.dirty |= DIRTY_VIEWPORT;
}

static void dx12_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rc)
{
   D3D12_RECT *sc = &s_gfx.scissor;
   (void)self;
   if (sc->left == rc->left && sc->right == rc->right && sc->top == rc->top
         && sc->bottom == rc->bottom)
      return;
   sc->left     = rc->left;
   sc->right    = rc->right;
   sc->top      = rc->top;
   sc->bottom   = rc->bottom;
   s_gfx.dirty |= DIRTY_SCISSOR_RECT;
}

static void dx12_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   (void)self;
   if (*s_gfx.framebuffer == framebuffer)
      return;
   *s_gfx.framebuffer = framebuffer;
   s_gfx.dirty       |= DIRTY_FRAMEBUFFER;
}

static void dx12_set_and_discard_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer)
{
   struct dx12_framebuffer *fb = (struct dx12_framebuffer*)framebuffer;
   dx12_set_framebuffer(self, framebuffer);
   dx12_framebuffer_transition(fb);
   if (fb->base.depth_attachment)
      dx12_texture_transition((struct dx12_texture*)fb->base.depth_attachment,
            D3D12_RESOURCE_STATE_DEPTH_WRITE);
   dx12_framebuffer_discard(fb);
}

static void dx12_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   struct dx12_framebuffer *fb = (struct dx12_framebuffer*)framebuffer;
   (void)self;
   dx12_bind_framebuffer(fb);
   dx12_framebuffer_clear_color(fb, color, NULL);
   dx12_framebuffer_clear_depth(fb, depth, NULL);
   dx12_framebuffer_clear_motion(fb, NULL);
}

static void dx12_clear_region(struct gfx_device *self, const struct gfx_rect *rc,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   /* without the shader where colour and alpha are both cleared */
   const bool fast_color = color_enable && alpha_enable;
   if (fast_color || z_enable)
   {
      const struct dx12_framebuffer *fb = (const struct dx12_framebuffer*)*s_gfx.framebuffer;
      D3D12_RECT rect;
      rect.left   = rc->left;
      rect.top    = rc->top;
      rect.right  = rc->right;
      rect.bottom = rc->bottom;
      /* no motion where nothing is drawn over what is cleared */
      if (fb->base.mv_attachment)
      {
         dx12_texture_transition((struct dx12_texture*)fb->base.mv_attachment,
               D3D12_RESOURCE_STATE_RENDER_TARGET);
         dx12_framebuffer_clear_motion(fb, &rect);
      }
      if (fast_color)
      {
         float clear_color[4];
         clear_color[0] = (float)((color >> 16) & 0xFF) / 255.0f;
         clear_color[1] = (float)((color >> 8) & 0xFF) / 255.0f;
         clear_color[2] = (float)(color & 0xFF) / 255.0f;
         clear_color[3] = (float)((color >> 24) & 0xFF) / 255.0f;
         dx12_framebuffer_transition(fb);
         dx12_framebuffer_clear_color(fb, clear_color, &rect);
         color_enable = false;
         alpha_enable = false;
      }
      if (z_enable)
      {
         dx12_texture_transition((struct dx12_texture*)fb->base.depth_attachment,
               D3D12_RESOURCE_STATE_DEPTH_WRITE);
         /* depth ranges are not reversed */
         dx12_framebuffer_clear_depth(fb, 1.0f - (float)(z & 0xFFFFFF) / 16777216.0f, &rect);
         z_enable = false;
      }
   }
   /* the rest by the clear triangle */
   if (color_enable || alpha_enable || z_enable)
      gfx_default_ops.clear_region(self, rc, color_enable, alpha_enable, z_enable, color, z);
}

static void dx12_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   if (!dx12_apply_state())
      return;
   dx12_cmdlist->lpVtbl->DrawInstanced(dx12_cmdlist, num_vertices, 1, base_vertex, 0);
}

static void dx12_draw_indexed(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
      uint32_t base_vertex)
{
   (void)self;
   if (!dx12_apply_state())
      return;
   /* SV_VertexID leaves the base vertex out */
   if (dx12_uses_dynamic_vertex_loader(*s_gfx.pipeline))
      dx12_cmdlist->lpVtbl->SetGraphicsRoot32BitConstant(dx12_cmdlist,
            ROOT_PARAMETER_BASE_VERTEX_CONSTANT, base_vertex, 0);
   dx12_cmdlist->lpVtbl->DrawIndexedInstanced(dx12_cmdlist, num_indices, 1, base_index,
         (INT)base_vertex, 0);
}

static void dx12_dispatch_compute_shader(struct gfx_device *self, const struct gfx_shader *shader,
      uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groupsize_z, uint32_t groups_x,
      uint32_t groups_y, uint32_t groups_z)
{
   ID3D12GraphicsCommandList *cl;
   (void)self;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groupsize_z;
   dx12_set_root_signatures();
   dx12_set_descriptor_heaps();
   dx12_update_descriptor_tables();
   if ((s_gfx.dirty & DIRTY_COMPUTE_IMAGE_TEXTURE) && !dx12_update_compute_uav_table())
   {
      dx12_execute(false);
      dx12_set_root_signatures();
      dx12_set_descriptor_heaps();
      dx12_update_descriptor_tables();
      dx12_update_compute_uav_table();
   }

   /* graphics and compute share the bound state; dispatches are rare
    * enough not to track it */
   cl = dx12_cmdlist;
   cl->lpVtbl->SetPipelineState(cl, ((const struct dx12_shader*)shader)->compute_pipeline);
   cl->lpVtbl->SetComputeRootConstantBufferView(cl, CS_ROOT_PARAMETER_CBV,
         s_gfx.constant_buffers[0]);
   cl->lpVtbl->SetComputeRootDescriptorTable(cl, CS_ROOT_PARAMETER_SRV,
         s_gfx.srv_descriptor_base);
   cl->lpVtbl->SetComputeRootDescriptorTable(cl, CS_ROOT_PARAMETER_SAMPLERS,
         s_gfx.sampler_descriptor_base);
   cl->lpVtbl->SetComputeRootDescriptorTable(cl, CS_ROOT_PARAMETER_UAV,
         s_gfx.compute_uav_descriptor_base);
   cl->lpVtbl->Dispatch(cl, groups_x, groups_y, groups_z);
   /* and the pipeline object */
   s_gfx.dirty |= DIRTY_PIPELINE;
}

static bool dx12_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   struct gfx_framebuffer *fb = gfx_output_acquire(s_gfx.output);
   if (!fb)
      return false;
   dx12_set_and_clear_framebuffer(self, fb, clear_color, 0.0f);
   return true;
}

static void dx12_present_backbuffer(struct gfx_device *self)
{
   (void)self;
   /* the output leaves its texture as the frontend reads it and runs the
    * command list itself */
   *s_gfx.framebuffer = NULL;
   gfx_output_present(s_gfx.output);
}

static bool dx12_present_texture(struct gfx_device *self, const struct gfx_texture *texture,
      uint32_t width, uint32_t height)
{
   (void)self;
   return gfx_output_present_texture(s_gfx.output, texture, width, height);
}

static bool dx12_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   return gfx_output_is_texture_held(s_gfx.output, texture);
}

static void dx12_flush(struct gfx_device *self)
{
   (void)self;
   dx12_execute(false);
}

static void dx12_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
   dx12_execute(true);
}

static struct gfx_surface_info dx12_get_surface_info(const struct gfx_device *self)
{
   (void)self;
   return gfx_output_surface_info(s_gfx.output, s_gfx.backbuffer_scale);
}

static void dx12_on_config_changed(struct gfx_device *self, uint32_t bits)
{
   gfx_default_ops.on_config_changed(self, bits);
   /* a new filter or anisotropy: every sampler made again */
   if (bits & (CONFIG_CHANGE_BIT_ANISOTROPY | CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING))
   {
      dx12_execute(true);
      dx12_sampler_heap_clear(dx12_sampler_cache);
      dx12_reset_sampler_allocators();
   }
   /* the host config (bounding box, per-pixel lighting) shapes the root
    * signature */
   if (bits & CONFIG_CHANGE_BIT_HOST_CONFIG)
      dx12_recreate_gx_root_signature();
}

static bool dx12_is_headless(const struct gfx_device *self)
{
   (void)self;
   return !s_gfx.output;
}

void dx12_gfx_init(struct gfx_device *self, void *output, float backbuffer_scale,
      const struct gfx_links *links)
{
   unsigned i;
   memset(&s_gfx, 0, sizeof(s_gfx));
   s_gfx.links              = *links;
   s_gfx.framebuffer        = gfx_device_framebuffer(self);
   s_gfx.pipeline           = gfx_device_pipeline(self);
   s_gfx.output             = output;
   s_gfx.backbuffer_scale   = backbuffer_scale;
   s_gfx.root_signature     = dx12_root_signature(DX12_ROOT_GX);
   s_gfx.primitive_topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
   s_gfx.dirty              = DIRTY_ALL;
   for (i = 0; i < DX12_SAMPLER_COUNT; i++)
   {
      s_gfx.textures[i]         = dx12_null_srv();
      s_gfx.samplers.states[i] = links->point_sampler;
   }
   g_video_backend_kind = VIDEO_BACKEND_D3D12;
}

void dx12_efb_size(uint32_t *width, uint32_t *height)
{
   s_gfx.links.efb_size(width, height);
}

/* The device's part released, then VideoCommon's object deleted; so below */
static void dx12_device_delete(struct gfx_device *self)
{
   gfx_output_delete(s_gfx.output);
   s_gfx.output = NULL;
   gfx_default_ops.device_delete(self);
}

/* ---- the vertex manager's */

static bool dx12_constant_storage(void);

/* Every stage's constants in one place, after a command list run left
 * none bound */
static void dx12_upload_all_constants(void)
{
   const struct gfx_links *l      = &s_gfx.links;
   const uint32_t align           = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
   const uint32_t pixel_offset    = 0;
   const uint32_t vertex_offset   = (uint32_t)(pixel_offset + l->pixel.size + align - 1)
      / align * align;
   const uint32_t geometry_offset = (uint32_t)(vertex_offset + l->vertex.size + align - 1)
      / align * align;
   const uint32_t size            = geometry_offset + (uint32_t)l->geometry.size;
   struct dx12_stream_buffer *u   = &s_vm.uniforms;
   if (!dx12_stream_buffer_reserve(u, size, align))
   {
      dx12_gfx_alert("Failed to allocate space for constants in streaming buffer");
      return;
   }
   dx12_set_constant_buffer(0, u->gpu_pointer + u->current_offset + pixel_offset);
   dx12_set_constant_buffer(1, u->gpu_pointer + u->current_offset + vertex_offset);
   dx12_set_constant_buffer(3, u->gpu_pointer + u->current_offset + geometry_offset);
   memcpy(u->host_pointer + u->current_offset + pixel_offset, l->pixel.data, l->pixel.size);
   memcpy(u->host_pointer + u->current_offset + vertex_offset, l->vertex.data, l->vertex.size);
   memcpy(u->host_pointer + u->current_offset + geometry_offset, l->geometry.data,
         l->geometry.size);
   dx12_stream_buffer_commit(u, size);
   *l->vertex.dirty   = false;
   *l->geometry.dirty = false;
   *l->pixel.dirty    = false;
}

/* Room for the largest stage's constants; with none, the command list
 * runs and all of them go up again (false) */
static bool dx12_constant_storage(void)
{
   const struct gfx_links *l = &s_gfx.links;
   size_t size               = l->pixel.size;
   if (l->vertex.size > size)
      size = l->vertex.size;
   if (l->geometry.size > size)
      size = l->geometry.size;
   if (dx12_stream_buffer_reserve(&s_vm.uniforms, (uint32_t)size,
            D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
      return true;
   /* constant updates happen where state may be restored */
   dx12_gfx_warn("Executing command list while waiting for space in uniform buffer");
   dx12_execute(false);
   /* a new command list has none: all of them now, ahead of the draw */
   dx12_upload_all_constants();
   return false;
}

/* A stage's constants, if changed, into the uniform buffer at index */
static void dx12_upload_stage(const struct gfx_stage_constants *c, uint32_t index)
{
   struct dx12_stream_buffer *u = &s_vm.uniforms;
   dx12_set_constant_buffer(index, u->gpu_pointer + u->current_offset);
   memcpy(u->host_pointer + u->current_offset, c->data, c->size);
   dx12_stream_buffer_commit(u, (uint32_t)c->size);
   *c->dirty = false;
}

static void dx12_upload_uniforms(struct gfx_vertex_manager *self)
{
   const struct gfx_links *l = &s_gfx.links;
   (void)self;
   if (*l->vertex.dirty && dx12_constant_storage())
      dx12_upload_stage(&l->vertex, 1);
   if (*l->geometry.dirty && dx12_constant_storage())
      dx12_upload_stage(&l->geometry, 3);
   if (dx12_constant_storage() && *l->pixel.dirty)
      dx12_upload_stage(&l->pixel, 0);
}

static void dx12_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   const uint32_t max_vertex = s_gfx.links.max_vertex_bytes;
   const uint32_t max_index  = s_gfx.links.max_indices * 2;
   bool has_vertices = dx12_stream_buffer_reserve(&s_vm.vertices, max_vertex, vertex_stride);
   bool has_indices  = dx12_stream_buffer_reserve(&s_vm.indices, max_index, 2);
   uint8_t *cur;
   if (!has_vertices || !has_indices)
   {
      /* the pending commands first, so fences can be waited on */
      dx12_gfx_warn("Executing command list while waiting for space in vertex/index buffer");
      dx12_execute(false);
      if (!has_vertices)
         has_vertices = dx12_stream_buffer_reserve(&s_vm.vertices, max_vertex, vertex_stride);
      if (!has_indices)
         has_indices = dx12_stream_buffer_reserve(&s_vm.indices, max_index, 2);
      /* too large to ever fit */
      if (!has_vertices || !has_indices)
         dx12_gfx_alert("Failed to allocate space in streaming buffers for pending draw");
   }
   cur = s_vm.vertices.host_pointer + s_vm.vertices.current_offset;
   gfx_vertex_manager_set_buffer(self, s_vm.vertices.host_pointer, cur, cur + max_vertex,
         (uint16_t*)(s_vm.indices.host_pointer + s_vm.indices.current_offset));
}

static void dx12_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   D3D12_VERTEX_BUFFER_VIEW *vb = &s_gfx.vertex_buffer;
   D3D12_INDEX_BUFFER_VIEW *ib  = &s_gfx.index_buffer;
   (void)self;
   *out_base_vertex = vertex_stride ? s_vm.vertices.current_offset / vertex_stride : 0;
   *out_base_index  = s_vm.indices.current_offset / 2;
   dx12_stream_buffer_commit(&s_vm.vertices, num_vertices * vertex_stride);
   dx12_stream_buffer_commit(&s_vm.indices, num_indices * 2);

   if (vb->BufferLocation != s_vm.vertices.gpu_pointer || vb->StrideInBytes != vertex_stride
         || vb->SizeInBytes != s_vm.vertices.size)
   {
      vb->BufferLocation = s_vm.vertices.gpu_pointer;
      vb->StrideInBytes  = vertex_stride;
      vb->SizeInBytes    = s_vm.vertices.size;
      s_gfx.dirty       |= DIRTY_VERTEX_BUFFER;
   }
   if (s_gfx.vs_srv.ptr != s_vm.vertex_srv.cpu_handle.ptr)
   {
      s_gfx.vs_srv = s_vm.vertex_srv.cpu_handle;
      s_gfx.dirty |= DIRTY_VS_SRV;
   }
   if (ib->BufferLocation != s_vm.indices.gpu_pointer || ib->SizeInBytes != s_vm.indices.size
         || ib->Format != DXGI_FORMAT_R16_UINT)
   {
      ib->BufferLocation = s_vm.indices.gpu_pointer;
      ib->SizeInBytes    = s_vm.indices.size;
      ib->Format         = DXGI_FORMAT_R16_UINT;
      s_gfx.dirty       |= DIRTY_INDEX_BUFFER;
   }
}

/* The draw's motion vector block, in the uniform buffer: running the
 * command list once if there is no room, all constants then going up
 * again */
static float (*dx12_map_motion_vectors(struct gfx_vertex_manager *self, uint32_t size))[4]
{
   struct dx12_stream_buffer *u = &s_vm.uniforms;
   (void)self;
   if (!dx12_stream_buffer_reserve(u, size, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
   {
      dx12_gfx_warn("Executing command list while waiting for space in uniform buffer");
      dx12_execute(false);
      dx12_upload_all_constants();
      if (!dx12_stream_buffer_reserve(u, size, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
         return NULL;
   }
   return (float (*)[4])(void*)(u->host_pointer + u->current_offset);
}

static void dx12_commit_motion_vectors(struct gfx_vertex_manager *self, uint32_t size)
{
   struct dx12_stream_buffer *u              = &s_vm.uniforms;
   const D3D12_GPU_VIRTUAL_ADDRESS address = u->gpu_pointer + u->current_offset;
   (void)self;
   if (s_gfx.mv_constant_buffer != address)
   {
      s_gfx.mv_constant_buffer = address;
      s_gfx.dirty             |= DIRTY_MV_CBV;
   }
   dx12_stream_buffer_commit(u, size);
}

static void dx12_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *data,
      uint32_t size)
{
   struct dx12_stream_buffer *u = &s_vm.uniforms;
   (void)self;
   gfx_vertex_manager_invalidate_constants();
   if (!dx12_stream_buffer_reserve(u, size, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT))
   {
      dx12_gfx_warn("Executing command buffer while waiting for ext space in uniform buffer");
      dx12_execute(false);
   }
   dx12_set_constant_buffer(0, u->gpu_pointer + u->current_offset);
   dx12_set_constant_buffer(1, u->gpu_pointer + u->current_offset);
   dx12_set_constant_buffer(2, u->gpu_pointer + u->current_offset);
   memcpy(u->host_pointer + u->current_offset, data, size);
   dx12_stream_buffer_commit(u, size);
}

/* Room for size bytes of texels, running the command list once if there
 * is none */
static bool dx12_texel_reserve(uint32_t size, uint32_t elem_size)
{
   if (dx12_stream_buffer_reserve(&s_vm.texels, size, elem_size))
      return true;
   dx12_gfx_warn("Submitting command buffer while waiting for space in texel buffer");
   dx12_execute(false);
   if (dx12_stream_buffer_reserve(&s_vm.texels, size, elem_size))
      return true;
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Failed to allocate %u bytes from texel buffer", (unsigned)size);
   return false;
}

static bool dx12_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset)
{
   const uint32_t elem_size = DX12_TEXEL_SIZE(format);
   (void)self;
   if (size > s_vm.texels.size || !dx12_texel_reserve(size, elem_size))
      return false;
   memcpy(s_vm.texels.host_pointer + s_vm.texels.current_offset, data, size);
   *out_offset = s_vm.texels.current_offset / elem_size;
   dx12_stream_buffer_commit(&s_vm.texels, size);
   dx12_set_texture_descriptor(0, s_vm.texel_views[format].cpu_handle);
   return true;
}

static bool dx12_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset, const void *palette,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   const uint32_t elem_size         = DX12_TEXEL_SIZE(format);
   const uint32_t palette_elem_size = DX12_TEXEL_SIZE(palette_format);
   const uint32_t reserve_size      = size + palette_size + palette_elem_size;
   uint32_t palette_byte_offset;
   uint8_t *dst;
   (void)self;
   if (reserve_size > s_vm.texels.size || !dx12_texel_reserve(reserve_size, elem_size))
      return false;
   palette_byte_offset = (size + palette_elem_size - 1) / palette_elem_size * palette_elem_size;
   dst                 = s_vm.texels.host_pointer + s_vm.texels.current_offset;
   memcpy(dst, data, size);
   memcpy(dst + palette_byte_offset, palette, palette_size);
   *out_offset         = s_vm.texels.current_offset / elem_size;
   *out_palette_offset = (s_vm.texels.current_offset + palette_byte_offset) / palette_elem_size;
   dx12_stream_buffer_commit(&s_vm.texels, palette_byte_offset + palette_size);
   dx12_set_texture_descriptor(0, s_vm.texel_views[format].cpu_handle);
   dx12_set_texture_descriptor(1, s_vm.texel_views[palette_format].cpu_handle);
   return true;
}

/* A buffer SRV over a stream buffer, of elements of format */
static bool dx12_buffer_srv(struct dx12_descriptor_handle *handle, ID3D12Resource *buffer,
      DXGI_FORMAT format, uint32_t elements, const char *what)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;
   ID3D12Device *device;
   if (!dx12_descriptor_heap_allocate(dx12_heap(DX12_HEAP_SRV), handle))
   {
      dx12_gfx_alert(what);
      return false;
   }
   desc.Format                     = format;
   desc.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
   desc.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   desc.Buffer.FirstElement        = 0;
   desc.Buffer.NumElements         = elements;
   desc.Buffer.StructureByteStride = 0;
   desc.Buffer.Flags               = D3D12_BUFFER_SRV_FLAG_NONE;
   device = dx12_device();
   device->lpVtbl->CreateShaderResourceView(device, buffer, &desc, handle->cpu_handle);
   return true;
}

static bool dx12_vertex_manager_initialize(struct gfx_vertex_manager *self)
{
   /* by TexelBufferFormat */
   static const DXGI_FORMAT texel_formats[DX12_TEXEL_FORMATS] = {
      DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R8G8B8A8_UINT,
      DXGI_FORMAT_R32G32_UINT
   };
   unsigned i;
   if (!gfx_default_ops.vertex_manager_initialize(self))
      return false;
   memset(&s_vm, 0, sizeof(s_vm));
   dx12_stream_buffer_init(&s_vm.vertices);
   dx12_stream_buffer_init(&s_vm.indices);
   dx12_stream_buffer_init(&s_vm.uniforms);
   dx12_stream_buffer_init(&s_vm.texels);
   if (!dx12_stream_buffer_allocate(&s_vm.vertices, DX12_VERTEX_STREAM_SIZE, false)
         || !dx12_stream_buffer_allocate(&s_vm.indices, DX12_INDEX_STREAM_SIZE, false)
         || !dx12_stream_buffer_allocate(&s_vm.uniforms, DX12_UNIFORM_STREAM_SIZE, false)
         || !dx12_stream_buffer_allocate(&s_vm.texels, DX12_TEXEL_STREAM_SIZE, false))
   {
      dx12_gfx_alert("Failed to allocate streaming buffers");
      return false;
   }
   for (i = 0; i < DX12_TEXEL_FORMATS; i++)
      if (!dx12_buffer_srv(&s_vm.texel_views[i], s_vm.texels.buffer, texel_formats[i],
               s_vm.texels.size / DX12_TEXEL_SIZE(i),
               "Failed to allocate descriptor for texel buffer"))
         return false;
   if (!dx12_buffer_srv(&s_vm.vertex_srv, s_vm.vertices.buffer, DXGI_FORMAT_R32_UINT,
            s_vm.vertices.size / 4, "Failed to allocate descriptor for vertex srv"))
      return false;
   dx12_upload_all_constants();
   return true;
}

static void dx12_vertex_manager_delete(struct gfx_vertex_manager *self)
{
   dx12_stream_buffer_destroy(&s_vm.texels);
   dx12_stream_buffer_destroy(&s_vm.uniforms);
   dx12_stream_buffer_destroy(&s_vm.indices);
   dx12_stream_buffer_destroy(&s_vm.vertices);
   gfx_default_ops.vertex_manager_delete(self);
}

void dx12_gfx_fill_ops(struct gfx_backend_ops *ops)
{
   ops->set_pipeline                = dx12_set_pipeline;
   ops->set_texture                 = dx12_set_texture;
   ops->set_sampler_state           = dx12_set_sampler_state;
   ops->upload_uniforms             = dx12_upload_uniforms;
   ops->commit_buffer               = dx12_commit_buffer;
   ops->draw_indexed                = dx12_draw_indexed;
   ops->draw                        = dx12_draw;
   ops->reset_buffer                = dx12_reset_buffer;
   ops->enable_query                = dx12_enable_query;
   ops->disable_query               = dx12_disable_query;
   ops->set_viewport                = dx12_set_viewport;
   ops->set_scissor_rect            = dx12_set_scissor_rect;
   ops->set_compute_image_texture   = dx12_set_compute_image_texture;
   ops->unbind_texture              = dx12_unbind_texture;
   ops->set_framebuffer             = dx12_set_framebuffer;
   ops->set_and_discard_framebuffer = dx12_set_and_discard_framebuffer;
   ops->set_and_clear_framebuffer   = dx12_set_and_clear_framebuffer;
   ops->clear_region                = dx12_clear_region;
   ops->dispatch_compute_shader     = dx12_dispatch_compute_shader;
   ops->upload_utility_uniforms     = dx12_upload_utility_uniforms;
   ops->upload_texel_buffer         = dx12_upload_texel_buffer;
   ops->upload_texel_buffer_palette = dx12_upload_texel_buffer_palette;
   ops->bind_backbuffer             = dx12_bind_backbuffer;
   ops->present_backbuffer          = dx12_present_backbuffer;
   ops->present_texture             = dx12_present_texture;
   ops->is_texture_held             = dx12_is_texture_held;
   ops->flush                       = dx12_flush;
   ops->wait_for_gpu_idle           = dx12_wait_for_gpu_idle;
   ops->get_surface_info            = dx12_get_surface_info;
   ops->on_config_changed           = dx12_on_config_changed;
   ops->is_headless                 = dx12_is_headless;
   ops->create_texture              = dx12_create_texture;
   ops->create_staging_texture      = dx12_create_staging_texture;
   ops->create_framebuffer          = dx12_create_framebuffer;
   ops->create_framebuffer_mv       = dx12_create_framebuffer_mv;
   ops->map_motion_vectors          = dx12_map_motion_vectors;
   ops->commit_motion_vectors       = dx12_commit_motion_vectors;
   ops->create_shader_from_binary   = dx12_create_shader_from_binary;
   ops->create_vertex_format        = dx12_create_vertex_format;
   ops->create_pipeline             = dx12_create_pipeline;
   ops->texture_delete              = dx12_texture_delete;
   ops->texture_copy_rectangle      = dx12_texture_copy_rectangle;
   ops->texture_resolve             = dx12_texture_resolve;
   ops->texture_load                = dx12_texture_load;
   ops->texture_lend_load           = dx12_texture_lend_load;
   ops->texture_commit_load         = dx12_texture_commit_load;
   ops->texture_finished_rendering  = dx12_texture_finished_rendering;
   ops->staging_delete              = dx12_staging_delete;
   ops->staging_copy_from_texture   = dx12_staging_copy_from_texture;
   ops->staging_copy_to_texture     = dx12_staging_copy_to_texture;
   ops->staging_map                 = dx12_staging_map;
   ops->staging_unmap               = dx12_staging_unmap;
   ops->staging_flush               = dx12_staging_flush;
   ops->framebuffer_delete          = dx12_framebuffer_delete;
   ops->shader_delete               = dx12_shader_delete;
   ops->shader_get_binary           = dx12_shader_get_binary;
   ops->pipeline_delete             = dx12_pipeline_delete;
   ops->pipeline_write_cache_data   = dx12_pipeline_write_cache_data;
   ops->vertex_format_delete        = dx12_vertex_format_delete;
   ops->device_delete               = dx12_device_delete;
   ops->vertex_manager_delete       = dx12_vertex_manager_delete;
   ops->vertex_manager_initialize   = dx12_vertex_manager_initialize;
   ops->bounding_box_delete         = dx12_bounding_box_delete;
   ops->bounding_box_initialize     = dx12_bounding_box_initialize;
   ops->bounding_box_read           = dx12_bounding_box_read;
   ops->bounding_box_write          = dx12_bounding_box_write;
   ops->perf_query_delete           = dx12_perf_query_delete;
   ops->perf_query_initialize       = dx12_perf_query_initialize;
   ops->reset_query                 = dx12_reset_query;
   ops->get_query_result            = dx12_get_query_result;
   ops->flush_results               = dx12_flush_results;
   ops->is_flushed                  = dx12_is_flushed;
}
