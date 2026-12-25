/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLSTREAMBUFFER_H
#define VIDEOBACKENDS_OGL_OGLSTREAMBUFFER_H

/* A buffer that data is streamed to the GPU through, in the way that is best for the driver */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLExtensions/GLExtensions.h"

RETRO_BEGIN_DECLS

#define OGL_STREAM_SYNC_POINTS 16

/* How the buffer is streamed, chosen for the driver when it is made (OGLStreamBuffer.c) */
enum ogl_stream_kind
{
   OGL_STREAM_MAP_AND_ORPHAN = 0,
   OGL_STREAM_MAP_AND_SYNC,
   OGL_STREAM_BUFFER_STORAGE,
   OGL_STREAM_PINNED_MEMORY,
   OGL_STREAM_BUFFER_SUB_DATA,
   OGL_STREAM_BUFFER_DATA
};

typedef struct ogl_stream_buffer
{
   uint8_t *pointer; /* what the CPU writes to, when not mapped each time */
   GLsync fences[OGL_STREAM_SYNC_POINTS];
   GLuint buffer;
   uint32_t type;
   uint32_t size;
   uint32_t iterator;      /* where is written */
   uint32_t used_iterator; /* the last place known to be written */
   uint32_t free_iterator; /* the last place checked to be free */
   int bit_per_slot;
   uint8_t kind; /* enum ogl_stream_kind */
   bool coherent;
} ogl_stream_buffer_t;

/* Of size bytes at least, bound to type; NULL when out of memory */
ogl_stream_buffer_t *ogl_stream_buffer_create(uint32_t type, uint32_t size);
/* Mapped for good, in client memory: what the CPU writes in place goes straight into what the
 * GPU reads. NULL without buffer storage. */
ogl_stream_buffer_t *ogl_stream_buffer_create_persistent_client(uint32_t type, uint32_t size);
/* NULL is let be */
void ogl_stream_buffer_destroy(ogl_stream_buffer_t *stream);

/* Where at most size bytes are written, and in *offset where that is in the buffer. What the
 * buffer held is gone. How much was written is told when it is unmapped. */
uint8_t *ogl_stream_buffer_map(ogl_stream_buffer_t *stream, uint32_t size, uint32_t *offset);
/* The same at a multiple of stride */
uint8_t *ogl_stream_buffer_map_aligned(ogl_stream_buffer_t *stream, uint32_t size,
      uint32_t stride, uint32_t *offset);
void ogl_stream_buffer_unmap(ogl_stream_buffer_t *stream, uint32_t used_size);

RETRO_END_DECLS

#endif
