/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_SHADER_BINARY_H
#define VIDEOCOMMON_SHADER_BINARY_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

/* A shader's code for the GPU (SPIR-V, DXBC or DXIL): the block it lives
 * in, owned by the shader, and the code within it. rslc's result block is
 * kept whole, the code pointing into it, and given back with release
 * (shader_arena_blob_release); code read back from the disk cache gets a
 * block of its own, freed with free() (release NULL). */
typedef struct shader_binary
{
   void          *block;
   const uint8_t *code;
   size_t         size;
   void         (*release)(void *block);
} shader_binary_t;

static INLINE void shader_binary_init(shader_binary_t *binary)
{
   binary->block   = NULL;
   binary->code    = NULL;
   binary->size    = 0;
   binary->release = NULL;
}

static INLINE void shader_binary_free(shader_binary_t *binary)
{
   if (binary->release)
      binary->release(binary->block);
   else
      free(binary->block);
   shader_binary_init(binary);
}

/* Code from elsewhere, copied into a block of its own. False if it could
 * not be allocated. */
static INLINE bool shader_binary_copy(shader_binary_t *binary, const void *data, size_t size)
{
   shader_binary_init(binary);
   binary->block = malloc(size ? size : 1);
   if (!binary->block)
      return false;
   if (size)
      memcpy(binary->block, data, size);
   binary->code = (const uint8_t*)binary->block;
   binary->size = size;
   return true;
}

#endif
