/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef VIDEOCOMMON_TEX_BYTES_H
#define VIDEOCOMMON_TEX_BYTES_H

#include <stddef.h>

#include <retro_inline.h>

#include "Common/CommonTypes.h"

/* A run of texture bytes. Reads through texture_decode_texel past its end give zeros. */
struct tex_bytes
{
   const u8 *data;
   size_t size;
};

/* The bytes from offset on; none past the end. */
static INLINE struct tex_bytes tex_bytes_skip(struct tex_bytes bytes, size_t offset)
{
   if (offset > bytes.size)
      offset = bytes.size;
   bytes.data += offset;
   bytes.size -= offset;
   return bytes;
}

#endif
