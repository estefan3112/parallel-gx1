/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/D3D/DX11Texture.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D/DX11State.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/VideoConfigC.h"

#define DEV (g_dx11.device)
#define CTX (g_dx11.context)

typedef struct dx11_staging_texture
{
   struct gfx_staging_texture base;
   ID3D11Texture2D           *texture;
} dx11_staging_texture_t;

/* what an alert is shown and logged as */
#define ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* ---- textures */

static bool texture_create_srv(dx11_texture_t *tex)
{
   const struct gfx_texture_config *c = &tex->base.config;
   const bool multisampled            = c->samples > 1;
   D3D11_SHADER_RESOURCE_VIEW_DESC desc;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.Format = d3d_srv_format(c->format);
   switch (c->type)
   {
      case GFX_TEXTYPE_2D_ARRAY:
         if (multisampled)
         {
            desc.ViewDimension                    = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = 0;
            desc.Texture2DMSArray.ArraySize       = c->layers;
         }
         else
         {
            desc.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MostDetailedMip = 0;
            desc.Texture2DArray.MipLevels       = c->levels;
            desc.Texture2DArray.FirstArraySlice = 0;
            desc.Texture2DArray.ArraySize       = c->layers;
         }
         break;
      case GFX_TEXTYPE_2D:
         if (multisampled)
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
         else
         {
            desc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MostDetailedMip = 0;
            desc.Texture2D.MipLevels       = c->levels;
         }
         break;
      case GFX_TEXTYPE_CUBE_MAP:
         desc.ViewDimension               = D3D11_SRV_DIMENSION_TEXTURECUBE;
         desc.TextureCube.MostDetailedMip = 0;
         desc.TextureCube.MipLevels       = c->levels;
         break;
      default:
         common_msg_alert(ALERT, "Failed to create D3D SRV - unhandled type");
         return false;
   }

   hr = DEV->lpVtbl->CreateShaderResourceView(DEV, (ID3D11Resource*)tex->texture, &desc,
         &tex->srv);
   if (FAILED(hr))
   {
      const common_hresult_text_t text = dx11_hr_text(hr);
      common_msg_alert(ALERT, "Failed to create %ux%ux%u D3D SRV: %s", c->width, c->height,
            c->layers, text.text);
      return false;
   }
   return true;
}

static bool texture_create_uav(dx11_texture_t *tex)
{
   const struct gfx_texture_config *c = &tex->base.config;
   D3D11_UNORDERED_ACCESS_VIEW_DESC desc;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.Format                         = d3d_srv_format(c->format);
   desc.ViewDimension                  = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
   desc.Texture2DArray.MipSlice        = 0;
   desc.Texture2DArray.FirstArraySlice = 0;
   desc.Texture2DArray.ArraySize       = c->layers;

   hr = DEV->lpVtbl->CreateUnorderedAccessView(DEV, (ID3D11Resource*)tex->texture, &desc,
         &tex->uav);
   if (FAILED(hr))
   {
      const common_hresult_text_t text = dx11_hr_text(hr);
      common_msg_alert(ALERT, "Failed to create %ux%ux%u D3D UAV: %s", c->width, c->height,
            c->layers, text.text);
      return false;
   }
   return true;
}

struct gfx_texture *dx11_texture_create(const struct gfx_texture_config *config,
      const char *name, size_t name_len)
{
   const bool render_target = (config->flags & GFX_TEXFLAG_RENDER_TARGET) != 0;
   const bool compute_image = (config->flags & GFX_TEXFLAG_COMPUTE_IMAGE) != 0;
   dx11_texture_t *tex;
   D3D11_TEXTURE2D_DESC desc;
   HRESULT hr;

   /* A render target is made typeless, so that it can be drawn into as integers too (the
    * EFB). */
   desc.Width              = config->width;
   desc.Height             = config->height;
   desc.MipLevels          = config->levels;
   desc.ArraySize          = config->layers;
   desc.Format             = d3d_texture_format(config->format, render_target);
   desc.SampleDesc.Count   = config->samples;
   desc.SampleDesc.Quality = 0;
   desc.Usage              = D3D11_USAGE_DEFAULT;
   desc.BindFlags          = D3D11_BIND_SHADER_RESOURCE;
   desc.CPUAccessFlags     = 0;
   desc.MiscFlags          = config->type == GFX_TEXTYPE_CUBE_MAP ?
      D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
   if (render_target)
      desc.BindFlags |= gfx_format_is_depth(config->format) ? D3D11_BIND_DEPTH_STENCIL :
         D3D11_BIND_RENDER_TARGET;
   if (compute_image)
      desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

   tex = (dx11_texture_t*)calloc(1, sizeof(*tex));
   if (!tex)
      return NULL;
   tex->base.config = *config;

   hr = DEV->lpVtbl->CreateTexture2D(DEV, &desc, NULL, &tex->texture);
   if (FAILED(hr))
   {
      const common_hresult_text_t text = dx11_hr_text(hr);
      common_msg_alert(ALERT, "Failed to create %ux%ux%u D3D backing texture: %s",
            config->width, config->height, config->layers, text.text);
      free(tex);
      return NULL;
   }
   dx11_set_name(tex->texture, name, name_len);

   if (!texture_create_srv(tex) || (compute_image && !texture_create_uav(tex)))
   {
      dx11_texture_delete(&tex->base);
      return NULL;
   }
   return &tex->base;
}

