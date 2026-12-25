/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureInfo.h"

#include <inttypes.h>
#include <stdio.h>

#include <encodings/xxh64.h>
#include <retro_miscellaneous.h>

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Core/HW/MemmapC.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/TextureDecoder.h"

void texture_info_from_stage(struct texture_info *info, u32 stage)
{
   const TexUnit *tex = tex_unit(&bpmem.tex, stage);
   u32 raw_mip_count;
   u32 most_mips;

   info->stage = stage;
   info->address = tex->texImage3.image_base << 5;
   info->format = tex->texImage0.format;
   info->tlut_format = tex->texTlut.tlut_format;
   info->tlut = texture_memory_at(tex->texTlut.tmem_offset << 9);
   info->from_tmem = tex->texImage1.cache_manually_managed != 0;
   if (info->from_tmem)
   {
      info->tmem_even = texture_memory_at(tex->texImage1.tmem_even * TMEM_LINE_SIZE);
      info->tmem_odd = texture_memory_at(tex->texImage2.tmem_odd * TMEM_LINE_SIZE);
      info->data = info->tmem_even;
   }
   else
   {
      info->tmem_even.data = NULL;
      info->tmem_even.size = 0;
      info->tmem_odd = info->tmem_even;
      info->data.size = 0;
      info->data.data = mem_get_pointer_and_size(
            core_system_memory(core_system_instance()), info->address, &info->data.size);
   }

   info->width = tex->texImage0.width + 1;
   info->height = tex->texImage0.height + 1;
   info->block_width = texture_format_block_width(info->format);
   info->block_height = texture_format_block_height(info->format);
   info->expanded_width = common_align_up_u32(info->width, info->block_width);
   info->expanded_height = common_align_up_u32(info->height, info->block_height);
   info->size = texture_format_size(info->expanded_width, info->expanded_height, info->format);
   info->palette_size = texture_format_is_indexed(info->format) ?
         texture_format_palette_size(info->format) :
         0;

   info->valid = false;
   if (info->data.size < info->size)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Trying to use an invalid texture address %#010x", info->address);
   else if (info->palette_size && info->tlut.size < info->palette_size)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Trying to use an invalid TLUT address %#010x", info->address);
   else
      info->valid = true;

   /* GPUs don't like a mipmap count that takes more than one 1x1 level: 64x64 with 7 of them would
    * be 32x32, 16x16, 8x8, 4x4, 2x2, 1x1, 0x0, so it is 6 at most there */
   info->has_mipmaps = tex->texMode0.mipmap_filter != MIP_MODE_NONE;
   info->mip_count = 0;
   if (info->has_mipmaps)
   {
      raw_mip_count = (tex->texMode1.max_lod + 0xf) / 0x10;
      most_mips = common_int_log2(MAX(info->width, info->height));
      info->mip_count = MIN(most_mips, raw_mip_count);
   }
}

/* The palette's entries a paletted texture uses, from the lowest to the highest; those alone are
 * hashed for its name */
static void used_palette(const struct texture_info *info, u32 *first, u32 *count)
{
   const u8 *data = info->data.data;
   u32 low = 0xffff;
   u32 high = 0;
   u32 i;

   *first = 0;
   *count = 0;
   switch (info->palette_size)
   {
      case 16 * 2:
         for (i = 0; i < info->size; i++)
         {
            const u32 low_nibble = data[i] & 0xf;
            const u32 high_nibble = data[i] >> 4;
            low = MIN(low, MIN(low_nibble, high_nibble));
            high = MAX(high, MAX(low_nibble, high_nibble));
         }
         break;
      case 256 * 2:
         for (i = 0; i < info->size; i++)
         {
            low = MIN(low, data[i]);
            high = MAX(high, data[i]);
         }
         break;
      case 16384 * 2:
         /* only the texel's first byte is looked at: texture packs name theirs by it */
         for (i = 0; i < info->size; i += 2)
         {
            const u32 texel = (data[i] << 8) & 0x3fff;
            low = MIN(low, texel);
            high = MAX(high, texel);
         }
         break;
      default:
         return;
   }
   *first = low;
   *count = high + 1 - low;
}

void texture_info_name(const struct texture_info *info, struct texture_name *name)
{
   u32 tlut_first;
   u32 tlut_count;

   name->base[0] = name->texture[0] = name->tlut[0] = name->format[0] = '\0';
   if (!info->valid)
      return;

   used_palette(info, &tlut_first, &tlut_count);
   snprintf(name->base, sizeof(name->base), TEXTURE_NAME_PREFIX "%ux%u%s", info->width,
         info->height, info->has_mipmaps ? "_m" : "");
   snprintf(name->texture, sizeof(name->texture), "%016" PRIx64,
         (uint64_t)xxh64(info->data.data, info->size, 0));
   if (tlut_count)
      snprintf(name->tlut, sizeof(name->tlut), "_%016" PRIx64,
            (uint64_t)xxh64(info->tlut.data + 2 * tlut_first, 2 * tlut_count, 0));
   snprintf(name->format, sizeof(name->format), "%u", info->format & 0xf);
}

void texture_name_join(const struct texture_name *name, char *out, size_t size)
{
   if (name->base[0])
      snprintf(out, size, "%s_%s%s_%s", name->base, name->texture, name->tlut, name->format);
   else
      out[0] = '\0';
}

void texture_info_full_name(const struct texture_info *info, char *out, size_t size)
{
   struct texture_name name;
   texture_info_name(info, &name);
   texture_name_join(&name, out, size);
}

/* The mip of mip->level, taken off the front of what is left where it is */
static void take_mip(struct texture_mip *mip, const struct texture_info *info)
{
   struct tex_bytes *rest = &mip->rest[info->from_tmem ? mip->level & 1 : 0];

   mip->width = MAX(info->width >> mip->level, 1u);
   mip->height = MAX(info->height >> mip->level, 1u);
   mip->expanded_width = common_align_up_u32(mip->width, info->block_width);
   mip->expanded_height = common_align_up_u32(mip->height, info->block_height);
   mip->size = texture_format_size(mip->expanded_width, mip->expanded_height, info->format);
   mip->data = rest->data;
   mip->valid = rest->size >= mip->size;
   *rest = tex_bytes_skip(*rest, mip->size);
}

void texture_mip_first(struct texture_mip *mip, const struct texture_info *info)
{
   if (info->from_tmem)
   {
      mip->rest[0] = tex_bytes_skip(info->tmem_even, info->size);
      mip->rest[1] = info->tmem_odd;
   }
   else
   {
      mip->rest[0] = tex_bytes_skip(info->data, info->size);
      mip->rest[1] = mip->rest[0];
   }
   mip->level = 1;
   take_mip(mip, info);
}

void texture_mip_next(struct texture_mip *mip, const struct texture_info *info)
{
   mip->level++;
   take_mip(mip, info);
}
