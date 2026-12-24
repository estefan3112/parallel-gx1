/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_POINTERWRAP_H
#define COMMON_POINTERWRAP_H

/* The savestate cursor. One do_state function per thing saved goes over its fields once, and the
 * mode says whether they are read from the state, written to it, counted or compared. There is
 * no versioning: a state is the bytes of the fields in that order. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <retro_inline.h>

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

/* What do_marker expects after a part of the state */
#define POINTER_WRAP_MARKER 0x42

static INLINE void pointer_wrap_init(pointer_wrap_t *p, uint8_t **ptr, size_t size,
      enum pointer_wrap_mode mode)
{
   p->ptr_current = ptr;
   p->ptr_end     = *ptr + size;
   p->mode        = mode;
}

static INLINE bool pointer_wrap_is_read(const pointer_wrap_t *p)
{
   return p->mode == POINTER_WRAP_READ;
}

/* The size bytes at data to or from the state, as the mode says; past the buffer's end the
 * wrap only measures from then on */
void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size);

/* A variable of plain data, whole: anything without pointers but a bool or an atomic word, which
 * have their own. An array is all of its elements. */
#define POINTER_WRAP_DO(p, x) pointer_wrap_do(p, &(x), sizeof(x))

/* A bool as one byte, whatever the platform's bool is */
void pointer_wrap_do_bool(pointer_wrap_t *p, bool *x);

/* An atomic word as its plain value */
void pointer_wrap_do_atomic_int(pointer_wrap_t *p, retro_atomic_int_t *x);

/* A pointer into the buffer at base, as its offset */
void pointer_wrap_do_offset(pointer_wrap_t *p, uint8_t **x, uint8_t *base);

/* A terminated string, as its u32 length and its bytes. Read mode keeps what fits in the buffer
 * of size bytes, terminated, and passes over the rest. */
void pointer_wrap_do_cstring(pointer_wrap_t *p, char *buffer, uint32_t size);

/* The next size bytes, passed over: the caller reads them in read mode and fills them in write
 * mode. NULL past the end of the buffer. */
uint8_t *pointer_wrap_skip(pointer_wrap_t *p, uint32_t size);

/* The same behind their count, a u32 in the state; past the end of the buffer the mode is
 * measure on return */
uint8_t *pointer_wrap_do_external(pointer_wrap_t *p, uint32_t *count);

/* A word that has to be cookie when read back, or the load stops there; part names what the
 * state held before it */
void pointer_wrap_do_cookie(pointer_wrap_t *p, const char *part, uint32_t cookie);

static INLINE void pointer_wrap_do_marker(pointer_wrap_t *p, const char *part)
{
   pointer_wrap_do_cookie(p, part, POINTER_WRAP_MARKER);
}

RETRO_END_DECLS

#endif
