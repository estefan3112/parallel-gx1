/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/TextureEncoder.h"

#include <retro_inline.h>
#include <string.h>

#include "Common/Inline.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/LookUpTables.h"
#include "VideoCommon/TextureConversionShader.h"

/* What a copy is made from. Of the depth, red is the upper byte and blue the lower one. */
enum source_kind
{
   SOURCE_RGBA6,
   SOURCE_RGB8,
   SOURCE_Z24
};

struct texel
{
   u32 r;
   u32 g;
   u32 b;
   u32 a;
};

struct encoder
{
   u8 *dst;
   u32 stride;
   u32 blocks_per_row;
   u32 num_rows;
   const u8 *src;
   bool intensity;
};

/* The texel at src; scaled down it is the box of it and the ones after, below and beside */
static DOLPHIN_FORCE_INLINE struct texel read_texel(const u8 *src, enum source_kind kind, bool half)
{
   struct texel texel;
   u32 pixel[4];
   int i;

   if (kind != SOURCE_RGBA6)
   {
      texel.a = 0xff;
      if (!half)
      {
         texel.r = src[2];
         texel.g = src[1];
         texel.b = src[0];
         return texel;
      }
      texel.r = (src[2] + src[5] + src[SW_EFB_STRIDE + 2] + src[SW_EFB_STRIDE + 5]) >> 2;
      texel.g = (src[1] + src[4] + src[SW_EFB_STRIDE + 1] + src[SW_EFB_STRIDE + 4]) >> 2;
      texel.b = (src[0] + src[3] + src[SW_EFB_STRIDE] + src[SW_EFB_STRIDE + 3]) >> 2;
      return texel;
   }

   memcpy(&pixel[0], src, sizeof(u32));
   if (!half)
   {
      texel.r = Convert6To8((pixel[0] >> 18) & 0x3f);
      texel.g = Convert6To8((pixel[0] >> 12) & 0x3f);
      texel.b = Convert6To8((pixel[0] >> 6) & 0x3f);
      texel.a = Convert6To8(pixel[0] & 0x3f);
      return texel;
   }
   memcpy(&pixel[1], src + SW_EFB_PIXEL, sizeof(u32));
   memcpy(&pixel[2], src + SW_EFB_STRIDE, sizeof(u32));
   memcpy(&pixel[3], src + SW_EFB_STRIDE + SW_EFB_PIXEL, sizeof(u32));
   memset(&texel, 0, sizeof(texel));
   for (i = 0; i < 4; i++)
   {
      texel.r += (pixel[i] >> 18) & 0x3f;
      texel.g += (pixel[i] >> 12) & 0x3f;
      texel.b += (pixel[i] >> 6) & 0x3f;
      texel.a += pixel[i] & 0x3f;
   }
   /* the sum of four is of eight bits, but for the lowest two of a full one */
   texel.r += texel.r >> 6;
   texel.g += texel.g >> 6;
   texel.b += texel.b >> 6;
   texel.a += texel.a >> 6;
   return texel;
}

static INLINE void store_be16(u8 *dst, u32 value)
{
   dst[0] = (u8)(value >> 8);
   dst[1] = (u8)value;
}

/* A texel, the index'th of its block, where a format has it */
static DOLPHIN_FORCE_INLINE void write_texel(
      u8 *block, u32 index, EFBCopyFormat format, struct texel texel)
{
   u8 *const pair = &block[index * 2];
   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         if (index & 1)
            block[index >> 1] |= (u8)(texel.r >> 4);
         else
            block[index >> 1] = (u8)(texel.r & 0xf0);
         break;
      case EFB_COPY_FORMAT_RA4:
         block[index] = (u8)((texel.a & 0xf0) | texel.r >> 4);
         break;
      case EFB_COPY_FORMAT_RA8:
         pair[0] = (u8)texel.a;
         pair[1] = (u8)texel.r;
         break;
      case EFB_COPY_FORMAT_RGB565:
         store_be16(pair, (texel.r >> 3) << 11 | (texel.g >> 2) << 5 | texel.b >> 3);
         break;
      case EFB_COPY_FORMAT_RGB5A3:
         if (texel.a >= 224)
            store_be16(pair, 0x8000 | (texel.r >> 3) << 10 | (texel.g >> 3) << 5 | texel.b >> 3);
         else
            store_be16(pair,
                  (texel.a >> 5) << 12 | (texel.r >> 4) << 8 | (texel.g >> 4) << 4 | texel.b >> 4);
         break;
      case EFB_COPY_FORMAT_RGBA8:
         pair[0] = (u8)texel.a;
         pair[1] = (u8)texel.r;
         pair[32] = (u8)texel.g;
         pair[33] = (u8)texel.b;
         break;
      case EFB_COPY_FORMAT_A8:
         block[index] = (u8)texel.a;
         break;
      case EFB_COPY_FORMAT_G8:
         block[index] = (u8)texel.g;
         break;
      case EFB_COPY_FORMAT_B8:
         block[index] = (u8)texel.b;
         break;
      /* FIXME: are these two the wrong way around? */
      case EFB_COPY_FORMAT_RG8:
         pair[0] = (u8)texel.g;
         pair[1] = (u8)texel.r;
         break;
      case EFB_COPY_FORMAT_GB8:
         pair[0] = (u8)texel.b;
         pair[1] = (u8)texel.g;
         break;
      default:
         /* EFB_COPY_FORMAT_R8 */
         block[index] = (u8)texel.r;
         break;
   }
}

