/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureDecoder.h"

#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#include "VideoCommon/LookUpTables.h"
#include "VideoCommon/TextureDecoderVector.h"
#include "VideoCommon/sfont.inc"

#if defined(_M_X86_64) && !defined(TEXTURE_DECODER_PLAIN)
#include <tmmintrin.h>
#endif

#if defined(__GNUC__)
u8 s_tex_mem[TMEM_SIZE] __attribute__((aligned(16)));
#else
__declspec(align(16)) u8 s_tex_mem[TMEM_SIZE];
#endif

static bool s_overlay_enable = false;
static bool s_overlay_center = false;

void texture_decoder_set_overlay(bool enable, bool center)
{
   s_overlay_enable = enable;
   s_overlay_center = center;
}

static void draw_overlay(u8 *dst, int width, int height, TextureFormat format)
{
   const int w = width < 40 ? width : 40;
   const int h = height < 10 ? height : 10;
   const char *name = texture_format_name(format);
   u32 *const texels = (u32 *)dst;
   int left = s_overlay_center ? (width - w) >> 1 : 0;
   const int top = s_overlay_center ? (height - h) >> 1 : 0;

   for (; *name; name++)
   {
      const unsigned char *glyph = sfont_raw[sfont_map[(u8)*name]]; /* each char is up to 9x10 */
      int glyph_width = 0;
      int x, y;

      while (glyph_width < 9 && glyph[glyph_width] != 0x78)
         glyph_width++;
      for (y = 0; y < 10; y++)
      {
         if (y + top < height)
         {
            for (x = 0; x < glyph_width && x + left < width; x++)
               texels[(y + top) * width + x + left] = glyph[x] ? 0xFFFFFFFF : 0xFF000000;
         }
         glyph += 9;
      }
      left += glyph_width;
   }
}

/* ---- Eight texels at a time: their red and green, and blue and alpha, a lane a texel ---- */

struct tex_texels
{
   tex_vec rg;
   tex_vec ba;
};

static INLINE tex_vec texels_lo(struct tex_texels t)
{
   return tv_ziplo16(t.rg, t.ba);
}

static INLINE tex_vec texels_hi(struct tex_texels t)
{
   return tv_ziphi16(t.rg, t.ba);
}

static INLINE tex_vec swap_bytes(tex_vec v)
{
   return tv_or(tv_shl16(v, 8), tv_shr16(v, 8));
}

/* Alpha in the low byte, intensity in the high one */
static INLINE struct tex_texels texels_ia8(tex_vec v)
{
   const tex_vec i = tv_shr16(v, 8);
   struct tex_texels t;
   t.rg = tv_or(i, tv_andnot(v, tv_splat16(0x00ff)));
   t.ba = tv_or(i, tv_shl16(v, 8));
   return t;
}

/* Of the console's order, as the next */
static INLINE struct tex_texels texels_rgb565(tex_vec big_endian)
{
   const tex_vec v = swap_bytes(big_endian);
   struct tex_texels t;
   t.rg = tv_or(tv_or(tv_and(tv_shr16(v, 8), tv_splat16(0x00f8)), tv_shr16(v, 13)),
         tv_or(tv_and(tv_shl16(v, 5), tv_splat16(0xfc00)),
               tv_and(tv_shr16(v, 1), tv_splat16(0x0300))));
   t.ba = tv_or(tv_or(tv_and(tv_shl16(v, 3), tv_splat16(0x00f8)),
                      tv_and(tv_shr16(v, 2), tv_splat16(0x0007))),
         tv_splat16(0xff00));
   return t;
}

