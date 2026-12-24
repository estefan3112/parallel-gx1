/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VKGFX_H
#define VIDEOBACKENDS_VULKAN_VKGFX_H

/* The backend's part of VideoCommon's device and vertex manager, of which there is one each
 * (VideoCommon/GfxBackend.h) */

#include <stdint.h>

#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Makes self the device in use (g_gfx_ops), drawing into output, a frame output that goes with
 * it, at backbuffer_scale. The object cache, the command buffers and the state are there. */
void vulkan_gfx_install(struct gfx_device *self, void *output, float backbuffer_scale);

/* The EFB drawn into */
void vulkan_efb_size(uint32_t *width, uint32_t *height);

RETRO_END_DECLS

#endif