void dx11_texture_delete(struct gfx_texture *texture)
{
   dx11_texture_t *tex = (dx11_texture_t*)texture;
   if (!tex)
      return;
   if (tex->srv && dx11_state_unset_texture(tex->srv) != 0)
      dx11_state_apply_textures();
   DX11_RELEASE(tex->uav);
   DX11_RELEASE(tex->srv);
   DX11_RELEASE(tex->texture);
   free(tex);
}

static struct gfx_texture *dx11_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   (void)self;
   return dx11_texture_create(config, name, name_len);
}

static void dx11_texture_copy_rectangle(struct gfx_texture *texture,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect, uint32_t dst_layer,
      uint32_t dst_level)
{
   const dx11_texture_t *dst_tex = (const dx11_texture_t*)texture;
   const dx11_texture_t *src_tex = (const dx11_texture_t*)src;
   D3D11_BOX box;
   box.left   = src_rect->left;
   box.top    = src_rect->top;
   box.right  = src_rect->right;
   box.bottom = src_rect->bottom;
   box.front  = 0;
   box.back   = 1;
   CTX->lpVtbl->CopySubresourceRegion(CTX, (ID3D11Resource*)dst_tex->texture,
         DX11_SUBRESOURCE(dst_level, dst_layer, dst_tex->base.config.levels), dst_rect->left,
         dst_rect->top, 0, (ID3D11Resource*)src_tex->texture,
         DX11_SUBRESOURCE(src_level, src_layer, src_tex->base.config.levels), &box);
}

static void dx11_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   const dx11_texture_t *dst_tex = (const dx11_texture_t*)texture;
   const dx11_texture_t *src_tex = (const dx11_texture_t*)src;
   (void)rect;
   CTX->lpVtbl->ResolveSubresource(CTX, (ID3D11Resource*)dst_tex->texture,
         DX11_SUBRESOURCE(level, layer, dst_tex->base.config.levels),
         (ID3D11Resource*)src_tex->texture,
         DX11_SUBRESOURCE(level, layer, src_tex->base.config.levels),
         d3d_texture_format(dst_tex->base.config.format, false));
}

static void dx11_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   const dx11_texture_t *tex = (const dx11_texture_t*)texture;
   (void)width;
   (void)height;
   (void)buffer_size;
   CTX->lpVtbl->UpdateSubresource(CTX, (ID3D11Resource*)tex->texture,
         DX11_SUBRESOURCE(level, layer, tex->base.config.levels), NULL, buffer,
         gfx_format_stride(tex->base.config.format, row_length), 0);
}

/* ---- staging textures */

static void dx11_staging_unmap(struct gfx_staging_texture *staging)
{
   dx11_staging_texture_t *st = (dx11_staging_texture_t*)staging;
   if (!st->base.map_pointer)
      return;
   CTX->lpVtbl->Unmap(CTX, (ID3D11Resource*)st->texture, 0);
   st->base.map_pointer = NULL;
}

static struct gfx_staging_texture *dx11_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   dx11_staging_texture_t *st;
   D3D11_TEXTURE2D_DESC desc;
   HRESULT hr;
   (void)self;

   desc.Width              = config->width;
   desc.Height             = config->height;
   desc.MipLevels          = 1;
   desc.ArraySize          = 1;
   desc.Format             = d3d_texture_format(config->format, false);
   desc.SampleDesc.Count   = 1;
   desc.SampleDesc.Quality = 0;
   desc.MiscFlags          = 0;
   if (type == GFX_STAGING_READBACK)
   {
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.BindFlags      = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   }
   else if (type == GFX_STAGING_UPLOAD)
   {
      desc.Usage          = D3D11_USAGE_DYNAMIC;
      desc.BindFlags      = D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
   }
   else
   {
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.BindFlags      = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
   }

   st = (dx11_staging_texture_t*)calloc(1, sizeof(*st));
   if (!st)
      return NULL;
   hr = DEV->lpVtbl->CreateTexture2D(DEV, &desc, NULL, &st->texture);
   if (DX11_FAILED(hr, "Failed to create staging texture"))
   {
      free(st);
      return NULL;
   }
   st->base.type       = type;
   st->base.config     = *config;
   st->base.texel_size = gfx_format_texel_size(config->format);
   st->base.map_stride = gfx_format_stride(config->format, config->width);
   return &st->base;
}

