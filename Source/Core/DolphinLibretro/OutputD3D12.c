/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/OutputD3D.h"

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/D3D12/DX12Context.h"
#include "VideoBackends/D3D12/DX12Main.h"
#include "VideoBackends/D3D12/DX12Textures.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"

#define HAVE_D3D12
#include <libretro_d3d.h>

#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Output.h"
#include "DolphinLibretro/Video.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

typedef struct retro_hw_render_interface_d3d12 d3d12_interface_t;

/* With version 2 of the interface one target per sync index, handed over with the fence its picture
 * completes on and read where it is; with version 1 one target, which the frontend copies.
 *
 * Threaded, the GPU thread draws and publishes and the frontend's thread hands over
 * (libretro_queue_t), and a texture handed on in place is kept in the state the frontend reads it
 * in at every execution while the frontend may read it. */
typedef struct d3d12_output
{
   libretro_output_t base;
   const d3d12_interface_t *iface;
   bool v2;
   struct dx12_texture *textures[LIBRETRO_OUTPUT_MAX_SLOTS];
   struct dx12_framebuffer *framebuffers[LIBRETRO_OUTPUT_MAX_SLOTS];
   uint32_t current;
   /* A texture handed on where it is: version 2 reads it until another picture is handed on, so it
    * is kept in the state the frontend reads it in meanwhile. */
   struct dx12_texture *direct;
   bool threaded;
   libretro_queue_t queue;
} d3d12_output_t;

/* ---- The output */

/* The frontend executes whenever its frame is due: whatever it may read is left in the state it
 * reads it in by every execution of the core's, should the core have used it in another since, as a
 * copy's source say */
static void before_execute(void *opaque)
{
   d3d12_output_t *const self = (d3d12_output_t*)opaque;
   const void *held[3];
   const uint32_t n = libretro_queue_held_direct(&self->queue, held);
   uint32_t i;
   for (i = 0; i < n; i++)
      dx12_texture_transition((struct dx12_texture*)held[i], self->iface->required_state);
}

/* Left as the frontend reads it, with all that was drawn on its way: the fence value it is done
 * at */
static uint64_t submit_texture(const d3d12_output_t *self, struct dx12_texture *texture)
{
   uint64_t fence_value;
   dx12_texture_transition(texture, self->iface->required_state);
   fence_value = dx12_fence.current;
   dx12_execute(false);
   return fence_value;
}

static void show(const d3d12_output_t *self, const struct dx12_texture *texture, uint32_t width,
      uint32_t height, uint32_t slot, uint64_t fence_value)
{
   const d3d12_interface_t *const iface = self->iface;
   upscaler_hand_over(slot);
   if (self->v2)
      iface->set_texture_fenced(iface->handle, texture->resource, DXGI_FORMAT_R8G8B8A8_UNORM,
            dx12_fence_object(), fence_value);
   else
      iface->set_texture(iface->handle, texture->resource, DXGI_FORMAT_R8G8B8A8_UNORM);
   libretro_video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

static void hand_on(d3d12_output_t *self, int kind, uint32_t index, struct dx12_texture *texture,
      uint32_t width, uint32_t height)
{
   const uint64_t fence_value = submit_texture(self, texture);
   if (self->threaded)
   {
      libretro_queue_publish(&self->queue, kind, index, texture, width, height, fence_value);
      return;
   }
   upscaler_publish(0);
   show(self, texture, width, height, 0, fence_value);
}

static struct gfx_framebuffer *d3d12_output_acquire(libretro_output_t *output)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   if (self->threaded)
      /* a target the frontend does not read */
      self->current = libretro_queue_acquire_target(&self->queue);
   else if (self->v2)
   {
      /* the frontend is done with what it read from this index's texture last time it was handed
       * over */
      self->current = self->iface->get_sync_index(self->iface->handle);
      self->iface->wait_sync_index(self->iface->handle);
   }
   return &self->framebuffers[self->current]->base;
}

static void d3d12_output_present(libretro_output_t *output)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   self->direct               = NULL;
   hand_on(self, LIBRETRO_PUB_TARGET, self->current, self->textures[self->current],
         output->width, output->height);
}

