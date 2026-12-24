/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VKQUERIES_H
#define VIDEOBACKENDS_VULKAN_VKQUERIES_H

/* The backend's part of VideoCommon's performance queries and bounding box, of which there is one
 * each (VideoCommon/GfxBackend.h) */

#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

void vulkan_queries_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
