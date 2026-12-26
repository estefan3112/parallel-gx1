/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/OutputD3D.h"

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/D3D/DX11Context.h"
#include "VideoBackends/D3D/DX11Gfx.h"
#include "VideoBackends/D3D/DX11State.h"
#include "VideoBackends/D3D/DX11Texture.h"

#define HAVE_D3D11
#include <libretro_d3d.h>

#include "Common/Logging/LogC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Output.h"
#include "DolphinLibretro/Video.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

typedef struct retro_hw_render_interface_d3d11 d3d11_interface_t;

/* With version 2 of the interface one target per sync index, named with set_texture and read where
 * it is; with version 1 one target, which the frontend reads from pixel shader slot 0 while
 * video_refresh runs. */
typedef struct d3d11_output
{
   libretro_output_t base;
   struct gfx_texture *textures[LIBRETRO_OUTPUT_MAX_SLOTS];
   struct gfx_framebuffer *framebuffers[LIBRETRO_OUTPUT_MAX_SLOTS];
   uint32_t current;
} d3d11_output_t;

/* The interface where it is version 2, and the levels of its context lock this thread holds */
static const d3d11_interface_t *s_v2;
static unsigned s_depth;

/* ---- The context lock */

void libretro_d3d11_lock(void)
{
   bool used;
   if (!s_v2)
      return;
   used = s_v2->lock_context(s_v2->handle);
   /* the frontend had the context: everything bound goes back */
   if (s_depth++ == 0 && used && g_gfx && g_dx11_state.active)
      dx11_gfx_restore_context();
}

void libretro_d3d11_unlock(void)
{
   if (!s_v2 || !s_depth)
      return;
   s_depth--;
   s_v2->unlock_context(s_v2->handle);
}

/* Every level held is released, for video_refresh or a wait on the frontend, and taken again */
static unsigned suspend_lock(void)
{
   const unsigned depth = s_depth;
   while (s_depth)
      libretro_d3d11_unlock();
   return depth;
}

static void resume_lock(unsigned depth)
{
   while (depth--)
      libretro_d3d11_lock();
}

/* ---- The output */

static struct gfx_framebuffer *d3d11_output_acquire(libretro_output_t *output)
{
   d3d11_output_t *const self = (d3d11_output_t*)output;
   /* Version 1: the frontend read the last picture inside video_refresh. Version 2: it is done
    * with this index's texture once the wait returns, which needs the context lock released. */
   if (s_v2)
   {
      unsigned depth;
      self->current = s_v2->get_sync_index(s_v2->handle);
      depth         = suspend_lock();
      s_v2->wait_sync_index(s_v2->handle);
      resume_lock(depth);
   }
   return self->framebuffers[self->current];
}

static void show(const struct gfx_texture *texture, uint32_t width, uint32_t height)
{
   unsigned depth;
   s_v2->set_texture(s_v2->handle, ((const dx11_texture_t*)texture)->texture);
   depth = suspend_lock();
   libretro_video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
   /* rebinds everything if the frontend drew meanwhile */
   resume_lock(depth);
}

static void d3d11_output_present(libretro_output_t *output)
{
   d3d11_output_t *const self         = (d3d11_output_t*)output;
   ID3D11DeviceContext *const context = g_dx11.context;
   ID3D11RenderTargetView *no_view    = NULL;
   /* None of the core's constant buffers left for the frontend's shader passes, which bind theirs
    * only for the stages that use them */
   ID3D11Buffer *no_buffers[3] = { NULL, NULL, NULL };

   if (s_v2)
   {
      show(self->textures[self->current], output->width, output->height);
      return;
   }
   context->lpVtbl->OMSetRenderTargets(context, 1, &no_view, NULL);
   context->lpVtbl->PSSetShaderResources(context, 0, 1,
         &((dx11_texture_t*)self->textures[0])->srv);
   context->lpVtbl->VSSetConstantBuffers(context, 0, 3, no_buffers);
   context->lpVtbl->PSSetConstantBuffers(context, 0, 3, no_buffers);
   context->lpVtbl->GSSetConstantBuffers(context, 0, 1, no_buffers);

   libretro_video_refresh_now(output->width, output->height);

   dx11_gfx_restore_context();
}

