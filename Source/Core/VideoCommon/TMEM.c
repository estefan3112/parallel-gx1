/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TMEM.h"

#include <string.h>

#include "Common/BitUtils.h"
#include "Common/PointerWrap.h"
#include "VideoCommon/BPMemory.h"

/* TMEM emulation tracks which textures should be cached in TMEM on a real console.
 * There are two good reasons to do this:
 *
 * 1. Some games deliberately avoid invalidating a texture, overwrite it with an EFB copy,
 *    and then expect the original texture to still be found in TMEM for another draw call.
 *    Spyro: A Hero's Tail is known for using such overwritten textures.
 *    However, other games like:
 *      * Sonic Riders
 *      * Metal Arms: Glitch in the System
 *      * Godzilla: Destroy All Monsters Melee
 *      * NHL Slapshot
 *      * Tak and the Power of Juju
 *      * Night at the Museum: Battle of the Smithsonian
 *      * 428: Fūsa Sareta Shibuya de
 *    are known to (accidentally or deliberately) avoid invalidating and then expect the pattern
 *    of the draw and the fact that the whole texture doesn't fit in TMEM to self-invalidate the
 *    texture. These are usually full-screen efb copies.
 *    So we must track the size of the textures as an heuristic to see if they will self-invalidate
 *    or not.
 *
 * 2. It actually improves Dolphin's performance in safer texture hashing modes, by reducing the
 *    amount of times a texture needs to be hashed when reused in subsequent draws.
 *
 * As a side-effect, TMEM emulation also tracks if the texture unit configuration has changed at
 * all, which Dolphin's TextureCache takes advantage of.
 *
 * Checking if a texture fits in TMEM or not is complicated by the fact that Flipper's TMEM is quite
 * configurable.
 * Each of the eight texture units has two banks (even and odd) that can be pointed at any offset
 * and set to any size. It is completely valid to have overlapping banks, and performance can be
 * improved by overlapping the caches of texture units that are drawing the same textures.
 *
 * For trilinear textures, the even/odd banks contain the even/odd LODs of the texture. TMEM has two
 * banks of 512KB each, covering the upper and lower halves of TMEM's address space. The two banks
 * be accessed simultaneously, allowing a trilinear texture sample to be completed at the same cost
 * as a bilinear sample, assuming the even and odd banks are mapped onto different banks.
 *
 * 32bit textures are actually stored as two 16bit textures in separate banks, allowing a bilinear
 * sample of a 32bit texture at the same cost as a 16bit bilinear/trilinear sample. A trilinear
 * sample of a 32bit texture costs more.
 *
 * TODO: I'm not sure if it's valid for a texture unit's even and odd banks to overlap. There might
 *       actually be a hard requirement for even and odd banks to live in different banks of TMEM.
 *
 * Note: This is still very much a heuristic.
 *       Actually knowing if a texture is partially or fully cached within TMEM would require
 *       extensive software rasterization, or sampler feedback from a hardware backend. */

#define NUM_UNITS 8

/* As savestates hold them */
enum
{
   /* the configuration has changed */
   UNIT_INVALID,
   /* not cached: too big, or over another unit's */
   UNIT_VALID,
   /* all of the previous draw's is cached */
   UNIT_CACHED
};

struct tmem_bank
{
   u32 width;
   u32 height;
   u32 base;
   u32 size;
};

struct tmem_unit
{
   struct tmem_bank even;
   struct tmem_bank odd;
   u32 state;
};

static struct tmem_unit s_units[NUM_UNITS];

void tmem_configuration_changed(u32 bp_address, u32 value)
{
   struct tmem_unit *unit = &s_units[TEX_UNIT_OF_ADDRESS(bp_address)];
   TexImage1 even;
   TexImage2 odd;

   /* BPStructs has filtered out writes that change nothing */
   unit->state = UNIT_INVALID;

   switch (TEX_UNIT_REGISTER(bp_address))
   {
      case TEX_UNIT_SETIMAGE1:
         even.hex = value;
         unit->even.width = even.cache_width;
         unit->even.height = even.cache_height;
         unit->even.base = (u32)even.tmem_even << 5;
         unit->even.size = 0;
         break;
      case TEX_UNIT_SETIMAGE2:
         odd.hex = value;
         unit->odd.width = odd.cache_width;
         unit->odd.height = odd.cache_height;
         unit->odd.base = (u32)odd.tmem_odd << 5;
         unit->odd.size = 0;
         break;
      default:
         break;
   }
}