/* The top bit tells RGB555 from RGB4A3: both are made, and one kept */
static INLINE struct tex_texels texels_rgb5a3(tex_vec big_endian)
{
   const tex_vec v = swap_bytes(big_endian);
   const tex_vec opaque = tv_sign16(v);
   const tex_vec nibble = tv_splat16(0x000f);
   const tex_vec top5 = tv_splat16(0x00f8);
   const tex_vec low3 = tv_splat16(0x0007);
   struct tex_texels t;
   tex_vec rg5, ba5, rg4, ba4, a;

   rg5 = tv_or(tv_or(tv_and(tv_shr16(v, 7), top5), tv_and(tv_shr16(v, 12), low3)),
         tv_shl16(tv_or(tv_and(tv_shr16(v, 2), top5), tv_and(tv_shr16(v, 7), low3)), 8));
   ba5 = tv_or(
         tv_or(tv_and(tv_shl16(v, 3), top5), tv_and(tv_shr16(v, 2), low3)), tv_splat16(0xff00));

   /* the nibbles side by side as 0x0g0r and 0x000b, then each twice */
   rg4 = tv_or(tv_and(tv_shr16(v, 8), nibble), tv_and(tv_shl16(v, 4), tv_splat16(0x0f00)));
   rg4 = tv_or(rg4, tv_shl16(rg4, 4));
   a = tv_and(tv_shr16(v, 12), low3);
   a = tv_or(tv_or(tv_shl16(a, 5), tv_shl16(a, 2)), tv_shr16(a, 1));
   ba4 = tv_and(v, nibble);
   ba4 = tv_or(tv_or(ba4, tv_shl16(ba4, 4)), tv_shl16(a, 8));

   t.rg = tv_or(tv_and(rg5, opaque), tv_andnot(rg4, opaque));
   t.ba = tv_or(tv_and(ba5, opaque), tv_andnot(ba4, opaque));
   return t;
}

static INLINE struct tex_texels texels_rgba8(tex_vec ar, tex_vec gb)
{
   struct tex_texels t;
   t.rg = tv_or(tv_shr16(ar, 8), tv_shl16(gb, 8));
   t.ba = tv_or(tv_shr16(gb, 8), tv_shl16(ar, 8));
   return t;
}

/* A palette's entries, by its format */
static INLINE struct tex_texels texels_tlut(tex_vec v, TLUTFormat format)
{
   switch (format)
   {
      case TLUT_FORMAT_IA8:
         return texels_ia8(v);
      case TLUT_FORMAT_RGB565:
         return texels_rgb565(v);
      default:
         break;
   }
   return texels_rgb5a3(v);
}

/* ---- The formats, a block at a time ---- */

typedef struct tex_texels (*texels_fn)(tex_vec v);

/* A block of 4 by 4 texels of 16 bits */
static INLINE void block_16bit(u32 *dst, int width, const u8 *src, texels_fn texels)
{
   int row;
   for (row = 0; row < 4; row += 2)
   {
      const struct tex_texels t = texels(tv_load(src + 8 * row));
      tv_store(dst + row * width, texels_lo(t));
      tv_store(dst + (row + 1) * width, texels_hi(t));
   }
}

/* Eight texels whose bytes are l, l, l and a each */
static INLINE void store_la(u32 *dst, tex_vec ll, tex_vec la)
{
   tv_store(dst, tv_ziplo16(ll, la));
   tv_store(dst + 4, tv_ziphi16(ll, la));
}

static INLINE void block_i4(u32 *dst, int width, const u8 *src)
{
   const tex_vec nibbles = tv_splat16(0x0f0f);
   int row;
   for (row = 0; row < 8; row += 4)
   {
      const tex_vec v = tv_load(src + 4 * row);
      const tex_vec hi = tv_and(tv_shr16(v, 4), nibbles);
      const tex_vec lo = tv_and(v, nibbles);
      const tex_vec hh = tv_or(hi, tv_shl16(hi, 4));
      const tex_vec ll = tv_or(lo, tv_shl16(lo, 4));
      const tex_vec first = tv_ziplo8(hh, ll);
      const tex_vec second = tv_ziphi8(hh, ll);
      tex_vec twice;
      twice = tv_ziplo8(first, first);
      store_la(dst + row * width, twice, twice);
      twice = tv_ziphi8(first, first);
      store_la(dst + (row + 1) * width, twice, twice);
      twice = tv_ziplo8(second, second);
      store_la(dst + (row + 2) * width, twice, twice);
      twice = tv_ziphi8(second, second);
      store_la(dst + (row + 3) * width, twice, twice);
   }
}

