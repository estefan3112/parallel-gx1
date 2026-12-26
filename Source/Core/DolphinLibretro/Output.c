/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Output.h"

#include <stddef.h>

#include "VideoCommon/Gfx.h"
#include "VideoCommon/Upscaler.h"

static libretro_output_t *s_active;

/* Given by the GPU thread just before the texture (gfx_output_lend_next) */
static const struct gfx_texture *s_lend_depth;
static const struct gfx_texture *s_lend_motion_vectors;
static int s_lend = -1;

/* ---- For the backends' devices (VideoCommon/GfxBackend.h) */

struct gfx_framebuffer *gfx_output_acquire(void *output)
{
   libretro_output_t *const self = (libretro_output_t*)output;
   return self->ops->acquire(self);
}

void gfx_output_present(void *output)
{
   libretro_output_t *const self = (libretro_output_t*)output;
   self->ops->present(self);
}

bool gfx_output_present_texture(void *output, const struct gfx_texture *texture, uint32_t width,
      uint32_t height)
{
   libretro_output_t *const self = (libretro_output_t*)output;
   return self->ops->present_texture(self, texture, width, height);
}

void gfx_output_lend_next(const struct gfx_texture *depth,
      const struct gfx_texture *motion_vectors, int lend)
{
   s_lend_depth          = depth;
   s_lend_motion_vectors = motion_vectors;
   s_lend                = lend;
}

bool gfx_output_is_texture_held(void *output, const struct gfx_texture *texture)
{
   libretro_output_t *const self = (libretro_output_t*)output;
   return self->ops->is_texture_held && self->ops->is_texture_held(self, texture);
}

void gfx_output_delete(void *output)
{
   libretro_output_t *const self = (libretro_output_t*)output;
   if (self)
      self->ops->destroy(self);
}

struct gfx_surface_info gfx_output_surface_info(const void *output, float scale)
{
   const libretro_output_t *const self = (const libretro_output_t*)output;
   struct gfx_surface_info info;
   info.width  = self ? self->width : 1;
   info.height = self ? self->height : 0;
   info.scale  = scale;
   info.format = self ? GFX_TEXFMT_RGBA8 : GFX_TEXFMT_UNDEFINED;
   return info;
}

/* ---- For the frontend's thread */

void libretro_output_set_active(libretro_output_t *output)
{
   s_active = output;
}

void libretro_output_unset_active(const libretro_output_t *output)
{
   if (s_active == output)
      s_active = NULL;
}

void libretro_output_keep_readable(void)
{
   if (s_active && s_active->ops->keep_readable)
      s_active->ops->keep_readable(s_active);
}

void libretro_output_hand_over(void)
{
   if (s_active && s_active->ops->hand_over)
      s_active->ops->hand_over(s_active);
}

/* ---- For the outputs */

int libretro_output_take_lend(const struct gfx_texture **depth,
      const struct gfx_texture **motion_vectors)
{
   const int lend  = s_lend;
   *depth          = s_lend_depth;
   *motion_vectors = s_lend_motion_vectors;
   s_lend          = -1;
   return lend;
}

uint32_t libretro_output_slot_count(unsigned mask)
{
   uint32_t n = 0;
   while (mask && n < LIBRETRO_OUTPUT_MAX_SLOTS)
   {
      mask >>= 1;
      n++;
   }
   return n;
}

struct gfx_texture_config libretro_output_config(const libretro_output_t *output)
{
   return gfx_texture_config_make(output->width, output->height, 1, 1, 1, GFX_TEXFMT_RGBA8,
         GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D);
}

/* ---- The queue */

#define QUEUE_TAKEN           0x40000000
#define QUEUE_GENERATION_MASK 0x3fffffff

static int queue_tag(int kind, uint32_t index)
{
   return (kind << 8 | (int)index) + 1;
}

void libretro_queue_init(libretro_queue_t *queue)
{
   uint32_t i;
   for (i = 0; i < 4; i++)
   {
      retro_atomic_int_init(&queue->slots[i].kind_index, LIBRETRO_PUB_NONE << 8);
      retro_atomic_int_init(&queue->slots[i].size, 0);
      retro_atomic_ptr_init(&queue->slots[i].texture, NULL);
      retro_atomic_64_init(&queue->slots[i].fence_value, 0);
   }
   retro_atomic_int_init(&queue->pending, 0);
   retro_atomic_int_init(&queue->taking, 0);
   retro_atomic_int_init(&queue->handed, 0);
   queue->generation = 0;
   for (i = 0; i < LIBRETRO_QUEUE_DIRECT; i++)
      queue->direct_textures[i] = NULL;
}

static libretro_queue_slot_t *queue_slot(libretro_queue_t *queue, int pending)
{
   return &queue->slots[pending & 3];
}

/* GPU thread: whether an image or description is published, being handed over or handed; the
 * consumer only ever newly holds the pending one */
static bool is_in_use(libretro_queue_t *queue, int kind, uint32_t index)
{
   const int tag     = queue_tag(kind, index);
   const int pending = retro_atomic_load_acquire_int(&queue->pending);
   if (pending
         && retro_atomic_load_relaxed_int(&queue_slot(queue, pending)->kind_index) == tag - 1)
      return true;
   return retro_atomic_load_acquire_int(&queue->taking) == tag
         || retro_atomic_load_acquire_int(&queue->handed) == tag;
}

