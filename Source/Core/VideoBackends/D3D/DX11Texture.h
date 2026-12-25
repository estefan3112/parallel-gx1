/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 11 backend's textures, staging textures and framebuffers. */
#ifndef VIDEOBACKENDS_D3D_DX11TEXTURE_H
#define VIDEOBACKENDS_D3D_DX11TEXTURE_H

#include "VideoBackends/D3D/DX11Context.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

typedef struct dx11_texture
{
   struct gfx_texture         base;
   ID3D11Texture2D           *texture;
   ID3D11ShaderResourceView  *srv;
   ID3D11UnorderedAccessView *uav;  /* a compute image's */
} dx11_texture_t;

typedef struct dx11_framebuffer
{
   struct gfx_framebuffer  base;
   ID3D11RenderTargetView *rtv;
   /* the colour as integers, which logic operations are drawn through; NULL without them */
   ID3D11RenderTargetView *integer_rtv;
   ID3D11DepthStencilView *dsv;
} dx11_framebuffer_t;

/* What the frame output makes its targets with, before there is a device object */
struct gfx_texture *dx11_texture_create(const struct gfx_texture_config *config,
      const char *name, size_t name_len);
void dx11_texture_delete(struct gfx_texture *texture);
struct gfx_framebuffer *dx11_framebuffer_create(struct gfx_texture *color,
      struct gfx_texture *depth);
void dx11_framebuffer_delete(struct gfx_framebuffer *framebuffer);

/* A framebuffer's textures off the pixel shader's slots: one is not read and drawn into */
void dx11_framebuffer_unbind(const dx11_framebuffer_t *framebuffer);
void dx11_framebuffer_clear(const dx11_framebuffer_t *framebuffer, const float *color,
      float depth);

void dx11_texture_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
