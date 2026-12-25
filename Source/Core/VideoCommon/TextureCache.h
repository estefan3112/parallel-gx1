/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's textures and its copies of the EFB, kept on the GPU for as long as the memory they are
 * from is unchanged. There is one cache, of the video thread. */
#ifndef VIDEOCOMMON_TEXTURE_CACHE_H
#define VIDEOCOMMON_TEXTURE_CACHE_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/TextureInfo.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

struct hires_texture;
struct pointer_wrap;
struct texture_index_node;

/* How graphics mods and dumps name the copies of the EFB, and those to an XFB */
#define EFB_COPY_NAME_PREFIX "efb1"
#define XFB_COPY_NAME_PREFIX "xfb1"

/* How many entries one refers to are held in place, before they take memory of their own */
#define TCACHE_INLINE_REFERENCES 4

/* A texture in the cache, or a copy of the EFB. Whoever keeps one across calls holds it
 * (tcache_entry_set). */
struct tcache_entry
{
   /* owned; NULL for a copy that only waits for its write to RAM */
   struct gfx_texture     *texture;
   /* where the texture is a render target */
   struct gfx_framebuffer *framebuffer;

   u64           hash; /* a paletted texture's is base_hash ^ its palette's */
   u64           base_hash;
   u32           addr;
   u32           size_in_bytes;
   u32           memory_stride;
   TextureFormat format;
   TLUTFormat    tlut_format;
   /* as the console sees it */
   u32           native_width;
   u32           native_height;
   u32           native_levels;

   bool is_efb_copy;
   bool is_xfb_copy;
   /* an XFB put together from RAM and the copies over it */
   bool is_xfb_container;
   bool is_custom_tex;
   bool may_have_overlapping_textures;
   /* its levels are pictures of their own, not one scaled down */
   bool has_arbitrary_mips;
   /* an XFB: all of it is hashed */
   bool force_safe_hashing;
   /* it is out of the cache, whoever holds it still */
   bool invalidated;
   /* a copy an XFB was put together from changed */
   bool reference_changed;
   /* a copy a state brought back, whose hashes may be common_hash64_v1's */
   bool hash_from_state;

   /* An XFB copy's depth and motion vectors lent with it (fbm_lend): the slot, -1 when none, and
    * its generation */
   s8  lend_slot;
   u32 lend_generation;

   u32 refs;
   /* how often its contents are locked: a newer version of it takes another entry then */
   u32 locks;
   /* counts up as entries are made */
   u64 id;
   /* the frame it was last used in, 0 while that is not over */
   int frame;

   /* where it is in the index by hash, NULL where it is not */
   struct texture_index_node *hash_node;

   /* For a texture partly updated from EFB copies, those; for an EFB copy, the textures updated
    * from it. Each once. */
   struct tcache_entry **references;
   u32                   num_references;
   u32                   references_capacity;
   struct tcache_entry  *inline_references[TCACHE_INLINE_REFERENCES];

   /* A copy whose write to RAM waits: what the GPU writes it to, and its size in words and rows */
   struct gfx_staging_texture *pending_copy;
   u32                         pending_width;
   u32                         pending_height;

   /* the texture pack's for it */
   struct hires_texture *hires_texture;

   /* For the save that met it last: which, its place in the state, and the one met after it */
   u32                  save_stamp;
   u32                  save_id;
   struct tcache_entry *save_next;

   /* what graphics mods know it by, empty until it is needed */
   char name[TEXTURE_NAME_SIZE];
};

static INLINE bool tcache_entry_is_copy(const struct tcache_entry *entry)
{
   return entry->is_xfb_copy || entry->is_efb_copy;
}

/* Has *holder hold entry, or nothing for NULL, in place of what it held */
void tcache_entry_set(struct tcache_entry **holder, struct tcache_entry *entry);

bool texture_cache_init(void);
/* Drops everything in it: before the GPU's context goes, and before the rest that may hold some of
 * it does */
void texture_cache_shutdown(void);
void texture_cache_free(void);

void texture_cache_on_config_changed(const video_config_t *config);

/* The texture a stage is set up for, bound to it; NULL where there is none. Lent until the next
 * draw. */
struct tcache_entry *texture_cache_load(u32 stage);
/* The sampler of a stage as the game set it up and the settings change it, for its entry */
SamplerState texture_cache_sampler_state(u32 stage, const struct tcache_entry *entry);
/* Has the GPU use what is bound to the stages (a bit for each) and samplers, one for each stage */
void texture_cache_bind(u32 used_textures, const SamplerState *samplers);
/* The stages whose texture the console's texture memory would not hold still are let go of */
void texture_cache_flush_stale_binds(void);

/* The picture in an XFB, and the part of it that is shown; NULL where there is none. Lent until the
 * next copy. */
struct tcache_entry *texture_cache_get_xfb(u32 address, u32 width, u32 height, u32 stride,
      struct gfx_rect *display_rect);

/* A copy of the EFB, or of the picture in it to an XFB, the game triggered */
struct efb_copy
{
   u32             address;
   u32             width;
   u32             height;
   u32             stride;
   struct gfx_rect rect;
   EFBCopyFormat   format;
   bool            is_depth;
   bool            is_intensity;
   bool            scale_by_half;
   bool            clamp_top;
   bool            clamp_bottom;
   float           y_scale;
   float           gamma;
   /* the copy filter's weights */
   CopyFilterWeights filter;
};
void texture_cache_copy_efb(const struct efb_copy *copy);
/* The XFB copy the last one made on the GPU, once; NULL when it made none */
struct tcache_entry *texture_cache_take_xfb_copy(void);
/* Writes the copies that wait for it to RAM */
void texture_cache_flush_efb_copies(void);

/* A texture in a savestate, as config has it. Loaded, it comes with a framebuffer where it is a
 * render target, both the caller's; NULL where it could not be. */
void texture_cache_serialize_texture(struct gfx_texture *texture,
      const struct gfx_texture_config *config, struct pointer_wrap *p);
struct gfx_texture *texture_cache_deserialize_texture(struct pointer_wrap *p,
      struct gfx_framebuffer **framebuffer);

void texture_cache_do_state(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
