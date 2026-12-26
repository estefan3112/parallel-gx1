/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_IMAGE_H
#define COMMON_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Where a decoded image goes: size octets the caller owns, or NULL to give up */
typedef uint8_t *(*common_image_alloc_t)(void *user, size_t size);

/* A PNG decoded to R, G, B, A bytes, straight into what alloc gives for it */
bool common_load_png(const uint8_t *input, size_t input_size, common_image_alloc_t alloc,
      void *user, uint32_t *width_out, uint32_t *height_out);

/* R, G, B, A rows stride bytes apart, written to path as a PNG */
bool common_save_png(const char *path, const uint8_t *input, uint32_t width, uint32_t height,
      uint32_t stride);

RETRO_END_DECLS

#endif
