/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_IMAGE_OPERATIONS_H
#define INPUTCOMMON_IMAGE_OPERATIONS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

typedef struct input_pixel
{
   uint8_t r;
   uint8_t g;
   uint8_t b;
   uint8_t a;
} input_pixel_t;

/* Edges: right and bottom are one past the last column and row */
typedef struct input_rect
{
   uint32_t left;
   uint32_t top;
   uint32_t right;
   uint32_t bottom;
} input_rect_t;

/* All zeroes is an empty image */
typedef struct input_image
{
   input_pixel_t *pixels; /* malloc'd, width * height of them */
   uint32_t width;
   uint32_t height;
} input_image_t;

static INLINE uint32_t input_rect_width(const input_rect_t *r)
{
   return r->right > r->left ? r->right - r->left : r->left - r->right;
}

static INLINE uint32_t input_rect_height(const input_rect_t *r)
{
   return r->bottom > r->top ? r->bottom - r->top : r->top - r->bottom;
}

/* image, freed first, width by height of fill; false when out of memory */
bool input_image_make(input_image_t *image, uint32_t width, uint32_t height, input_pixel_t fill);
/* dst, freed first, a copy of src */
bool input_image_copy(input_image_t *dst, const input_image_t *src);
void input_image_free(input_image_t *image);

/* src_region of src over dst_region of dst; nothing where the regions differ in size or leave
 * their images */
void input_image_copy_region(const input_image_t *src, input_image_t *dst,
                             const input_rect_t *src_region, const input_rect_t *dst_region);
/* image, freed first, the PNG at path */
bool input_image_load(input_image_t *image, const char *path);
bool input_image_write(const char *path, const input_image_t *image);
/* dst, freed first, src scaled to width by height, sampling the nearest pixel */
bool input_image_resize(input_image_t *dst, const input_image_t *src, uint32_t width,
                        uint32_t height);
/* As input_image_resize, at src's shape, centred on background */
bool input_image_resize_keep_aspect_ratio(input_image_t *dst, const input_image_t *src,
                                          uint32_t width, uint32_t height,
                                          input_pixel_t background);

RETRO_END_DECLS

#endif