static INLINE void block_i8(u32 *dst, int width, const u8 *src)
{
   int row;
   for (row = 0; row < 4; row += 2)
   {
      const tex_vec v = tv_load(src + 8 * row);
      const tex_vec first = tv_ziplo8(v, v);
      const tex_vec second = tv_ziphi8(v, v);
      store_la(dst + row * width, first, first);
      store_la(dst + (row + 1) * width, second, second);
   }
}

static INLINE void block_ia4(u32 *dst, int width, const u8 *src)
{
   const tex_vec nibbles = tv_splat16(0x0f0f);
   int row;
   for (row = 0; row < 4; row += 2)
   {
      const tex_vec v = tv_load(src + 8 * row);
      const tex_vec a = tv_and(tv_shr16(v, 4), nibbles);
      const tex_vec l = tv_and(v, nibbles);
      const tex_vec aa = tv_or(a, tv_shl16(a, 4));
      const tex_vec ll = tv_or(l, tv_shl16(l, 4));
      store_la(dst + row * width, tv_ziplo8(ll, ll), tv_ziplo8(ll, aa));
      store_la(dst + (row + 1) * width, tv_ziphi8(ll, ll), tv_ziphi8(ll, aa));
   }
}

static INLINE void block_rgba8(u32 *dst, int width, const u8 *ar, const u8 *gb)
{
   int row;
   for (row = 0; row < 4; row += 2)
   {
      const struct tex_texels t = texels_rgba8(tv_load(ar + 8 * row), tv_load(gb + 8 * row));
      tv_store(dst + row * width, texels_lo(t));
      tv_store(dst + (row + 1) * width, texels_hi(t));
   }
}

#if defined(_M_X86_64) && !defined(TEXTURE_DECODER_PLAIN)
#if defined(__GNUC__) && !defined(__SSSE3__)
#define TEX_TARGET_SSSE3 __attribute__((target("ssse3")))
#else
#define TEX_TARGET_SSSE3
#endif

/* RGBA8 in two shuffles, where the CPU has them: size bytes from a block to the next */
TEX_TARGET_SSSE3 static void decode_rgba8_ssse3(
      u32 *dst, const u8 *src_ar, const u8 *src_gb, int width, int height, size_t size)
{
   const __m128i order = _mm_set_epi8(12, 15, 13, 14, 8, 11, 9, 10, 4, 7, 5, 6, 0, 3, 1, 2);
   int x, y, row;
   for (y = 0; y < height; y += 4)
   {
      for (x = 0; x < width; x += 4)
      {
         u32 *at = dst + y * width + x;
         for (row = 0; row < 4; row += 2)
         {
            const __m128i ar = _mm_loadu_si128((const __m128i *)(src_ar + 8 * row));
            const __m128i gb = _mm_loadu_si128((const __m128i *)(src_gb + 8 * row));
            tv_store(at, _mm_shuffle_epi8(_mm_unpacklo_epi8(ar, gb), order));
            tv_store(at + width, _mm_shuffle_epi8(_mm_unpackhi_epi8(ar, gb), order));
            at += 2 * width;
         }
         src_ar += size;
         src_gb += size;
      }
   }
}
#define TEX_HAVE_SSSE3() (cpu_info.bSSSE3)
#else
#define TEX_HAVE_SSSE3() 0
#define decode_rgba8_ssse3(dst, src_ar, src_gb, width, height, size) ((void)0)
#endif

