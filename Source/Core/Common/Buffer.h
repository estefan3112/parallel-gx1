/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_BUFFER_H
#define COMMON_BUFFER_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include <boolean.h>
#include <retro_inline.h>

/* Bytes owned in one malloc'd block, not cleared when made. Zeroed it is
 * empty; it is moved by copying the struct and zeroing the source. */
typedef struct common_buffer
{
   uint8_t *data;
   size_t size;
} common_buffer_t;

/* Empty, its bytes freed */
static INLINE void common_buffer_free(common_buffer_t *buffer)
{
   free(buffer->data);
   buffer->data = NULL;
   buffer->size = 0;
}

/* size bytes of whatever was there, the old ones freed; false, and
 * empty, when out of memory */
static INLINE bool common_buffer_reset(common_buffer_t *buffer, size_t size)
{
   common_buffer_free(buffer);
   if (!size)
      return true;
   buffer->data = (uint8_t*)malloc(size);
   if (!buffer->data)
      return false;
   buffer->size = size;
   return true;
}

/* size bytes, the first of the old ones kept, grown or shrunk where they
 * are when the allocator can; false, and unchanged, when out of memory */
static INLINE bool common_buffer_resize(common_buffer_t *buffer, size_t size)
{
   uint8_t *data;
   if (!size)
   {
      common_buffer_free(buffer);
      return true;
   }
   data = (uint8_t*)realloc(buffer->data, size);
   if (!data)
      return false;
   buffer->data = data;
   buffer->size = size;
   return true;
}

#endif
