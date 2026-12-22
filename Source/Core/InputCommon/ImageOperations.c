/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ImageOperations.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Image.h"
#include "Common/RFile.h"

bool input_image_make(input_image_t *image, uint32_t width, uint32_t height, input_pixel_t fill)
{
   const size_t count = (size_t)width * height;
   size_t i;
   input_image_free(image);
   image->pixels = (input_pixel_t *)malloc(count ? count * sizeof(input_pixel_t) : 1);
   if (!image->pixels)
      return false;
   for (i = 0; i < count; i++)
      image->pixels[i] = fill;
   image->width = width;
   image->height = height;
   return true;
}

bool input_image_copy(input_image_t *dst, const input_image_t *src)
{
   const size_t size = (size_t)src->width * src->height * sizeof(input_pixel_t);
   input_image_free(dst);
   dst->pixels = (input_pixel_t *)malloc(size ? size : 1);
   if (!dst->pixels)
      return false;
   if (size)
      memcpy(dst->pixels, src->pixels, size);
   dst->width = src->width;
   dst->height = src->height;
   return true;
}

void input_image_free(input_image_t *image)
{
   free(image->pixels);
   image->pixels = NULL;
   image->width = 0;
   image->height = 0;
}

/* Whether region lies inside image, its corners in order */
static bool image_holds(const input_image_t *image, const input_rect_t *region)
{
   return region->left <= region->right && region->top <= region->bottom &&
          region->right <= image->width && region->bottom <= image->height;
}

void input_image_copy_region(const input_image_t *src, input_image_t *dst,
                             const input_rect_t *src_region, const input_rect_t *dst_region)
{
   const uint32_t width = input_rect_width(dst_region);
   const uint32_t height = input_rect_height(dst_region);
   uint32_t y;
   if (!image_holds(src, src_region) || !image_holds(dst, dst_region) ||
       input_rect_width(src_region) != width || input_rect_height(src_region) != height || !width)
      return;
   for (y = 0; y < height; y++)
      memcpy(&dst->pixels[(size_t)(y + dst_region->top) * dst->width + dst_region->left],
             &src->pixels[(size_t)(y + src_region->top) * src->width + src_region->left],
             width * sizeof(input_pixel_t));
}

/* rpng decodes straight into the buffer user points at */
static uint8_t *image_alloc(void *user, size_t size)
{
   uint8_t **buffer = (uint8_t **)user;
   free(*buffer);
   *buffer = (uint8_t *)malloc(size ? size : 1);
   return *buffer;
}

bool input_image_load(input_image_t *image, const char *path)
{
   rfile_loan_t file;
   uint8_t *data = NULL;
   uint32_t width;
   uint32_t height;
   bool loaded;
   size_t i;
   if (!rfile_loan_begin(&file, path))
      return false;
   loaded = common_load_png(file.data, (size_t)file.size, image_alloc, &data, &width, &height);
   rfile_loan_end(&file);
   if (!loaded || !data)
   {
      free(data);
      return false;
   }
   input_image_free(image);
   image->pixels =
         (input_pixel_t *)malloc(((size_t)width * height) != 0 ? (size_t)width * height * 4 : 1);
   if (!image->pixels)
   {
      free(data);
      return false;
   }
   image->width = width;
   image->height = height;
   for (i = 0; i < (size_t)width * height; i++)
   {
      image->pixels[i].r = data[i * 4];
      image->pixels[i].g = data[i * 4 + 1];
      image->pixels[i].b = data[i * 4 + 2];
      image->pixels[i].a = data[i * 4 + 3];
   }
   free(data);
   return true;
}

bool input_image_write(const char *path, const input_image_t *image)
{
   const size_t count = (size_t)image->width * image->height;
   uint8_t *buffer = (uint8_t *)malloc(count ? count * 4 : 1);
   bool written;
   size_t i;
   if (!buffer)
      return false;
   for (i = 0; i < count; i++)
   {
      buffer[i * 4] = image->pixels[i].r;
      buffer[i * 4 + 1] = image->pixels[i].g;
      buffer[i * 4 + 2] = image->pixels[i].b;
      buffer[i * 4 + 3] = image->pixels[i].a;
   }
   written = common_save_png(path, buffer, image->width, image->height, image->width * 4);
   free(buffer);
   return written;
}

/* t of the way across n pixels, the last one at t = 1 */
static uint32_t image_sample_index(double t, uint32_t n)
{
   const double at = t * n;
   /* below 0 and NaN (a one-pixel target divides 0 by 0) take the first */
   const uint32_t i = at > 0.0 ? (at < 4294967295.0 ? (uint32_t)at : 0xFFFFFFFFu) : 0;
   return i < n - 1 ? i : n - 1;
}

bool input_image_resize(input_image_t *dst, const input_image_t *src, uint32_t width,
                        uint32_t height)
{
   const input_pixel_t clear = {0, 0, 0, 0};
   uint32_t x;
   uint32_t y;
   if (!input_image_make(dst, width, height, clear))
      return false;
   for (x = 0; x < width; x++)
   {
      const uint32_t sx = image_sample_index(x / (double)(width - 1), src->width);
      for (y = 0; y < height; y++)
      {
         const uint32_t sy = image_sample_index(y / (double)(height - 1), src->height);
         dst->pixels[y * width + x] = src->pixels[sx + sy * src->width];
      }
   }
   return true;
}

bool input_image_resize_keep_aspect_ratio(input_image_t *dst, const input_image_t *src,
                                          uint32_t width, uint32_t height, input_pixel_t background)
{
   const double corrected_height = width * (src->height / (double)src->width);
   const double corrected_width = height * (src->width / (double)src->height);
   input_image_t resized = {NULL, 0, 0};
   input_rect_t from;
   input_rect_t to;
   /* initially no borders */
   uint32_t top = 0;
   uint32_t left = 0;
   bool ok;

   if (!input_image_make(dst, width, height, background))
      return false;

   if (corrected_height <= height)
   {
      /* Handle vertical padding */
      const int diff = (int)(height - trunc(corrected_height));
      top = diff / 2;
      /* If the difference is odd, we need to have one side be slightly larger */
      if (diff % 2 != 0)
         top += 1;
      ok = input_image_resize(&resized, src, width, (uint32_t)corrected_height);
   }
   else
   {
      /* Handle horizontal padding */
      const int diff = (int)(width - trunc(corrected_width));
      left = diff / 2;
      if (diff % 2 != 0)
         left += 1;
      ok = input_image_resize(&resized, src, (uint32_t)corrected_width, height);
   }
   if (!ok)
      return false;

   from.left = 0;
   from.top = 0;
   from.right = resized.width;
   from.bottom = resized.height;
   to.left = left;
   to.top = top;
   to.right = left + resized.width;
   to.bottom = top + resized.height;
   input_image_copy_region(&resized, dst, &from, &to);
   input_image_free(&resized);
   return true;
}
