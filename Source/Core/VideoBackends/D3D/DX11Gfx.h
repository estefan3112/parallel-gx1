/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 11 backend's part of VideoCommon's device, vertex manager, queries and bounding
 * box, of which there is one each (VideoCommon/GfxBackend.h). Called on the thread that holds
 * the frontend's context. */
#ifndef VIDEOBACKENDS_D3D_DX11GFX_H
#define VIDEOBACKENDS_D3D_DX11GFX_H

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Makes self the device in use (g_gfx_ops), drawing its pictures into output
 * (DolphinLibretro/Output.h), which it takes, at backbuffer_scale. False if out of memory. */
bool dx11_gfx_install(struct gfx_device *self, void *output, float backbuffer_scale);

/* Everything bound on the context again, after someone else used it */
void dx11_gfx_restore_context(void);

RETRO_END_DECLS

#endif
