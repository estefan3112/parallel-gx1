/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The cached interpreter's code: a run of callbacks, each followed by its
 * operands, and the region they are written to. Nothing in it is executable. */

#ifndef DOLPHIN_POWERPC_CACHEDINTERPRETEREMITTER_H
#define DOLPHIN_POWERPC_CACHEDINTERPRETEREMITTER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* ppc_state is the PowerPC::PowerPCState. The return value of most
 * callbacks is the distance in memory to the next callback; one that
 * returns 0 exits the block. 32-bit return values seem to perform better
 * than 64-bit ones. */
typedef int32_t (*cached_callback_t)(void *ppc_state, const void *operands);

typedef struct cached_emitter
{
   /* Where code will be written to. */
   uint8_t *code;
   /* Past the end of the region we're allowed to write to. */
   uint8_t *code_end;
   /* Set when a write that would pass code_end was refused. To be checked
    * after a block has been written: its code must not be run when set. */
   bool write_failed;
} cached_emitter_t;

typedef struct cached_code_block
{
   cached_emitter_t emit;
   uint8_t *region;
   size_t region_size;
   /* How far into the region code may have been written since it was last
    * poisoned: everything written lies below a pointer the emitter wrote up
    * to, or was handed, so a clear poisons that much and leaves the
    * untouched rest alone. */
   size_t dirty_size;
} cached_code_block_t;

static INLINE void cached_emitter_set_code_ptr(cached_emitter_t *emit, uint8_t *begin,
      uint8_t *end)
{
   emit->code         = begin;
   emit->code_end     = end;
   emit->write_failed = false;
}

/* Writes the callback and lends the place of its operands, for the caller
 * to fill: size bytes, a multiple of the pointer size. NULL when they don't
 * fit, with write_failed set. */
static INLINE void *cached_emitter_write(cached_emitter_t *emit, cached_callback_t callback,
      size_t size)
{
   uint8_t *const code = emit->code;
   if (code + sizeof(callback) + size >= emit->code_end)
   {
      emit->write_failed = true;
      return NULL;
   }
   *(cached_callback_t*)code = callback;
   emit->code                = code + sizeof(callback) + size;
   return code + sizeof(callback);
}

/* What stands where no code should run */
int32_t cached_poison_callback(void *ppc_state, const void *operands);

void cached_block_alloc(cached_code_block_t *block, size_t size);
void cached_block_free(cached_code_block_t *block);
/* Poisons what may have been written, and starts over */
void cached_block_clear(cached_code_block_t *block);
/* The emitter's own, noting how far the code may have been written: the
 * pointer left behind and the one taken up. */
void cached_block_set_code_ptr(cached_code_block_t *block, uint8_t *begin, uint8_t *end);
/* Whether less is left than the biggest block could ever need */
bool cached_block_is_almost_full(const cached_code_block_t *block);

RETRO_END_DECLS

#endif