/* An RGBA8 texture whose banks are apart, size bytes from a block's to the next one's */
static void decode_rgba8(
      u32 *dst, const u8 *src_ar, const u8 *src_gb, int width, int height, size_t size)
{
   int x, y;
   if (TEX_HAVE_SSSE3())
   {
      decode_rgba8_ssse3(dst, src_ar, src_gb, width, height, size);
      return;
   }
   for (y = 0; y < height; y += 4)
   {
      for (x = 0; x < width; x += 4)
      {
         block_rgba8(dst + y * width + x, width, src_ar, src_gb);
         src_ar += size;
         src_gb += size;
      }
   }
}

/* The four colours of a block of 4 by 4: pair is its two as RGBA8 (in the low half), wide the
 * same a lane a channel. Note: GCN decodes differently from PC so we can't use native support. */
static INLINE void cmpr_block(u32 *dst, int width, const u8 *src, tex_vec pair, tex_vec wide)
{
   const u16 c1 = (u16)((src[0] << 8) | src[1]);
   const u16 c2 = (u16)((src[2] << 8) | src[3]);
   const tex_vec sum = tv_add16(wide, tv_swap64(wide));
   tex_vec blend;
   u32 colors[4];
   int y;

   if (c1 > c2)
   {
      /* 5/8 of one and 3/8 of the other, which is close to 2/3 and 1/3 */
      blend = tv_shr16(tv_add16(tv_add16(sum, tv_shl16(sum, 1)), tv_shl16(wide, 1)), 3);
      tv_store(colors, tv_ziplo64(pair, tv_narrow(blend)));
   }
   else
   {
      /* The average of both, the last colour the same but transparent. This differs from DXT1
       * where it is transparent black. */
      blend = tv_shr16(sum, 1);
      tv_store(colors, tv_ziplo64(pair, tv_narrow(blend)));
      colors[3] &= 0x00FFFFFF;
   }

   for (y = 0; y < 4; y++)
   {
      const unsigned row = src[4 + y];
      dst[0] = colors[row >> 6];
      dst[1] = colors[(row >> 4) & 3];
      dst[2] = colors[(row >> 2) & 3];
      dst[3] = colors[row & 3];
      dst += width;
   }
}

/* Four of them, one of the console's blocks */
static INLINE void block_cmpr(u32 *dst, int width, const u8 *src)
{
   const tex_vec zero = tv_splat16(0);
   const tex_vec top = tv_load(src);
   const tex_vec bottom = tv_load(src + 16);
   const struct tex_texels t = texels_rgb565(
         tv_ziplo32(tv_ziplo32(top, bottom), tv_ziphi32(top, bottom)));
   const tex_vec lo = texels_lo(t);
   const tex_vec hi = texels_hi(t);

   cmpr_block(dst, width, src, lo, tv_ziplo8(lo, zero));
   cmpr_block(dst + 4, width, src + 8, tv_swap64(lo), tv_ziphi8(lo, zero));
   dst += 4 * width;
   cmpr_block(dst, width, src + 16, hi, tv_ziplo8(hi, zero));
   cmpr_block(dst + 4, width, src + 24, tv_swap64(hi), tv_ziphi8(hi, zero));
}

/* The blocks of a texture, block_w by block_h texels and size bytes each: at is where one goes */
#define FOR_EACH_BLOCK(block_w, block_h, size, decode)                                             \
   for (y = 0; y < height; y += (block_h))                                                         \
   {                                                                                               \
      u32 *at = dst + y * width;                                                                   \
      for (x = 0; x < width; x += (block_w))                                                       \
      {                                                                                            \
         decode;                                                                                   \
         at += (block_w);                                                                          \
         src += (size);                                                                            \
      }                                                                                            \
   }

/* count entries of a palette as RGBA8 */
static void decode_palette(u32 *out, const u8 *tlut, int count, TLUTFormat format)
{
   int i;
   if (format > TLUT_FORMAT_RGB5A3)
   {
      memset(out, 0, (size_t)count * sizeof(*out));
      return;
   }
   for (i = 0; i < count; i += 8)
   {
      const struct tex_texels t = texels_tlut(tv_load(tlut + 2 * i), format);
      tv_store(out + i, texels_lo(t));
      tv_store(out + i + 4, texels_hi(t));
   }
}