/* kind, half and format are constants in each caller, for a loop of its own */
static DOLPHIN_FORCE_INLINE void encode_format(
      const struct encoder *encoder, enum source_kind kind, bool half, EFBCopyFormat format)
{
   const bool is_r4 = format == EFB_COPY_FORMAT_R4;
   const bool is_wide = format == EFB_COPY_FORMAT_RA8 || format == EFB_COPY_FORMAT_RGB565
         || format == EFB_COPY_FORMAT_RGB5A3 || format == EFB_COPY_FORMAT_RGBA8
         || format == EFB_COPY_FORMAT_RG8 || format == EFB_COPY_FORMAT_GB8;
   const u32 block_width = is_wide ? 4 : 8;
   const u32 block_height = is_r4 ? 8 : 4;
   const u32 block_size = format == EFB_COPY_FORMAT_RGBA8 ? 64 : 32;
   const u32 pixel = SW_EFB_PIXEL << half;
   const u32 row = SW_EFB_STRIDE << half;
   const bool intensity = encoder->intensity
         && (is_r4 || format == EFB_COPY_FORMAT_R8 || format == EFB_COPY_FORMAT_RA4
               || format == EFB_COPY_FORMAT_RA8);
   u32 row_index, i, s, t;

   for (row_index = 0; row_index < encoder->num_rows; row_index++)
   {
      u8 *block = encoder->dst + row_index * encoder->stride;
      const u8 *src = encoder->src + row_index * block_height * row;
      for (i = 0; i < encoder->blocks_per_row; i++)
      {
         for (t = 0; t < block_height; t++)
         {
            for (s = 0; s < block_width; s++)
            {
               struct texel texel = read_texel(src + t * row + s * pixel, kind, half);
               if (intensity)
                  texel.r = (4096 + 66 * texel.r + 129 * texel.g + 25 * texel.b) >> 8;
               write_texel(block, t * block_width + s, format, texel);
            }
         }
         block += block_size;
         src += block_width * pixel;
      }
   }
}

static DOLPHIN_FORCE_INLINE void encode_source(
      const struct encoder *encoder, enum source_kind kind, bool half, EFBCopyFormat format)
{
   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_R4);
         return;
      case EFB_COPY_FORMAT_R8_0X1:
      case EFB_COPY_FORMAT_R8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_R8);
         return;
      case EFB_COPY_FORMAT_RGBA8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGBA8);
         return;
      case EFB_COPY_FORMAT_G8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_G8);
         return;
      case EFB_COPY_FORMAT_B8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_B8);
         return;
      case EFB_COPY_FORMAT_RG8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RG8);
         return;
      case EFB_COPY_FORMAT_GB8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_GB8);
         return;
      default:
         break;
   }
   /* FIXME: RA8 of the depth? */
   if (kind != SOURCE_Z24)
   {
      switch (format)
      {
         case EFB_COPY_FORMAT_RA4:
            encode_format(encoder, kind, half, EFB_COPY_FORMAT_RA4);
            return;
         case EFB_COPY_FORMAT_RA8:
            encode_format(encoder, kind, half, EFB_COPY_FORMAT_RA8);
            return;
         case EFB_COPY_FORMAT_RGB565:
            encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGB565);
            return;
         case EFB_COPY_FORMAT_RGB5A3:
            encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGB5A3);
            return;
         case EFB_COPY_FORMAT_A8:
            encode_format(encoder, kind, half, EFB_COPY_FORMAT_A8);
            return;
         default:
            break;
      }
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Unknown texture copy format: %u\n", (unsigned)format);
}

void sw_texture_encoder_encode(struct gfx_staging_texture *dst,
      const struct efb_copy_params *params, u32 bytes_per_row, u32 num_rows, u32 memory_stride,
      const struct gfx_rect *src_rect, bool scale_by_half, float y_scale, float gamma)
{
   const EFBCopyFormat format = params->copy_format;
   struct encoder encoder;

   /* It is as the memory is, which is less than the texture's own rows are apart */
   dst->map_stride = memory_stride;
   encoder.dst = (u8 *)dst->map_pointer;
   if (format == EFB_COPY_FORMAT_XFB)
   {
      sw_efb_encode_xfb(encoder.dst, memory_stride, num_rows, src_rect, y_scale, gamma);
      return;
   }

   encoder.stride = memory_stride;
   encoder.blocks_per_row = bytes_per_row / (format == EFB_COPY_FORMAT_RGBA8 ? 64 : 32);
   encoder.num_rows = num_rows;
   encoder.src = sw_efb_pixels(src_rect->left, src_rect->top, params->depth);
   encoder.intensity = params->yuv && params->efb_format != PIXEL_FORMAT_Z24;
   switch (params->efb_format)
   {
      case PIXEL_FORMAT_RGBA6_Z24:
         if (scale_by_half)
            encode_source(&encoder, SOURCE_RGBA6, true, format);
         else
            encode_source(&encoder, SOURCE_RGBA6, false, format);
         break;
      case PIXEL_FORMAT_RGB8_Z24:
      case PIXEL_FORMAT_RGB565_Z16:
         if (scale_by_half)
            encode_source(&encoder, SOURCE_RGB8, true, format);
         else
            encode_source(&encoder, SOURCE_RGB8, false, format);
         break;
      case PIXEL_FORMAT_Z24:
         encode_source(&encoder, SOURCE_Z24, scale_by_half, format);
         break;
      default:
         break;
   }
}