/* Version 2 only: version 1 reads pixel shader slot 0, which needs a view of one 2D texture. The
 * immediate context orders the frontend's reads before anything drawn into the texture after; no
 * sync index is waited on, as none of the output's targets is drawn into. */
static bool d3d11_output_present_texture(libretro_output_t *output,
      const struct gfx_texture *texture, uint32_t width, uint32_t height)
{
   (void)output;
   if (!s_v2)
      return false;
   show(texture, width, height);
   return true;
}

static void d3d11_output_destroy(libretro_output_t *output)
{
   d3d11_output_t *const self = (d3d11_output_t*)output;
   uint32_t i;
   for (i = 0; i < LIBRETRO_OUTPUT_MAX_SLOTS; i++)
   {
      dx11_framebuffer_delete(self->framebuffers[i]);
      dx11_texture_delete(self->textures[i]);
   }
   free(self);
}

static bool make_target(d3d11_output_t *self, uint32_t i)
{
   const struct gfx_texture_config config = libretro_output_config(&self->base);
   self->textures[i]                      = dx11_texture_create(&config, "LibretroOutput", 14);
   if (self->textures[i])
      self->framebuffers[i] = dx11_framebuffer_create(self->textures[i], NULL);
   return self->framebuffers[i] != NULL;
}

/* NULL when it cannot be made */
static libretro_output_t *make_output(uint32_t width, uint32_t height)
{
   static const libretro_output_ops_t ops = {
      d3d11_output_acquire, d3d11_output_present, d3d11_output_present_texture, NULL, NULL, NULL,
      d3d11_output_destroy
   };
   const unsigned mask        = s_v2 ? s_v2->get_sync_index_mask(s_v2->handle) : 1u;
   const uint32_t count       = libretro_output_slot_count(mask);
   d3d11_output_t *const self = (d3d11_output_t*)calloc(1, sizeof(*self));
   uint32_t i;
   if (!self)
      return NULL;
   self->base.ops    = &ops;
   self->base.width  = width;
   self->base.height = height;
   for (i = 0; i < count; i++)
   {
      if ((mask & (1u << i)) && !make_target(self, i))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to create output target %u", (unsigned)i);
         d3d11_output_destroy(&self->base);
         return NULL;
      }
   }
   return &self->base;
}

/* ---- The context */

/* With the context lock held */
static bool start_backend(const d3d11_interface_t *d3d, int scale)
{
   libretro_output_t *output;
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;

   if (!dx11_context_set(d3d->device, d3d->context, d3d->featureLevel))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Missing Direct3D 11.1 support. Logical operations will not be supported.");
   if (!g_video_backend)
      return false;

   dx11_fill_backend_info();
   video_config_verify_validity(&g_Config);
   video_config_activate();

   output = make_output((uint32_t)(libretro_video_base_width() * scale),
         (uint32_t)(libretro_video_base_height() * scale));
   if (!output)
      return false;

   /* made in this order, each taken by video_backend_init_shared */
   gfx = gfx_device_new();
   if (!dx11_gfx_install(gfx, output, (float)scale))
   {
      /* which takes the output with it */
      gfx_device_delete(gfx);
      return false;
   }
   perf_query = gfx_perf_query_new();
   return video_backend_init_shared(gfx, perf_query, bounding_box_new());
}

bool libretro_d3d11_context_reset(void)
{
   const d3d11_interface_t *d3d = NULL;
   bool started;

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&d3d) || !d3d)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to get HW rendering interface!");
      return false;
   }
   if (d3d->interface_version != RETRO_HW_RENDER_INTERFACE_D3D11_VERSION
         && d3d->interface_version != RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "HW render interface mismatch, expected %d or %d, got %u!",
            RETRO_HW_RENDER_INTERFACE_D3D11_VERSION, RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2,
            d3d->interface_version);
      return false;
   }
   s_v2 = d3d->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2 ? d3d : NULL;
   s_depth = 0;
   libretro_d3d11_lock();
   started = start_backend(d3d, libretro_video_efb_scale());
   libretro_d3d11_unlock();
   return started;
}

void libretro_d3d11_forget_context(void)
{
   s_v2    = NULL;
   s_depth = 0;
}