/* A lent texture as the temporal upscaler takes it: left in the state shaders read it in, its
 * format a depth one where it is depth */
static void make_upscaler_image(const struct gfx_texture *lent,
      struct retro_hw_upscaler_image *out)
{
   struct dx12_texture *const texture = (struct dx12_texture*)lent;
   const uint32_t format              = texture->base.config.format;
   const bool is_depth = format == GFX_TEXFMT_D16 || format == GFX_TEXFMT_D24_S8
         || format == GFX_TEXFMT_D32F || format == GFX_TEXFMT_D32F_S8;

   dx12_texture_transition(texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   out->image  = (uint64_t)(uintptr_t)texture->resource;
   out->view   = 0;
   out->format = (unsigned)(is_depth ? d3d_dsv_format(format) : d3d_srv_format(format));
   out->state  = (unsigned)D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   out->width  = texture->base.config.width;
   out->height = texture->base.config.height;
}

/* Version 1 copies it inside video_refresh, version 2 reads it where it is; neither waits on a sync
 * index, as none of the output's textures is drawn into */
static bool d3d12_output_present_texture(libretro_output_t *output,
      const struct gfx_texture *texture, uint32_t width, uint32_t height)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   const struct gfx_texture *depth;
   const struct gfx_texture *motion_vectors;
   const int lend = libretro_output_take_lend(&depth, &motion_vectors);

   /* the depth and motion vectors drawn with it, where they were drawn, ahead of the execution that
    * hands it on */
   if (lend >= 0 && upscaler_active())
   {
      struct retro_hw_upscaler_image depth_image, motion_image;
      make_upscaler_image(depth, &depth_image);
      make_upscaler_image(motion_vectors, &motion_image);
      upscaler_stage(&motion_image, &depth_image, RETRO_HW_UPSCALER_DEPTH_INVERTED, lend);
   }

   self->direct = (struct dx12_texture*)texture;
   hand_on(self, LIBRETRO_PUB_DIRECT,
         self->threaded ? libretro_queue_free_direct(&self->queue) : 0, self->direct, width,
         height);
   return true;
}

static bool d3d12_output_is_texture_held(libretro_output_t *output,
      const struct gfx_texture *texture)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   if (self->threaded)
      return libretro_queue_holds(&self->queue, texture);
   return self->direct && &self->direct->base == texture;
}

static void d3d12_output_hand_over(libretro_output_t *output)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   libretro_picture_t picture;
   if (!self->threaded || !libretro_queue_take(&self->queue, &picture))
      return;
   show(self, (const struct dx12_texture*)picture.texture, picture.width, picture.height,
         picture.slot, picture.fence_value);
   libretro_queue_handed(&self->queue);
}

/* Threaded, every execution already leaves it readable. Else version 2 reads the texture again:
 * back to the state it reads it in if the core used it in another one meanwhile, a copy's source
 * say, ahead of the frontend's next frame on the queue. */
static void d3d12_output_keep_readable(libretro_output_t *output)
{
   const d3d12_output_t *const self = (const d3d12_output_t*)output;
   if (!self->threaded && self->v2 && self->direct
         && self->direct->state != self->iface->required_state)
      submit_texture(self, self->direct);
}

static void d3d12_output_destroy(libretro_output_t *output)
{
   d3d12_output_t *const self = (d3d12_output_t*)output;
   uint32_t i;
   libretro_output_unset_active(output);
   if (self->threaded && dx12_context_exists())
      dx12_context_set_before_execute(NULL, NULL);
   for (i = 0; i < LIBRETRO_OUTPUT_MAX_SLOTS; i++)
   {
      if (self->framebuffers[i])
         dx12_framebuffer_delete(&self->framebuffers[i]->base);
      if (self->textures[i])
         dx12_texture_delete(&self->textures[i]->base);
   }
   free(self);
}

static bool make_target(d3d12_output_t *self, uint32_t i)
{
   const struct gfx_texture_config config = libretro_output_config(&self->base);
   struct gfx_texture *const texture = dx12_create_texture(NULL, &config, "LibretroOutput", 14);
   self->textures[i]                 = (struct dx12_texture*)texture;
   if (texture)
      self->framebuffers[i] =
            (struct dx12_framebuffer*)dx12_create_framebuffer(NULL, texture, NULL);
   return self->framebuffers[i] != NULL;
}

