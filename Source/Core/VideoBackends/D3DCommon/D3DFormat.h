/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The DXGI formats Direct3D 11 and 12 make a texture's format
 * (enum gfx_texture_format) as, and the reverse. */

#ifndef VIDEOBACKENDS_D3DCOMMON_D3DFORMAT_H
#define VIDEOBACKENDS_D3DCOMMON_D3DFORMAT_H

#include <stdint.h>

#include <dxgiformat.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The texture's own format; typeless where views of it are of other
 * formats */
DXGI_FORMAT d3d_texture_format(uint32_t format, bool typeless);
/* A shader resource view's */
DXGI_FORMAT d3d_srv_format(uint32_t format);
/* A render target view's; integer for logic ops */
DXGI_FORMAT d3d_rtv_format(uint32_t format, bool integer);
/* A depth stencil view's */
DXGI_FORMAT d3d_dsv_format(uint32_t format);
/* The texture format of a DXGI one, GFX_TEXFMT_UNDEFINED if none */
uint32_t d3d_format_from_dxgi(DXGI_FORMAT format);

RETRO_END_DECLS

#endif