static void dx11_staging_delete(struct gfx_staging_texture *staging)
{
   dx11_staging_texture_t *st = (dx11_staging_texture_t*)staging;
   if (!st)
      return;
   dx11_staging_unmap(staging);
   DX11_RELEASE(st->texture);
   free(st);
}

static void dx11_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   dx11_staging_texture_t *st    = (dx11_staging_texture_t*)staging;
   const dx11_texture_t *src_tex = (const dx11_texture_t*)src;
   const UINT subresource        = DX11_SUBRESOURCE(src_level, src_layer,
         src->config.levels);
   dx11_staging_unmap(staging);

   if ((uint32_t)gfx_rect_width(src_rect) == st->base.config.width
         && (uint32_t)gfx_rect_height(src_rect) == st->base.config.height)
      /* the whole of it, as a depth texture has to be copied */
      CTX->lpVtbl->CopySubresourceRegion(CTX, (ID3D11Resource*)st->texture, 0, 0, 0, 0,
            (ID3D11Resource*)src_tex->texture, subresource, NULL);
   else
   {
      D3D11_BOX box;
      box.left   = src_rect->left;
      box.top    = src_rect->top;
      box.front  = 0;
      box.right  = src_rect->right;
      box.bottom = src_rect->bottom;
      box.back   = 1;
      CTX->lpVtbl->CopySubresourceRegion(CTX, (ID3D11Resource*)st->texture, 0,
            (UINT)dst_rect->left, (UINT)dst_rect->top, 0, (ID3D11Resource*)src_tex->texture,
            subresource, &box);
   }
   st->base.needs_flush = true;
}

static void dx11_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   dx11_staging_texture_t *st    = (dx11_staging_texture_t*)staging;
   const dx11_texture_t *dst_tex = (const dx11_texture_t*)dst;
   const UINT subresource        = DX11_SUBRESOURCE(dst_level, dst_layer,
         dst->config.levels);
   dx11_staging_unmap(staging);

   if ((uint32_t)gfx_rect_width(src_rect) == dst->config.width
         && (uint32_t)gfx_rect_height(src_rect) == dst->config.height)
      CTX->lpVtbl->CopySubresourceRegion(CTX, (ID3D11Resource*)dst_tex->texture, subresource,
            0, 0, 0, (ID3D11Resource*)st->texture, 0, NULL);
   else
   {
      D3D11_BOX box;
      box.left   = src_rect->left;
      box.top    = src_rect->top;
      box.front  = 0;
      box.right  = src_rect->right;
      box.bottom = src_rect->bottom;
      box.back   = 1;
      CTX->lpVtbl->CopySubresourceRegion(CTX, (ID3D11Resource*)dst_tex->texture, subresource,
            (UINT)dst_rect->left, (UINT)dst_rect->top, 0, (ID3D11Resource*)st->texture, 0,
            &box);
   }
}

static bool dx11_staging_map(struct gfx_staging_texture *staging)
{
   dx11_staging_texture_t *st = (dx11_staging_texture_t*)staging;
   D3D11_MAPPED_SUBRESOURCE mapped;
   D3D11_MAP map_type;
   HRESULT hr;
   if (st->base.map_pointer)
      return true;

   if (st->base.type == GFX_STAGING_READBACK)
      map_type = D3D11_MAP_READ;
   else if (st->base.type == GFX_STAGING_UPLOAD)
      map_type = D3D11_MAP_WRITE_DISCARD;
   else
      map_type = D3D11_MAP_READ_WRITE;

   hr = CTX->lpVtbl->Map(CTX, (ID3D11Resource*)st->texture, 0, map_type, 0, &mapped);
   if (DX11_FAILED(hr, "Failed to map readback texture"))
      return false;
   st->base.map_pointer = (char*)mapped.pData;
   st->base.map_stride  = mapped.RowPitch;
   return true;
}

static void dx11_staging_flush(struct gfx_staging_texture *staging)
{
   /* the context's own to do */
   staging->needs_flush = false;
}

/* ---- framebuffers */

struct gfx_framebuffer *dx11_framebuffer_create(struct gfx_texture *color,
      struct gfx_texture *depth)
{
   const struct gfx_texture *either = color ? color : depth;
   dx11_framebuffer_t *fb;
   HRESULT hr;
   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   fb = (dx11_framebuffer_t*)calloc(1, sizeof(*fb));
   if (!fb)
      return NULL;
   fb->base.color_attachment = color;
   fb->base.depth_attachment = depth;
   fb->base.color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   fb->base.depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   fb->base.width            = either->config.width;
   fb->base.height           = either->config.height;
   fb->base.layers           = either->config.layers;
   fb->base.samples          = either->config.samples;

