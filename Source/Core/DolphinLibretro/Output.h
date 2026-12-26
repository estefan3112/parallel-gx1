/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_OUTPUT_H
#define DOLPHIN_LIBRETRO_OUTPUT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Where a backend draws the picture it presents, and what hands that picture to the frontend, which
 * owns the window: a render target the frontend reads in place, not a swap chain. The backend's
 * device has it as its output (gfx_output_*, VideoCommon/GfxBackend.h) and deletes it. */
typedef struct libretro_output libretro_output_t;

typedef struct libretro_output_ops
{
   /* The framebuffer this frame's picture goes into, once the frontend is done with what it last
    * read from it */
   struct gfx_framebuffer *(*acquire)(libretro_output_t *output);
   /* The picture is complete: hands it on */
   void (*present)(libretro_output_t *output);
   /* Hands on the top-left width x height of a texture as the picture, where it is, in place of one
    * drawn into what acquire returns; false when this output only hands on its own targets. The
    * caller keeps the texture and its contents as they are for as long as it is the last picture
    * handed on. */
   bool (*present_texture)(libretro_output_t *output, const struct gfx_texture *texture,
         uint32_t width, uint32_t height);
   /* Whether a texture handed on so may still be read by the frontend, now or later: the caller
    * keeps it alive until it is not. NULL where none is kept. */
   bool (*is_texture_held)(libretro_output_t *output, const struct gfx_texture *texture);
   /* The frontend is about to read the last picture handed on, again or for the first time, the
    * core having gone on drawing since: what it reads is left the way it reads it. NULL where it
    * is anyway. */
   void (*keep_readable)(libretro_output_t *output);
   /* Hands the newest picture another thread published over to the frontend, on its thread. NULL
    * where none does. */
   void (*hand_over)(libretro_output_t *output);
   void (*destroy)(libretro_output_t *output);
} libretro_output_ops_t;

/* The start of each API's own */
struct libretro_output
{
   const libretro_output_ops_t *ops;
   uint32_t width;
   uint32_t height;
};

/* The output in use, which the two after this are for; NULL for none */
void libretro_output_set_active(libretro_output_t *output);
/* It is not, if it was */
void libretro_output_unset_active(const libretro_output_t *output);
void libretro_output_keep_readable(void);
void libretro_output_hand_over(void);

/* What the texture handed on next was drawn with, for the temporal upscaler, once: its place in the
 * ring it is lent from, -1 when there is nothing (gfx_output_lend_next) */
int libretro_output_take_lend(const struct gfx_texture **depth,
      const struct gfx_texture **motion_vectors);

/* What each sync index of the frontend can name: the frontend reads the picture where it is drawn,
 * so there is one target per index the frontend can be reading from while the next picture is
 * drawn. */
#define LIBRETRO_OUTPUT_MAX_SLOTS 32

/* The sync indices a mask names: one past the highest */
uint32_t libretro_output_slot_count(unsigned mask);
struct gfx_texture_config libretro_output_config(const libretro_output_t *output);

/* ---- A threaded output's pictures between the GPU thread, which publishes them, and the
 * frontend's, which hands them over: the newest published (pending), the one being handed over
 * (taking) and the one shown (handed), each one of the output's images (LIBRETRO_PUB_TARGET, its
 * index) or a texture handed on in place (LIBRETRO_PUB_DIRECT, the index of its description). The
 * frontend may read any of the three. */
enum
{
   LIBRETRO_PUB_NONE,
   LIBRETRO_PUB_TARGET,
   LIBRETRO_PUB_DIRECT
};

/* Images of the output's own: the one drawn into, and the two the frontend may read, as one
 * published and not being handed over is drawn into again in place */
#define LIBRETRO_QUEUE_IMAGES 3
/* Descriptions of textures handed on in place: at most three are read */
#define LIBRETRO_QUEUE_DIRECT 4

typedef struct libretro_picture
{
   int kind; /* LIBRETRO_PUB_* */
   uint32_t index;
   /* the queue's slot it was published in (0-3) */
   uint32_t slot;
   const void *texture;
   uint32_t width;
   uint32_t height;
   uint64_t fence_value;
} libretro_picture_t;

/* A published picture's description, written by the GPU thread and read by the frontend's; relaxed
 * fields, ordered by the generation that names the slot. */
typedef struct libretro_queue_slot
{
   retro_atomic_int_t kind_index; /* kind << 8 | index */
   retro_atomic_int_t size;       /* width << 16 | height */
   retro_atomic_ptr_t texture;
   retro_atomic_64_t fence_value;
} libretro_queue_slot_t;

/* Lock-free: one producer (the GPU thread) and one consumer (the frontend's thread).
 *   pending  generation published last, slot generation & 3, with a bit set once the consumer took
 *            it; 0 when none. The consumer claims it, and the producer reclaims an untaken one,
 *            each with a CAS: exactly one of them wins.
 *   taking   the picture the consumer is handing over, handed the one handed last, each
 *            (kind << 8 | index) + 1 or 0; written only by the consumer, taking before its claim.
 * The rest is the producer's own. */
typedef struct libretro_queue
{
   libretro_queue_slot_t slots[4];
   retro_atomic_int_t pending;
   retro_atomic_int_t taking;
   retro_atomic_int_t handed;
   int generation;
   const void *direct_textures[LIBRETRO_QUEUE_DIRECT];
} libretro_queue_t;

void libretro_queue_init(libretro_queue_t *queue);

/* The GPU thread: the image to draw the next picture into */
uint32_t libretro_queue_acquire_target(libretro_queue_t *queue);
/* a description's slot the frontend is not using */
uint32_t libretro_queue_free_direct(libretro_queue_t *queue);
void libretro_queue_publish(libretro_queue_t *queue, int kind, uint32_t index,
      const void *texture, uint32_t width, uint32_t height, uint64_t fence_value);
/* the textures handed on in place that the frontend may read, at most three, into textures */
uint32_t libretro_queue_held_direct(libretro_queue_t *queue, const void **textures);
bool libretro_queue_holds(libretro_queue_t *queue, const void *texture);

/* The frontend's thread: the picture to hand over, if there is a new one */
bool libretro_queue_take(libretro_queue_t *queue, libretro_picture_t *out);
/* handed over, and the frontend's frame reading it submitted */
void libretro_queue_handed(libretro_queue_t *queue);

RETRO_END_DECLS

#endif