uint32_t libretro_queue_acquire_target(libretro_queue_t *queue)
{
   const int pending = retro_atomic_load_acquire_int(&queue->pending);
   uint32_t i        = 0;

   /* The picture published and not taken is not wanted any more: drawn into again, in place,
    * unless the consumer claims it first */
   if (pending && !(pending & QUEUE_TAKEN))
   {
      const int kind_index =
            retro_atomic_load_relaxed_int(&queue_slot(queue, pending)->kind_index);
      if (kind_index >> 8 == LIBRETRO_PUB_TARGET
            && retro_atomic_cas_int(&queue->pending, pending, 0))
         return (uint32_t)kind_index & 0xff;
   }
   while (i < LIBRETRO_QUEUE_IMAGES && is_in_use(queue, LIBRETRO_PUB_TARGET, i))
      i++;
   return i;
}

uint32_t libretro_queue_free_direct(libretro_queue_t *queue)
{
   uint32_t i = 0;
   while (i < LIBRETRO_QUEUE_DIRECT && is_in_use(queue, LIBRETRO_PUB_DIRECT, i))
      i++;
   return i;
}

void libretro_queue_publish(libretro_queue_t *queue, int kind, uint32_t index,
      const void *texture, uint32_t width, uint32_t height, uint64_t fence_value)
{
   libretro_queue_slot_t *slot;
   int generation = (queue->generation + 1) & QUEUE_GENERATION_MASK;

   if (!generation)
      generation = 1;
   queue->generation = generation;

   slot = queue_slot(queue, generation);
   retro_atomic_store_relaxed_int(&slot->kind_index, queue_tag(kind, index) - 1);
   retro_atomic_store_relaxed_int(&slot->size, (int)(width << 16 | (height & 0xffff)));
   retro_atomic_store_relaxed_ptr(&slot->texture, (void*)texture);
   retro_atomic_store_relaxed_64(&slot->fence_value, (int64_t)fence_value);
   if (kind == LIBRETRO_PUB_DIRECT && index < LIBRETRO_QUEUE_DIRECT)
      queue->direct_textures[index] = texture;
   /* the inputs the temporal upscaler gets with it travel in its slot */
   upscaler_publish((unsigned)generation & 3);

   /* the slot's fields before the generation that names it */
   retro_atomic_exchange_int(&queue->pending, generation);
}

bool libretro_queue_take(libretro_queue_t *queue, libretro_picture_t *out)
{
   for (;;)
   {
      const int pending = retro_atomic_load_acquire_int(&queue->pending);
      libretro_queue_slot_t *slot;
      uint32_t size;
      int kind_index;

      if (!pending || (pending & QUEUE_TAKEN))
         return false;

      slot             = queue_slot(queue, pending);
      kind_index       = retro_atomic_load_relaxed_int(&slot->kind_index);
      size             = (uint32_t)retro_atomic_load_relaxed_int(&slot->size);
      out->kind        = kind_index >> 8;
      out->index       = (uint32_t)kind_index & 0xff;
      out->width       = size >> 16;
      out->height      = size & 0xffff;
      out->slot        = (uint32_t)pending & 3;
      out->texture     = retro_atomic_load_relaxed_ptr(&slot->texture);
      out->fence_value = (uint64_t)retro_atomic_load_relaxed_64(&slot->fence_value);

      /* Held before claimed, so the producer never sees it free in between; the copy is whole if
       * the claim succeeds, as the slot is rewritten only after four more publishes */
      retro_atomic_store_release_int(&queue->taking, queue_tag(out->kind, out->index));
      if (retro_atomic_cas_int(&queue->pending, pending, pending | QUEUE_TAKEN))
         return true;
      retro_atomic_store_release_int(&queue->taking, 0);
   }
}

void libretro_queue_handed(libretro_queue_t *queue)
{
   retro_atomic_store_release_int(&queue->handed, retro_atomic_load_relaxed_int(&queue->taking));
   retro_atomic_store_release_int(&queue->taking, 0);
}

/* GPU thread: the texture of a held description */
static const void *held_texture(const libretro_queue_t *queue, int tag)
{
   const int kind       = (tag - 1) >> 8;
   const uint32_t index = (uint32_t)(tag - 1) & 0xff;
   if (!tag || kind != LIBRETRO_PUB_DIRECT || index >= LIBRETRO_QUEUE_DIRECT)
      return NULL;
   return queue->direct_textures[index];
}

uint32_t libretro_queue_held_direct(libretro_queue_t *queue, const void **textures)
{
   const int pending = retro_atomic_load_acquire_int(&queue->pending);
   const void *taking;
   const void *handed;
   uint32_t n = 0;

   if (pending)
   {
      libretro_queue_slot_t *const slot = queue_slot(queue, pending);
      if (retro_atomic_load_relaxed_int(&slot->kind_index) >> 8 == LIBRETRO_PUB_DIRECT)
         textures[n++] = retro_atomic_load_relaxed_ptr(&slot->texture);
   }
   taking = held_texture(queue, retro_atomic_load_acquire_int(&queue->taking));
   if (taking)
      textures[n++] = taking;
   handed = held_texture(queue, retro_atomic_load_acquire_int(&queue->handed));
   if (handed)
      textures[n++] = handed;
   return n;
}

bool libretro_queue_holds(libretro_queue_t *queue, const void *texture)
{
   const void *held[3];
   const uint32_t n = libretro_queue_held_direct(queue, held);
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      if (held[i] == texture)
         return true;
   }
   return false;
}