void tmem_invalidate(void)
{
   u32 i;
   for (i = 0; i < NUM_UNITS; i++)
      s_units[i].state = UNIT_INVALID;
}

static u32 bank_size(const struct tmem_bank *bank)
{
   /* The sizes the SDK supports: 32, 128 and 512 KiB */
   if (bank->width == bank->height && bank->width >= 3 && bank->width <= 5)
      return (32 * 1024) << (2 * (bank->width - 3));

   /* The registers allow many more. Until hardware tests say whether they work, a guess. */
   return 512u << (bank->width + bank->height);
}

void tmem_bind(u32 index, u32 blocks_wide, u32 blocks_high, bool is_mipmapped, bool is_32_bit)
{
   struct tmem_unit *unit = &s_units[index];
   const u32 size = blocks_wide * blocks_high * 32;
   bool fits;

   /* The even bank holds the first level, and the other even ones */
   unit->even.size = bank_size(&unit->even);
   fits = size <= unit->even.size;

   /* The odd one holds the alpha and red channels of 32 bit textures, or the odd levels */
   if (is_mipmapped || is_32_bit)
   {
      unit->odd.size = bank_size(&unit->odd);
      fits = fits && size <= unit->odd.size;
   }
   else
      unit->odd.size = 0;

   /* TODO: This is what games appear to expect from hardware. But it seems odd, as it doesn't line
    * up with how much more memory mipmaps take, just 33%. Hardware testing is required to see
    * exactly what gets used. */
   if (is_mipmapped)
   {
      /* the rest of the even levels are behind the first */
      unit->even.size *= 2;
      if (is_32_bit)
         unit->odd.size *= 2;
   }

   unit->state = fits ? UNIT_CACHED : UNIT_VALID;
}

static bool banks_overlap(const struct tmem_bank *a, const struct tmem_bank *b)
{
   if (a->size == 0 || b->size == 0)
      return false;
   return (a->base <= b->base && a->base + a->size > b->base)
         || (b->base <= a->base && b->base + b->size > a->base);
}

static bool units_overlap(const struct tmem_unit *a, const struct tmem_unit *b)
{
   if (a->state == UNIT_INVALID || b->state == UNIT_INVALID)
      return false;
   return banks_overlap(&a->even, &b->even) || banks_overlap(&a->even, &b->odd)
         || banks_overlap(&a->odd, &b->even) || banks_overlap(&a->odd, &b->odd);
}

void tmem_finalize_binds(u32 used_textures)
{
   for (; used_textures; used_textures &= used_textures - 1)
   {
      const u32 i = compat_ctz(used_textures);
      struct tmem_unit *unit = &s_units[i];
      u32 j;

      if (banks_overlap(&unit->even, &unit->odd))
         unit->state = UNIT_VALID;
      for (j = 0; j < NUM_UNITS; j++)
      {
         /* neither is cached then; both were valid at least */
         if (j != i && units_overlap(unit, &s_units[j]))
         {
            unit->state = UNIT_VALID;
            s_units[j].state = UNIT_VALID;
         }
      }
   }
}

bool tmem_is_cached(u32 unit)
{
   return s_units[unit].state == UNIT_CACHED;
}

bool tmem_is_valid(u32 unit)
{
   return s_units[unit].state != UNIT_INVALID;
}

void tmem_init(void)
{
   memset(s_units, 0, sizeof(s_units));
}

void tmem_do_state(struct pointer_wrap *p)
{
   pointer_wrap_do(p, s_units, sizeof(s_units));
}
