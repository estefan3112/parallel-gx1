/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>

#include "VideoBackends/OGL/OGLStreamBuffer.h"

#include "Common/Align.h"
#include "Common/MathUtil.h"
#include "Common/MemoryUtil.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoCommon/DriverDetails.h"

#define ALIGN_PINNED_MEMORY 4096u

#define SLOT(stream, x) ((int)((x) >> (stream)->bit_per_slot))

/* The fences of the ring buffers.
 *
 * ARB_sync (OpenGL 3.2) is used and required. The buffer is split up into
 * OGL_STREAM_SYNC_POINTS chunks, each with a fence that tells whether the GPU still uses it.
 *
 * More may be mapped than is written, so how much was written is kept:
 *
 * iterator      - where is written
 * free_iterator - the last place checked to be free
 * used_iterator - the last place known to be written
 *
 * To map, the slots between free_iterator and iterator are waited for (and free_iterator set
 * to iterator after). The GPU is taken to read the buffer between an unmap and the next map, so
 * the fences of the chunks between used_iterator and iterator are made when it is mapped
 * (and used_iterator set to iterator). */
static void fences_create(ogl_stream_buffer_t *stream)
{
   int i;
   for (i = 0; i < OGL_STREAM_SYNC_POINTS; i++)
      stream->fences[i] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

static void fences_delete(ogl_stream_buffer_t *stream)
{
   int i;
   for (i = SLOT(stream, stream->free_iterator) + 1; i < OGL_STREAM_SYNC_POINTS; i++)
      glDeleteSync(stream->fences[i]);
   for (i = 0; i < SLOT(stream, stream->iterator); i++)
      glDeleteSync(stream->fences[i]);
}

static void memory_alloc(ogl_stream_buffer_t *stream, uint32_t size)
{
   int i;
   /* fences for what was written */
   for (i = SLOT(stream, stream->used_iterator); i < SLOT(stream, stream->iterator); i++)
      stream->fences[i] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   stream->used_iterator = stream->iterator;

   /* the slots up to the end of what is asked for are waited for */
   for (i = SLOT(stream, stream->free_iterator) + 1;
         i <= SLOT(stream, stream->iterator + size) && i < OGL_STREAM_SYNC_POINTS; i++)
   {
      glClientWaitSync(stream->fences[i], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
      glDeleteSync(stream->fences[i]);
   }

   /* With much asked for, less written and less than the first asked for after, these fences
    * were waited for already: free_iterator does not go back before what is known to be free,
    * or the same fences would be waited for again. */
   if (stream->iterator + size > stream->free_iterator)
      stream->free_iterator = stream->iterator + size;

   if (stream->iterator + size >= stream->size)
   {
      /* full: fences for what is left at the end */
      for (i = SLOT(stream, stream->used_iterator); i < OGL_STREAM_SYNC_POINTS; i++)
         stream->fences[i] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

      /* back to the start, which any stride divides */
      stream->used_iterator = 0;
      stream->iterator      = 0;

      for (i = 0; i <= SLOT(stream, stream->iterator + size); i++)
      {
         glClientWaitSync(stream->fences[i], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
         glDeleteSync(stream->fences[i]);
      }
      stream->free_iterator = stream->iterator + size;
   }
}

/* The ways to stream, by kind:
 *
 * MAP_AND_ORPHAN: the usual way,
 * https://www.opengl.org/wiki/Buffer_Object_Streaming#Unsynchronized_buffer_mapping
 * Unsynchronised appends until the buffer is full, then a new buffer in its place. Allocating
 * anew costs, so it is not as fast as it is said to be.
 *
 * MAP_AND_SYNC: without allocating anew, a ring buffer made once. The distance between the CPU
 * and the GPU has to be minded then, or it overflows: syncing in place of orphaning.
 *
 * BUFFER_STORAGE: without mapping each time, with ARB_buffer_storage (OpenGL 4.4), which lets a
 * mapped buffer be drawn from: it is mapped for good when made. Unsynchronised mapping is no
 * easy thing for threaded drivers, where every map ends in a round trip between two threads at
 * least. A buffer mapped for good cannot be orphaned, so this syncs too.
 *
 * PINNED_MEMORY (AMD only): the same with AMD_pinned_memory. OpenGL 4.4 drivers should use
 * BUFFER_STORAGE.
 *
 * BUFFER_SUB_DATA: glBufferSubData. Everything is copied before it returns, by the driver once
 * more: only where it must be.
 *
 * BUFFER_DATA: glBufferData, for drivers that stall in glBufferSubData. It allocates the buffer
 * anew each time, which may avoid the stalls and costs more. */
static ogl_stream_buffer_t *stream_create(enum ogl_stream_kind kind, uint32_t type, uint32_t size,
      bool coherent, bool client_storage)
{
   ogl_stream_buffer_t *stream = (ogl_stream_buffer_t*)calloc(1, sizeof(*stream));
   if (!stream)
      return NULL;
   glGenBuffers(1, &stream->buffer);
   stream->type         = type;
   stream->size         = common_next_pow2(size);
   stream->bit_per_slot = common_int_log2(stream->size / OGL_STREAM_SYNC_POINTS);
   stream->kind         = (uint8_t)kind;
   stream->coherent     = coherent;

   switch (kind)
   {
      case OGL_STREAM_MAP_AND_ORPHAN:
         glBindBuffer(type, stream->buffer);
         glBufferData(type, stream->size, NULL, GL_STREAM_DRAW);
         break;
      case OGL_STREAM_MAP_AND_SYNC:
         fences_create(stream);
         glBindBuffer(type, stream->buffer);
         glBufferData(type, stream->size, NULL, GL_STREAM_DRAW);
         break;
      case OGL_STREAM_BUFFER_STORAGE:
         fences_create(stream);
         glBindBuffer(type, stream->buffer);
         /* persistent, so that the buffer can be used while mapped; coherent, so that no
          * barrier is needed after a write; client storage asks for client memory, cached,
          * for what the CPU writes in place */
         glBufferStorage(type, stream->size, NULL,
               GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | (coherent ? GL_MAP_COHERENT_BIT : 0)
               | (client_storage ? GL_CLIENT_STORAGE_BIT : 0));
         stream->pointer = (uint8_t*)glMapBufferRange(type, 0, stream->size,
               GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT
               | (coherent ? GL_MAP_COHERENT_BIT : GL_MAP_FLUSH_EXPLICIT_BIT));
         break;
      case OGL_STREAM_PINNED_MEMORY:
         fences_create(stream);
         stream->pointer = (uint8_t*)common_allocate_aligned_memory(
               common_align_up_u32(stream->size, ALIGN_PINNED_MEMORY), ALIGN_PINNED_MEMORY);
         glBindBuffer(GL_EXTERNAL_VIRTUAL_MEMORY_BUFFER_AMD, stream->buffer);
         glBufferData(GL_EXTERNAL_VIRTUAL_MEMORY_BUFFER_AMD,
               common_align_up_u32(stream->size, ALIGN_PINNED_MEMORY), stream->pointer,
               GL_STREAM_COPY);
         glBindBuffer(GL_EXTERNAL_VIRTUAL_MEMORY_BUFFER_AMD, 0);
         glBindBuffer(type, stream->buffer);
         break;
      case OGL_STREAM_BUFFER_SUB_DATA:
         glBindBuffer(type, stream->buffer);
         glBufferData(type, size, NULL, GL_STATIC_DRAW);
         stream->pointer = (uint8_t*)malloc(stream->size);
         break;
      case OGL_STREAM_BUFFER_DATA:
         glBindBuffer(type, stream->buffer);
         stream->pointer = (uint8_t*)malloc(stream->size);
         break;
   }
   return stream;
}

void ogl_stream_buffer_destroy(ogl_stream_buffer_t *stream)
{
   if (!stream)
      return;
   switch (stream->kind)
   {
      case OGL_STREAM_MAP_AND_ORPHAN:
         break;
      case OGL_STREAM_MAP_AND_SYNC:
         fences_delete(stream);
         break;
      case OGL_STREAM_BUFFER_STORAGE:
         fences_delete(stream);
         /* whichever buffer the last use of its kind left bound */
         glBindBuffer(stream->type, stream->buffer);
         glUnmapBuffer(stream->type);
         glBindBuffer(stream->type, 0);
         break;
      case OGL_STREAM_PINNED_MEMORY:
         fences_delete(stream);
         glBindBuffer(stream->type, 0);
         /* everything sent has to be done with, or the buffer can be in use still */
         glFinish();
         common_free_aligned_memory(stream->pointer);
         break;
      default: /* BUFFER_SUB_DATA, BUFFER_DATA */
         free(stream->pointer);
         break;
   }
   glDeleteBuffers(1, &stream->buffer);
   free(stream);
}

uint8_t *ogl_stream_buffer_map(ogl_stream_buffer_t *stream, uint32_t size, uint32_t *offset)
{
   uint8_t *pointer;
   switch (stream->kind)
   {
      case OGL_STREAM_MAP_AND_ORPHAN:
         if (stream->iterator + size >= stream->size)
         {
            glBufferData(stream->type, stream->size, NULL, GL_STREAM_DRAW);
            stream->iterator = 0;
         }
         pointer = (uint8_t*)glMapBufferRange(stream->type, stream->iterator, size,
               GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
         *offset = stream->iterator;
         return pointer;
      case OGL_STREAM_MAP_AND_SYNC:
         memory_alloc(stream, size);
         pointer = (uint8_t*)glMapBufferRange(stream->type, stream->iterator, size,
               GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
         *offset = stream->iterator;
         return pointer;
      case OGL_STREAM_BUFFER_STORAGE:
      case OGL_STREAM_PINNED_MEMORY:
         memory_alloc(stream, size);
         *offset = stream->iterator;
         return stream->pointer + stream->iterator;
      default: /* BUFFER_SUB_DATA, BUFFER_DATA */
         *offset = 0;
         return stream->pointer;
   }
}

uint8_t *ogl_stream_buffer_map_aligned(ogl_stream_buffer_t *stream, uint32_t size,
      uint32_t stride, uint32_t *offset)
{
   const uint32_t padding = stream->iterator % stride;
   if (padding)
      stream->iterator += stride - padding;
   return ogl_stream_buffer_map(stream, size, offset);
}

void ogl_stream_buffer_unmap(ogl_stream_buffer_t *stream, uint32_t used_size)
{
   switch (stream->kind)
   {
      case OGL_STREAM_MAP_AND_ORPHAN:
      case OGL_STREAM_MAP_AND_SYNC:
         glFlushMappedBufferRange(stream->type, 0, used_size);
         glUnmapBuffer(stream->type);
         stream->iterator += used_size;
         break;
      case OGL_STREAM_BUFFER_STORAGE:
         if (!stream->coherent)
            glFlushMappedBufferRange(stream->type, stream->iterator, used_size);
         stream->iterator += used_size;
         break;
      case OGL_STREAM_PINNED_MEMORY:
         stream->iterator += used_size;
         break;
      case OGL_STREAM_BUFFER_SUB_DATA:
         glBufferSubData(stream->type, 0, used_size, stream->pointer);
         break;
      default: /* BUFFER_DATA */
         glBufferData(stream->type, used_size, stream->pointer, GL_STREAM_DRAW);
         break;
   }
}

ogl_stream_buffer_t *ogl_stream_buffer_create_persistent_client(uint32_t type, uint32_t size)
{
   if (!g_ogl_config.bSupportsGLSync || !g_ogl_config.bSupportsGLBufferStorage
         || driver_has_bug(DRIVER_BUG_BROKEN_BUFFER_STORAGE))
      return NULL;
   return stream_create(OGL_STREAM_BUFFER_STORAGE, type, size, true, true);
}

/* The best way to stream there is with the extensions the driver has and the bugs known of it */
static enum ogl_stream_kind kind_choose(uint32_t type)
{
   /* without base vertex, only the ways that upload everything to zero work */
   if (!g_ogl_config.bSupportsGLBaseVertex)
   {
      if (!driver_has_bug(DRIVER_BUG_BROKEN_BUFFER_STREAM))
         return OGL_STREAM_BUFFER_SUB_DATA;
      /* by far the worst way: only where needed */
      return OGL_STREAM_BUFFER_DATA;
   }

   /* the syncing buffers rather than the orphaning one */
   if (g_ogl_config.bSupportsGLSync)
   {
      /* pinned memory is much faster than buffer storage on AMD cards */
      if (g_ogl_config.bSupportsGLPinnedMemory
            && !driver_has_bug(DRIVER_BUG_BROKEN_PINNED_MEMORY))
         return OGL_STREAM_PINNED_MEMORY;

      /* buffer storage works well mostly */
      if (g_ogl_config.bSupportsGLBufferStorage
            && !(driver_has_bug(DRIVER_BUG_BROKEN_BUFFER_STORAGE) && type == GL_ARRAY_BUFFER)
            && !(driver_has_bug(DRIVER_BUG_INTEL_BROKEN_BUFFER_STORAGE)
               && type == GL_ELEMENT_ARRAY_BUFFER))
         return OGL_STREAM_BUFFER_STORAGE;

      /* no mapping each time for Nvidia's drivers */
      if (driver_has_bug(DRIVER_BUG_BROKEN_UNSYNC_MAPPING))
      {
         if (driver_has_bug(DRIVER_BUG_BROKEN_BUFFER_STREAM))
            return OGL_STREAM_BUFFER_DATA;
         return OGL_STREAM_BUFFER_SUB_DATA;
      }

      return OGL_STREAM_MAP_AND_SYNC;
   }

   /* should work everywhere, and is not the best way */
   return OGL_STREAM_MAP_AND_ORPHAN;
}

ogl_stream_buffer_t *ogl_stream_buffer_create(uint32_t type, uint32_t size)
{
   return stream_create(kind_choose(type), type, size, true, false);
}