   if (color)
   {
      ID3D11Resource *resource = (ID3D11Resource*)((const dx11_texture_t*)color)->texture;
      DXGI_FORMAT integer_format;
      D3D11_RENDER_TARGET_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format = d3d_rtv_format(color->config.format, false);
      if (color->config.samples > 1)
      {
         desc.ViewDimension                    = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
         desc.Texture2DMSArray.FirstArraySlice = 0;
         desc.Texture2DMSArray.ArraySize       = color->config.layers;
      }
      else
      {
         desc.ViewDimension                  = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
         desc.Texture2DArray.MipSlice        = 0;
         desc.Texture2DArray.FirstArraySlice = 0;
         desc.Texture2DArray.ArraySize       = color->config.layers;
      }
      hr = DEV->lpVtbl->CreateRenderTargetView(DEV, resource, &desc, &fb->rtv);
      if (DX11_FAILED(hr, "Failed to create render target view for framebuffer"))
      {
         free(fb);
         return NULL;
      }

      /* as integers too where there are logic operations (Windows 8 on) */
      integer_format = d3d_rtv_format(color->config.format, true);
      if (g_backend_info.bSupportsLogicOp && integer_format != desc.Format)
      {
         desc.Format = integer_format;
         hr = DEV->lpVtbl->CreateRenderTargetView(DEV, resource, &desc, &fb->integer_rtv);
         DX11_FAILED(hr, "Failed to create integer render target view for framebuffer");
      }
   }

   if (depth)
   {
      D3D11_DEPTH_STENCIL_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format = d3d_dsv_format(depth->config.format);
      if (depth->config.samples > 1)
      {
         desc.ViewDimension                    = D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY;
         desc.Texture2DMSArray.FirstArraySlice = 0;
         desc.Texture2DMSArray.ArraySize       = depth->config.layers;
      }
      else
      {
         desc.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
         desc.Texture2DArray.MipSlice        = 0;
         desc.Texture2DArray.FirstArraySlice = 0;
         desc.Texture2DArray.ArraySize       = depth->config.layers;
      }
      hr = DEV->lpVtbl->CreateDepthStencilView(DEV,
            (ID3D11Resource*)((const dx11_texture_t*)depth)->texture, &desc, &fb->dsv);
      if (DX11_FAILED(hr, "Failed to create depth stencil view for framebuffer"))
      {
         dx11_framebuffer_delete(&fb->base);
         return NULL;
      }
   }
   return &fb->base;
}

void dx11_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   dx11_framebuffer_t *fb = (dx11_framebuffer_t*)framebuffer;
   if (!fb)
      return;
   dx11_state_forget_framebuffer(fb);
   DX11_RELEASE(fb->dsv);
   DX11_RELEASE(fb->integer_rtv);
   DX11_RELEASE(fb->rtv);
   free(fb);
}

static struct gfx_framebuffer *dx11_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   (void)self;
   return dx11_framebuffer_create(color, depth);
}

void dx11_framebuffer_unbind(const dx11_framebuffer_t *fb)
{
   const dx11_texture_t *color = (const dx11_texture_t*)fb->base.color_attachment;
   const dx11_texture_t *depth = (const dx11_texture_t*)fb->base.depth_attachment;
   bool apply                  = false;
   if (color && dx11_state_unset_texture(color->srv) != 0)
      apply = true;
   if (depth && dx11_state_unset_texture(depth->srv) != 0)
      apply = true;
   if (apply)
      dx11_state_apply_textures();
}

void dx11_framebuffer_clear(const dx11_framebuffer_t *fb, const float *color, float depth)
{
   if (fb->base.depth_format != GFX_TEXFMT_UNDEFINED)
      CTX->lpVtbl->ClearDepthStencilView(CTX, fb->dsv, D3D11_CLEAR_DEPTH, depth, 0);
   if (fb->rtv)
      CTX->lpVtbl->ClearRenderTargetView(CTX, fb->rtv, color);
}

void dx11_texture_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture            = dx11_create_texture;
   ops->create_staging_texture    = dx11_create_staging_texture;
   ops->create_framebuffer        = dx11_create_framebuffer;
   ops->texture_delete            = dx11_texture_delete;
   ops->texture_copy_rectangle    = dx11_texture_copy_rectangle;
   ops->texture_resolve           = dx11_texture_resolve;
   ops->texture_load              = dx11_texture_load;
   ops->staging_delete            = dx11_staging_delete;
   ops->staging_copy_from_texture = dx11_staging_copy_from_texture;
   ops->staging_copy_to_texture   = dx11_staging_copy_to_texture;
   ops->staging_map               = dx11_staging_map;
   ops->staging_unmap             = dx11_staging_unmap;
   ops->staging_flush             = dx11_staging_flush;
   ops->framebuffer_delete        = dx11_framebuffer_delete;
}