static INLINE void block_c4(u32 *dst, int width, const u8 *src, const u32 *palette)
{
   int row, i;
   for (row = 0; row < 8; row++)
   {
      for (i = 0; i < 4; i++)
      {
         dst[2 * i] = palette[src[i] >> 4];
         dst[2 * i + 1] = palette[src[i] & 0xf];
      }
      src += 4;
      dst += width;
   }
}

static INLINE void block_c8(u32 *dst, int width, const u8 *src, const u32 *palette)
{
   int row, i;
   for (row = 0; row < 4; row++)
   {
      for (i = 0; i < 8; i++)
         dst[i] = palette[src[i]];
      src += 8;
      dst += width;
   }
}

/* The palette is too large to decode it all: its entries are gathered, eight at a time */
static INLINE void block_c14x2(
      u32 *dst, int width, const u8 *src, const u8 *tlut, TLUTFormat format)
{
   int row, i;
   for (row = 0; row < 4; row += 2)
   {
      u16 entries[8];
      struct tex_texels t;
      for (i = 0; i < 8; i++)
      {
         const unsigned index = ((src[2 * i] & 0x3fu) << 8) | src[2 * i + 1];
         memcpy(&entries[i], tlut + 2 * index, sizeof(entries[i]));
      }
      t = texels_tlut(tv_load(entries), format);
      tv_store(dst + row * width, texels_lo(t));
      tv_store(dst + (row + 1) * width, texels_hi(t));
      src += 16;
   }
}

static void decode_blocks(u32 *dst, const u8 *src, int width, int height, TextureFormat format,
      const u8 *tlut, TLUTFormat tlut_format)
{
   u32 palette[256];
   int x, y;

   switch (format)
   {
      case TEXTURE_FORMAT_I4:
         FOR_EACH_BLOCK(8, 8, 32, block_i4(at, width, src));
         break;
      case TEXTURE_FORMAT_I8:
         FOR_EACH_BLOCK(8, 4, 32, block_i8(at, width, src));
         break;
      case TEXTURE_FORMAT_IA4:
         FOR_EACH_BLOCK(8, 4, 32, block_ia4(at, width, src));
         break;
      case TEXTURE_FORMAT_IA8:
         FOR_EACH_BLOCK(4, 4, 32, block_16bit(at, width, src, texels_ia8));
         break;
      case TEXTURE_FORMAT_RGB565:
         FOR_EACH_BLOCK(4, 4, 32, block_16bit(at, width, src, texels_rgb565));
         break;
      case TEXTURE_FORMAT_RGB5A3:
         FOR_EACH_BLOCK(4, 4, 32, block_16bit(at, width, src, texels_rgb5a3));
         break;
      case TEXTURE_FORMAT_RGBA8:
         decode_rgba8(dst, src, src + 32, width, height, 64);
         break;
      case TEXTURE_FORMAT_CMPR:
         FOR_EACH_BLOCK(8, 8, 32, block_cmpr(at, width, src));
         break;
      case TEXTURE_FORMAT_C4:
         decode_palette(palette, tlut, 16, tlut_format);
         FOR_EACH_BLOCK(8, 8, 32, block_c4(at, width, src, palette));
         break;
      case TEXTURE_FORMAT_C8:
         decode_palette(palette, tlut, 256, tlut_format);
         FOR_EACH_BLOCK(8, 4, 32, block_c8(at, width, src, palette));
         break;
      case TEXTURE_FORMAT_C14X2:
         switch (tlut_format)
         {
            case TLUT_FORMAT_IA8:
               FOR_EACH_BLOCK(4, 4, 32, block_c14x2(at, width, src, tlut, TLUT_FORMAT_IA8));
               break;
            case TLUT_FORMAT_RGB565:
               FOR_EACH_BLOCK(4, 4, 32, block_c14x2(at, width, src, tlut, TLUT_FORMAT_RGB565));
               break;
            case TLUT_FORMAT_RGB5A3:
               FOR_EACH_BLOCK(4, 4, 32, block_c14x2(at, width, src, tlut, TLUT_FORMAT_RGB5A3));
               break;
            default:
               memset(dst, 0, (size_t)width * (size_t)height * sizeof(*dst));
               break;
         }
         break;
      case TEXTURE_FORMAT_XFB:
         texture_decode_xfb((u8 *)dst, src, (u32)width, (u32)height, (u32)width * 2);
         break;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Invalid Texture Format %u! (texture_decode)", (unsigned)format);
         break;
   }
}

