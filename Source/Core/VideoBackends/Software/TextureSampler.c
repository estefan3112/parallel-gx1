/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/TextureSampler.h"

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/TextureDecoder.h"

/* A level of a texture, to read texels from */
struct sampled_level
{
   struct tex_bytes data;
   struct tex_bytes data_odd; /* RGBA8's green and blue in texture memory */
   struct tex_bytes tlut;
   TextureFormat format;
   TLUTFormat tlut_format;
   int last_column;
   bool rgba8_tmem;
};

/* Every wrap goes by the size's bits, which is right for the powers of two the hardware wants, and
 * what it does with others too. The value there is no mode for clamps. */
static INLINE int wrap_coord(int coord, WrapMode mode, int size)
{
   switch (mode)
   {
      case WRAP_MODE_MIRROR:
         if (coord & size)
            coord = ~coord;
         return coord & (size - 1);
      case WRAP_MODE_REPEAT:
         return coord & (size - 1);
      default:
         return sw_clamp_s32(coord, 0, size - 1);
   }
}

static INLINE void read_texel(u8 *out, const struct sampled_level *level, int s, int t)
{
   if (level->rgba8_tmem)
      texture_decode_texel_rgba8_tmem(out, level->data, level->data_odd, s, t, level->last_column);
   else
      texture_decode_texel(out, level->data, s, t, level->last_column, level->format, level->tlut,
            level->tlut_format);
}

static INLINE void add_texel(u32 sum[4], const u8 *texel, u32 weight)
{
   int i;
   for (i = 0; i < 4; i++)
      sum[i] += texel[i] * weight;
}

static void sample_level(s32 s, s32 t, u32 mip, bool linear, u32 texmap, u8 *sample)
{
   const TexUnit *const unit = tex_unit(&bpmem.tex, texmap);
   const TexMode0 mode = unit->texMode0;
   const TextureFormat format = unit->texImage0.format;
   int last_row = unit->texImage0.height;
   struct sampled_level level;
   int s0, t0;

   level.format = format;
   level.tlut_format = unit->texTlut.tlut_format;
   level.tlut = texture_memory_at(unit->texTlut.tmem_offset << 9);
   level.last_column = unit->texImage0.width;
   level.rgba8_tmem = format == TEXTURE_FORMAT_RGBA8 && unit->texImage1.cache_manually_managed;
   if (unit->texImage1.cache_manually_managed)
   {
      level.data = texture_memory_at(unit->texImage1.tmem_even * TMEM_LINE_SIZE);
      if (level.rgba8_tmem)
         level.data_odd = texture_memory_at(unit->texImage2.tmem_odd * TMEM_LINE_SIZE);
   }
   else
      level.data.data = mem_get_pointer_and_size(core_system_memory(core_system_instance()),
            unit->texImage3.image_base << 5, &level.data.size);

   if (mip)
   {
      const int block_width = texture_format_block_width(format);
      const int block_height = texture_format_block_height(format);
      const int nibbles = texture_format_texel_nibbles(format);
      int width = level.last_column + 1;
      int height = last_row + 1;
      u32 i;
      level.last_column >>= mip;
      last_row >>= mip;
      s >>= mip;
      t >>= mip;
      /* the levels before it */
      for (i = 0; i < mip; i++)
      {
         width = MAX(width, block_width);
         height = MAX(height, block_height);
         level.data = tex_bytes_skip(level.data, (u32)(width * height * nibbles) >> 1);
         width >>= 1;
         height >>= 1;
      }
   }

   if (linear)
   {
      /* from the middle of a texel to that of the next */
      s -= 64;
      t -= 64;
   }
   s0 = wrap_coord(s >> 7, mode.wrap_s, level.last_column + 1);
   t0 = wrap_coord(t >> 7, mode.wrap_t, last_row + 1);
   if (linear)
   {
      const int s1 = wrap_coord((s >> 7) + 1, mode.wrap_s, level.last_column + 1);
      const int t1 = wrap_coord((t >> 7) + 1, mode.wrap_t, last_row + 1);
      const u32 s_weight = s & 0x7f;
      const u32 t_weight = t & 0x7f;
      u32 sum[4] = {0, 0, 0, 0};
      u8 texel[4];
      int i;
      read_texel(texel, &level, s0, t0);
      add_texel(sum, texel, (128 - s_weight) * (128 - t_weight));
      read_texel(texel, &level, s1, t0);
      add_texel(sum, texel, s_weight * (128 - t_weight));
      read_texel(texel, &level, s0, t1);
      add_texel(sum, texel, (128 - s_weight) * t_weight);
      read_texel(texel, &level, s1, t1);
      add_texel(sum, texel, s_weight * t_weight);
      for (i = 0; i < 4; i++)
         sample[i] = (u8)(sum[i] >> 14);
   }
   else
      read_texel(sample, &level, s0, t0);
}

void sw_sample_texture(s32 s, s32 t, s32 lod, bool linear, u32 texmap, u8 *sample)
{
   const MipMode filter = tex_unit(&bpmem.tex, texmap)->texMode0.mipmap_filter;
   const u32 fraction = lod & 0xf;
   u32 mip = 0;

   if (lod > 0 && filter != MIP_MODE_NONE)
   {
      mip = (u32)lod >> 4;
      if (fraction && filter == MIP_MODE_LINEAR)
      {
         u32 sum[4] = {0, 0, 0, 0};
         u8 texel[4];
         int i;
         sample_level(s, t, mip, linear, texmap, texel);
         add_texel(sum, texel, 16 - fraction);
         sample_level(s, t, mip + 1, linear, texmap, texel);
         add_texel(sum, texel, fraction);
         for (i = 0; i < 4; i++)
            sample[i] = (u8)(sum[i] >> 4);
         return;
      }
      /* to the nearest */
      if (filter == MIP_MODE_POINT && fraction >= 8)
         mip++;
   }
   sample_level(s, t, mip, linear, texmap, sample);
}
