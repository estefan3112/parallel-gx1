/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_POINTERWRAPC_H
#define COMMON_POINTERWRAPC_H

/* The savestate cursor PointerWrap is built on, for C callers: the same bytes go the same way */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/Logging/LogC.h"

RETRO_BEGIN_DECLS

enum pointer_wrap_mode
{
   POINTER_WRAP_READ,
   POINTER_WRAP_WRITE,
   POINTER_WRAP_MEASURE,
   POINTER_WRAP_VERIFY
};

typedef struct pointer_wrap
{
   uint8_t **ptr_current;
   uint8_t *ptr_end;
   enum pointer_wrap_mode mode;
} pointer_wrap_t;

/* A verify mode mismatch, as a debug assert reports it */
void pointer_wrap_verify_failed(const void *data, const void *saved, uint32_t size);

static INLINE bool pointer_wrap_is_read(const pointer_wrap_t *p)
{
   return p->mode == POINTER_WRAP_READ;
}

/* The size bytes at data to or from the state, as the mode says; past the buffer's end the
 * wrap only measures from then on */
static INLINE void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   if (p->mode != POINTER_WRAP_MEASURE && (*p->ptr_current + size) > p->ptr_end)
      p->mode = POINTER_WRAP_MEASURE;

   switch (p->mode)
   {
      case POINTER_WRAP_READ:
         memcpy(data, *p->ptr_current, size);
         break;
      case POINTER_WRAP_WRITE:
         memcpy(*p->ptr_current, data, size);
         break;
      case POINTER_WRAP_MEASURE:
         break;
      case POINTER_WRAP_VERIFY:
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         if (memcmp(data, *p->ptr_current, size))
            pointer_wrap_verify_failed(data, *p->ptr_current, size);
#endif
         break;
   }
   *p->ptr_current += size;
}

/* A bool as one byte, whatever the platform's bool is */
static INLINE void pointer_wrap_do_bool(pointer_wrap_t *p, bool *x)
{
   uint8_t stable = (uint8_t)*x;
   pointer_wrap_do(p, &stable, 1);
   if (pointer_wrap_is_read(p))
      *x = stable != 0;
}

RETRO_END_DECLS

#endif