void texture_decode(u8 *dst, const u8 *src, int width, int height, TextureFormat format,
      const u8 *tlut, TLUTFormat tlut_format)
{
   decode_blocks((u32 *)dst, src, width, height, format, tlut, tlut_format);

   if (s_overlay_enable)
      draw_overlay(dst, width, height, format);
}

void texture_decode_rgba8_tmem(u8 *dst, const u8 *src_ar, const u8 *src_gb, int width, int height)
{
   decode_rgba8((u32 *)dst, src_ar, src_gb, width, height, 32);
}

static INLINE u32 clamp_channel(float v)
{
   const int i = (int)v;
   return (u32)(i < 0 ? 0 : i > 255 ? 255 : i);
}

/* We do the inverse BT.601 conversion for YCbCr to RGB
 * http://www.equasys.de/colorconversion.html#YCbCr-RGBColorFormatConversion
 * TODO: Use more precise numbers for this conversion (although on real hardware, the XFB isn't
 * in a real texture format, so does this conversion actually ever happen?)
 * What the chroma adds to a texel's luma: */
struct yuv_chroma
{
   float r_v, g_u, g_v, b_u;
};

static INLINE struct yuv_chroma yuv_chroma_of(int cb, int cr)
{
   const int u = cb - 128;
   const int v = cr - 128;
   struct yuv_chroma c;
   c.r_v = 1.596f * v;
   c.g_u = 0.392f * u;
   c.g_v = 0.813f * v;
   c.b_u = 2.017f * u;
   return c;
}

static INLINE u32 yuv_texel(int luma, const struct yuv_chroma *c)
{
   const float y = 1.164f * (luma - 16);
   return clamp_channel(y + c->r_v) | clamp_channel(y - c->g_u - c->g_v) << 8
         | clamp_channel(y + c->b_u) << 16 | 0xff000000u;
}

void texture_decode_xfb(u8 *dst, const u8 *src, u32 width, u32 height, u32 stride)
{
   u32 x, y;
   for (y = 0; y < height; y++)
   {
      const u8 *in = src + (size_t)y * stride;
      x = 0;
#ifdef TEXTURE_DECODER_FLOATS
      for (; x + 4 <= width; x += 4)
      {
         tex_floats luma, u, v;
         tf_load_yuv(in, &luma, &u, &v);
         luma = tf_mul(luma, tf_splat(1.164f));
         tv_store(dst,
               tf_texels(tf_add(luma, tf_mul(v, tf_splat(1.596f))),
                     tf_sub(tf_sub(luma, tf_mul(u, tf_splat(0.392f))), tf_mul(v, tf_splat(0.813f))),
                     tf_add(luma, tf_mul(u, tf_splat(2.017f)))));
         dst += 16;
         in += 8;
      }
#endif
      for (; x < width; x += 2)
      {
         /* one color sample (aka 2 RGB pixels) at a time */
         const struct yuv_chroma chroma = yuv_chroma_of(in[1], in[3]);
         const u32 first = yuv_texel(in[0], &chroma);
         const u32 second = yuv_texel(in[2], &chroma);
         memcpy(dst, &first, sizeof(first));
         memcpy(dst + 4, &second, sizeof(second));
         dst += 8;
         in += 4;
      }
   }
}