/* NULL when it cannot be made */
static libretro_output_t *make_output(const d3d12_interface_t *iface, uint32_t width,
      uint32_t height, bool threaded)
{
   static const libretro_output_ops_t ops = {
      d3d12_output_acquire,       d3d12_output_present,   d3d12_output_present_texture,
      d3d12_output_is_texture_held, d3d12_output_keep_readable, d3d12_output_hand_over,
      d3d12_output_destroy
   };
   d3d12_output_t *const self = (d3d12_output_t*)calloc(1, sizeof(*self));
   unsigned mask              = 1;
   uint32_t count, i;
   if (!self)
      return NULL;
   self->base.ops    = &ops;
   self->base.width  = width;
   self->base.height = height;
   self->iface       = iface;
   self->v2          = iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
   self->threaded    = threaded;
   libretro_queue_init(&self->queue);

   /* threaded, the targets are this output's own, not the sync indices' */
   if (threaded)
      mask = (1u << LIBRETRO_QUEUE_IMAGES) - 1;
   else if (self->v2)
      mask = iface->get_sync_index_mask(iface->handle);
   count = libretro_output_slot_count(mask);
   for (i = 0; i < count; i++)
   {
      if ((mask & (1u << i)) && !make_target(self, i))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to create output target %u", (unsigned)i);
         d3d12_output_destroy(&self->base);
         return NULL;
      }
   }
   if (threaded)
      dx12_context_set_before_execute(before_execute, self);
   libretro_output_set_active(&self->base);
   return &self->base;
}

/* ---- The context */

/* ID3D12Device1, which logic operations need: its IID, without dxguid */
static bool has_device1(void)
{
   static const GUID iid = {
      0x77acce80, 0x638e, 0x4e65, { 0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e }
   };
   ID3D12Device *const device = dx12_device();
   IUnknown *device1          = NULL;
   if (FAILED(device->lpVtbl->QueryInterface(device, &iid, (void**)&device1)))
      return false;
   device1->lpVtbl->Release(device1);
   return true;
}

/* The context is there */
static bool start_backend(const d3d12_interface_t *d3d, int scale)
{
   const bool threaded = config_get_bool(&MAIN_CPU_THREAD);
   libretro_output_t *output;
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;

   dx12_fill_backend_info();
   video_config_verify_validity(&g_Config);
   if (!has_device1())
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Missing Direct3D 12.1+ support. Logical operations will not be supported.");
      g_backend_info.bSupportsLogicOp = false;
   }
   /* before the root signatures, which the bounding box and per-pixel lighting shape */
   video_config_activate();
   if (!dx12_context_create_resources())
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to create D3D12 global resources");
      return false;
   }

   libretro_gpu_thread_set_wanted(threaded);
   output = make_output(d3d, (uint32_t)(libretro_video_base_width() * scale),
         (uint32_t)(libretro_video_base_height() * scale), threaded);
   if (!output)
      return false;

   /* made in this order, each taken by video_backend_init_shared */
   gfx = gfx_device_new();
   dx12_gfx_install(gfx, output, (float)scale);
   perf_query = gfx_perf_query_new();
   if (!video_backend_init_shared(gfx, perf_query, bounding_box_new()))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to initialize shared components");
      return false;
   }
   return true;
}

bool libretro_d3d12_context_reset(void)
{
   const d3d12_interface_t *d3d = NULL;

   libretro_video_attach_upscaler();
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&d3d) || !d3d)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to get HW rendering interface!");
      return false;
   }
   if (d3d->interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION
         && d3d->interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "HW render interface mismatch, expected %d or %d, got %u!",
            RETRO_HW_RENDER_INTERFACE_D3D12_VERSION, RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2,
            d3d->interface_version);
      return false;
   }
   if (!dx12_create_frontend_context(d3d->device, d3d->queue))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to create the D3D12 context on the frontend's device");
      return false;
   }
   if (start_backend(d3d, libretro_video_efb_scale()))
      return true;
   dx12_context_destroy();
   return false;
}
