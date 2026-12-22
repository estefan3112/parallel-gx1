/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_CONTEXT_STATUS_H
#define DOLPHIN_LIBRETRO_CONTEXT_STATUS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* What the frontend last did to its hardware context */
enum libretro_context_state
{
   LIBRETRO_CONTEXT_UNKNOWN = 0,
   LIBRETRO_CONTEXT_RESET,
   LIBRETRO_CONTEXT_DESTROYED
};

typedef struct libretro_context_status
{
   bool initialized;
   int state; /* a LIBRETRO_CONTEXT_* */
} libretro_context_status_t;

extern libretro_context_status_t libretro_context_status;

static INLINE void libretro_context_mark_reset(void)
{
   libretro_context_status.state = LIBRETRO_CONTEXT_RESET;
}

static INLINE void libretro_context_mark_destroyed(void)
{
   libretro_context_status.state = LIBRETRO_CONTEXT_DESTROYED;
}

/* The frontend's context is there to draw with */
static INLINE bool libretro_context_is_ready(void)
{
   return libretro_context_status.state == LIBRETRO_CONTEXT_RESET;
}

static INLINE bool libretro_context_is_destroyed(void)
{
   return libretro_context_status.state == LIBRETRO_CONTEXT_DESTROYED;
}

static INLINE void libretro_context_mark_initialized(bool initialized)
{
   libretro_context_status.initialized = initialized;
}

/* The video backend was set up on it */
static INLINE bool libretro_context_is_initialized(void)
{
   return libretro_context_status.initialized;
}

RETRO_END_DECLS

#endif