/* ---- A texel at a time ---- */

static u8 texel_read8(struct tex_bytes bytes, size_t offset)
{
   return offset < bytes.size ? bytes.data[offset] : 0;
}

/* As the console has it: the high byte first */
static u16 texel_read16(struct tex_bytes bytes, size_t offset)
{
   return (u16)((texel_read8(bytes, offset) << 8) | texel_read8(bytes, offset + 1));
}

static u32 make_rgba(int r, int g, int b, int a)
{
   return ((u32)a << 24) | ((u32)b << 16) | ((u32)g << 8) | (u32)r;
}

static u32 texel_ia8(u16 v)
{
   const int i = v & 0xff;
   return make_rgba(i, i, i, v >> 8);
}

static u32 texel_rgb565(u16 v)
{
   return make_rgba(
         Convert5To8(v >> 11), Convert6To8((v >> 5) & 0x3f), Convert5To8(v & 0x1f), 0xff);
}

static u32 texel_rgb5a3(u16 v)
{
   if (v & 0x8000)
      return make_rgba(Convert5To8((v >> 10) & 0x1f), Convert5To8((v >> 5) & 0x1f),
            Convert5To8(v & 0x1f), 0xff);
   return make_rgba(Convert4To8((v >> 8) & 0xf), Convert4To8((v >> 4) & 0xf), Convert4To8(v & 0xf),
         Convert3To8((v >> 12) & 0x7));
}

static u32 texel_tlut(struct tex_bytes tlut, unsigned index, TLUTFormat format)
{
   const u16 v = texel_read16(tlut, 2 * (size_t)index);
   switch (format)
   {
      case TLUT_FORMAT_IA8:
         return texel_ia8(v);
      case TLUT_FORMAT_RGB565:
         return texel_rgb565(v);
      case TLUT_FORMAT_RGB5A3:
         return texel_rgb5a3(v);
      default:
         break;
   }
   return 0;
}

/* 3/8 blend, which is close to 1/3 */
static int cmpr_blend(int v1, int v2)
{
   return (v1 * 3 + v2 * 5) >> 3;
}

static u32 texel_cmpr(struct tex_bytes src, size_t block, int s, int t)
{
   const u16 c1 = texel_read16(src, block);
   const u16 c2 = texel_read16(src, block + 2);
   const u32 color1 = texel_rgb565(c1);
   const u32 color2 = texel_rgb565(c2);
   const int which = (texel_read8(src, block + 4 + (size_t)t) >> (6 - 2 * s)) & 3;
   int c[3], i;

   if (which == 0)
      return color1;
   if (which == 1)
      return color2;
   for (i = 0; i < 3; i++)
   {
      const int v1 = (int)(color1 >> (8 * i)) & 0xff;
      const int v2 = (int)(color2 >> (8 * i)) & 0xff;
      if (c1 > c2)
         c[i] = which == 2 ? cmpr_blend(v2, v1) : cmpr_blend(v1, v2);
      else
         c[i] = (v1 + v2) / 2;
   }
   /* the average is transparent as the last colour */
   return make_rgba(c[0], c[1], c[2], c1 > c2 || which == 2 ? 255 : 0);
}

/* The texel's place among the texels of its format, whose blocks are 1 << w_shift wide and
 * 1 << h_shift high */
static size_t texel_index(int s, int t, int last_column, int w_shift, int h_shift)
{
   const u32 blocks_wide = (u32)(last_column >> w_shift) + 1;
   const u32 block = (u32)(t >> h_shift) * blocks_wide + (u32)(s >> w_shift);
   return ((size_t)block << (w_shift + h_shift)) + (size_t)((t & ((1 << h_shift) - 1)) << w_shift)
         + (size_t)(s & ((1 << w_shift) - 1));
}

