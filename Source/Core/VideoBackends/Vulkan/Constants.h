/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_CONSTANTS_H
#define VIDEOBACKENDS_VULKAN_CONSTANTS_H

#include "VideoBackends/Vulkan/VulkanLoader.h"

/* Number of command buffers. */
#define NUM_COMMAND_BUFFERS 8

/* Number of frames in flight, will be used to decide how many descriptor pools are used: one
 * more than the command buffers, so that a frame none of them used is always there to take */
#define NUM_FRAMES_IN_FLIGHT (NUM_COMMAND_BUFFERS + 1)

/* Staging buffer usage - optimize for uploads or readbacks */
enum vulkan_staging_buffer_type
{
   STAGING_BUFFER_TYPE_UPLOAD,
   STAGING_BUFFER_TYPE_READBACK
};

/* Descriptor set layouts */
enum vulkan_descriptor_set_layout
{
   DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS,
   DESCRIPTOR_SET_LAYOUT_STANDARD_SAMPLERS,
   DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS,
   DESCRIPTOR_SET_LAYOUT_UTILITY_UNIFORM_BUFFER,
   DESCRIPTOR_SET_LAYOUT_UTILITY_SAMPLERS,
   DESCRIPTOR_SET_LAYOUT_COMPUTE,
   NUM_DESCRIPTOR_SET_LAYOUTS
};

/* We use four pipeline layouts:
 *   - Standard
 *       - Per-stage UBO (VS/GS/PS, VS constants accessible from PS) [set=0, binding=0-3]
 *       - 8 combined image samplers (accessible from PS) [set=1, binding=0-7]
 *       - 1 SSBO accessible from PS if supported [set=2, binding=0]
 *   - Uber
 *       - Like standard, plus 1 SSBO accessible from VS if supported [set=2, binding=1]
 *   - Utility
 *       - 1 combined UBO, accessible from VS/GS/PS [set=0, binding=0]
 *       - 8 combined image samplers (accessible from PS) [set=1, binding=0-7]
 *       - 1 texel buffer (accessible from PS) [set=1, binding=8]
 *   - Compute
 *       - 1 uniform buffer [set=0, binding=0]
 *       - 8 combined image samplers [set=0, binding=1-8]
 *       - 2 texel buffers [set=0, binding=9-10]
 *       - 8 storage image [set=0, binding=11-18]
 *
 * All four pipeline layout share the first two descriptor sets (uniform buffers, PS samplers).
 * The third descriptor set (see bind points above) is used for storage or texel buffers.
 *  */
enum vulkan_pipeline_layout
{
   PIPELINE_LAYOUT_STANDARD,
   PIPELINE_LAYOUT_UBER,
   PIPELINE_LAYOUT_UTILITY,
   PIPELINE_LAYOUT_COMPUTE,
   NUM_PIPELINE_LAYOUTS
};

/* Uniform buffer bindings within the first descriptor set */
enum vulkan_uniform_buffer_binding
{
   UBO_DESCRIPTOR_SET_BINDING_PS,
   UBO_DESCRIPTOR_SET_BINDING_VS,
   UBO_DESCRIPTOR_SET_BINDING_CUST,
   UBO_DESCRIPTOR_SET_BINDING_GS,
  /* the motion vector block (VideoCommon/ShaderGenCommon.h): only with motion vectors */
   UBO_DESCRIPTOR_SET_BINDING_MV,
   NUM_UBO_DESCRIPTOR_SET_BINDINGS
};

/* Maximum number of attributes per vertex (we don't have any more than this?) */
#define MAX_VERTEX_ATTRIBUTES 16

/* Number of pixel shader texture slots */
#define NUM_UTILITY_PIXEL_SAMPLERS 8

/* Number of texel buffer binding points. */
#define NUM_COMPUTE_TEXEL_BUFFERS 2

/* Texture slots of the pixel shaders and of the compute ones, which have as many images
 * (VideoCommon/Constants.h) */
#define NUM_PIXEL_SAMPLERS 16
#define NUM_COMPUTE_SAMPLERS 8

/* Where the compute layout's bindings begin, after the uniform buffer */
#define COMPUTE_BINDING_SAMPLERS 1
#define COMPUTE_BINDING_TEXEL_BUFFERS (COMPUTE_BINDING_SAMPLERS + NUM_COMPUTE_SAMPLERS)
#define COMPUTE_BINDING_IMAGES (COMPUTE_BINDING_TEXEL_BUFFERS + NUM_COMPUTE_TEXEL_BUFFERS)

/* Textures that don't fit into this buffer will be uploaded with a separate buffer (see below). */
#define TEXTURE_UPLOAD_BUFFER_SIZE (32 * 1024 * 1024)

/* Textures greater than 1024*1024 will be put in staging textures that are released after
 * execution instead. A 2048x2048 texture is 16MB, and we'd only fit four of these in our
 * streaming buffer and be blocking frequently. Games are unlikely to have textures this
 * large anyway, so it's only really an issue for HD texture packs, and memory is not
 * a limiting factor in these scenarios anyway. */
#define STAGING_TEXTURE_UPLOAD_THRESHOLD (1024 * 1024 * 4)
#endif
