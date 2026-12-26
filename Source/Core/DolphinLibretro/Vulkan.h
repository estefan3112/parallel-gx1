/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_VULKAN_H
#define DOLPHIN_LIBRETRO_VULKAN_H

/* first of Vulkan's */
#include "VideoBackends/Vulkan/VulkanLoader.h"

#include <boolean.h>
#include <libretro_vulkan.h>
#include <retro_common_api.h>

#include "DolphinLibretro/Output.h"

RETRO_BEGIN_DECLS

/* The device made for the frontend, on its instance, for the backend to draw with: the frontend
 * calls these before the context is there */
extern const struct retro_hw_render_context_negotiation_interface_vulkan
      libretro_vulkan_negotiation;

/* The context is there: takes the interface it comes with, false without one that fits */
bool libretro_vulkan_take_interface(void);
/* It is gone */
void libretro_vulkan_drop_interface(void);
/* The backend comes up on it, at a scale of the output */
bool libretro_vulkan_start(float scale);

/* One image per sync index, read by the frontend where it is, in shader-read layout, on the queue
 * both submit to.
 *
 * Threaded, the GPU thread draws and publishes and the frontend's thread hands over
 * (libretro_queue_t), and a texture handed on in place is kept in shader-read layout at every
 * submission while the frontend may read it. NULL when it cannot be made. */
libretro_output_t *libretro_vulkan_output_new(
      const struct retro_hw_render_interface_vulkan *iface, uint32_t width, uint32_t height,
      bool threaded);

RETRO_END_DECLS

#endif