void texture_decode_texel(u8 *dst, struct tex_bytes src, int s, int t, int last_column,
      TextureFormat format, struct tex_bytes tlut, TLUTFormat tlut_format)
{
   struct yuv_chroma chroma;
   u32 texel = 0;
   size_t i;
   int v;

   switch (format)
   {
      case TEXTURE_FORMAT_I4:
      case TEXTURE_FORMAT_C4:
         i = texel_index(s, t, last_column, 3, 3);
         v = (texel_read8(src, i >> 1) >> ((i & 1) ? 0 : 4)) & 0xf;
         if (format == TEXTURE_FORMAT_C4)
            texel = texel_tlut(tlut, (unsigned)v, tlut_format);
         else
            texel = (u32)v * 0x11111111u;
         break;
      case TEXTURE_FORMAT_I8:
         i = texel_index(s, t, last_column, 3, 2);
         texel = texel_read8(src, i) * 0x01010101u;
         break;
      case TEXTURE_FORMAT_IA4:
         i = texel_index(s, t, last_column, 3, 2);
         v = texel_read8(src, i);
         texel = (u32)(v & 0xf) * 0x00111111u | (u32)(v >> 4) * 0x11000000u;
         break;
      case TEXTURE_FORMAT_C8:
         i = texel_index(s, t, last_column, 3, 2);
         texel = texel_tlut(tlut, texel_read8(src, i), tlut_format);
         break;
      case TEXTURE_FORMAT_IA8:
         i = texel_index(s, t, last_column, 2, 2);
         texel = texel_ia8(texel_read16(src, 2 * i));
         break;
      case TEXTURE_FORMAT_RGB565:
         i = texel_index(s, t, last_column, 2, 2);
         texel = texel_rgb565(texel_read16(src, 2 * i));
         break;
      case TEXTURE_FORMAT_RGB5A3:
         i = texel_index(s, t, last_column, 2, 2);
         texel = texel_rgb5a3(texel_read16(src, 2 * i));
         break;
      case TEXTURE_FORMAT_C14X2:
         i = texel_index(s, t, last_column, 2, 2);
         texel = texel_tlut(tlut, texel_read16(src, 2 * i) & 0x3fffu, tlut_format);
         break;
      case TEXTURE_FORMAT_RGBA8:
         /* two banks a block, of alpha and red and of green and blue */
         i = texel_index(s, t, last_column, 2, 2);
         i = (i & ~(size_t)15) * 4 + (i & 15) * 2;
         texel = make_rgba(texel_read8(src, i + 1), texel_read8(src, i + 32),
               texel_read8(src, i + 33), texel_read8(src, i));
         break;
      case TEXTURE_FORMAT_CMPR:
         /* blocks of 8 by 8 of four of 4 by 4 */
         i = texel_index(s >> 2, t >> 2, last_column >> 2, 1, 1);
         texel = texel_cmpr(src, 8 * i, s & 3, t & 3);
         break;
      case TEXTURE_FORMAT_XFB:
         i = ((size_t)t * (size_t)last_column + (size_t)(s & ~1)) * 2;
         chroma = yuv_chroma_of(texel_read8(src, i + 1), texel_read8(src, i + 3));
         texel = yuv_texel(texel_read8(src, i + ((s & 1) ? 2 : 0)), &chroma);
         break;
      default:
         return;
   }
   memcpy(dst, &texel, sizeof(texel));
}

void texture_decode_texel_rgba8_tmem(
      u8 *dst, struct tex_bytes src_ar, struct tex_bytes src_gb, int s, int t, int last_column)
{
   const size_t i = 2 * texel_index(s, t, last_column, 2, 2);

   dst[0] = texel_read8(src_ar, i + 1);
   dst[1] = texel_read8(src_gb, i);
   dst[2] = texel_read8(src_gb, i + 1);
   dst[3] = texel_read8(src_ar, i);
}
