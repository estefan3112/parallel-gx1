/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_OBJECT_CACHE_C_H
#define VIDEOBACKENDS_VULKAN_OBJECT_CACHE_C_H

#include <stdint.h>

#include <retro_common_api.h>

#include "VideoBackends/Vulkan/VulkanLoader.h"

RETRO_BEGIN_DECLS

/* The most descriptors of a type one set of any layout holds: a pool with this many for each set
 * it may allocate never runs out of a type first */
uint32_t vulkan_most_descriptors_per_set(VkDescriptorType type);

RETRO_END_DECLS

#endif
