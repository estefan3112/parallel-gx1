/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture decoder's vectors: 16 bytes, as eight 16-bit lanes where it shifts or adds, in the
 * console's textures' order (the first texel in the low lane). SSE2 and NEON both have all of it;
 * the plain C is for everything else. */
#ifndef VIDEOCOMMON_TEXTURE_DECODER_VECTOR_H
#define VIDEOCOMMON_TEXTURE_DECODER_VECTOR_H

#include <string.h>

#include <retro_inline.h>

#include "Common/CommonTypes.h"

#if defined(_M_X86_64) && !defined(TEXTURE_DECODER_PLAIN)

#include <emmintrin.h>

typedef __m128i tex_vec;
#define tv_load(p)      _mm_loadu_si128((const __m128i *)(p))
#define tv_store(p, v)  _mm_storeu_si128((__m128i *)(p), v)
#define tv_splat16(x)   _mm_set1_epi16((short)(x))
#define tv_and(a, b)    _mm_and_si128(a, b)
#define tv_or(a, b)     _mm_or_si128(a, b)
/* a & ~m */
#define tv_andnot(a, m) _mm_andnot_si128(m, a)
#define tv_add16(a, b)  _mm_add_epi16(a, b)
#define tv_shl16(a, n)  _mm_slli_epi16(a, n)
#define tv_shr16(a, n)  _mm_srli_epi16(a, n)
/* the top bit of each lane in all of it */
#define tv_sign16(a)    _mm_srai_epi16(a, 15)
/* the lanes of the low or the high halves of a and b, by turns */
#define tv_ziplo8(a, b)  _mm_unpacklo_epi8(a, b)
#define tv_ziphi8(a, b)  _mm_unpackhi_epi8(a, b)
#define tv_ziplo16(a, b) _mm_unpacklo_epi16(a, b)
#define tv_ziphi16(a, b) _mm_unpackhi_epi16(a, b)
#define tv_ziplo32(a, b) _mm_unpacklo_epi32(a, b)
#define tv_ziphi32(a, b) _mm_unpackhi_epi32(a, b)
#define tv_ziplo64(a, b) _mm_unpacklo_epi64(a, b)
/* a's halves, the other way round */
#define tv_swap64(a)    _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 3, 2))
/* a's lanes, up to 255, as bytes, in the low half */
#define tv_narrow(a)    _mm_packus_epi16(a, a)

/* Four floats, for the external framebuffer's colours */
#define TEXTURE_DECODER_FLOATS 1
typedef __m128 tex_floats;
#define tf_splat(x)     _mm_set1_ps(x)
#define tf_add(a, b)    _mm_add_ps(a, b)
#define tf_sub(a, b)    _mm_sub_ps(a, b)
#define tf_mul(a, b)    _mm_mul_ps(a, b)
/* r, g and b as the red, green and blue of four texels, cut off to 0-255; alpha 255 */
static INLINE tex_vec tf_texels(tex_floats r, tex_floats g, tex_floats b)
{
   const __m128i rb = _mm_packs_epi32(_mm_cvttps_epi32(r), _mm_cvttps_epi32(b));
   const __m128i ga = _mm_packs_epi32(_mm_cvttps_epi32(g), _mm_set1_epi32(255));
   const __m128i bytes = _mm_packus_epi16(rb, ga); /* r, b, g and a, four of each */
   const __m128i pairs = _mm_unpacklo_epi8(bytes, _mm_srli_si128(bytes, 8));
   return _mm_unpacklo_epi16(pairs, _mm_srli_si128(pairs, 8));
}
/* Two pairs of texels, y0 u y1 v each: their luma less 16 and their pairs' u and v less 128 */
static INLINE void tf_load_yuv(const u8 *p, tex_floats *y, tex_floats *u, tex_floats *v)
{
   const __m128i in = _mm_loadl_epi64((const __m128i *)p);
   const __m128i y16 = _mm_and_si128(in, _mm_set1_epi16(0x00ff));
   const __m128i c32 = _mm_unpacklo_epi32(in, in);
   const __m128i low = _mm_set1_epi32(0x000000ff);
   const __m128i half = _mm_set1_epi32(128);
   *y = _mm_cvtepi32_ps(
         _mm_sub_epi32(_mm_unpacklo_epi16(y16, _mm_setzero_si128()), _mm_set1_epi32(16)));
   *u = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_and_si128(_mm_srli_epi32(c32, 8), low), half));
   *v = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(c32, 24), half));
}

#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(TEXTURE_DECODER_PLAIN)

#include <arm_neon.h>

typedef uint16x8_t tex_vec;
#define TV8(a)          vreinterpretq_u8_u16(a)
#define TV32(a)         vreinterpretq_u32_u16(a)
#define TV64(a)         vreinterpretq_u64_u16(a)
#define tv_load(p)      vreinterpretq_u16_u8(vld1q_u8((const uint8_t *)(p)))
#define tv_store(p, v)  vst1q_u8((uint8_t *)(p), TV8(v))
#define tv_splat16(x)   vdupq_n_u16((uint16_t)(x))
#define tv_and(a, b)    vandq_u16(a, b)
#define tv_or(a, b)     vorrq_u16(a, b)
#define tv_andnot(a, m) vbicq_u16(a, m)
#define tv_add16(a, b)  vaddq_u16(a, b)
#define tv_shl16(a, n)  vshlq_n_u16(a, n)
#define tv_shr16(a, n)  vshrq_n_u16(a, n)
#define tv_sign16(a)    vreinterpretq_u16_s16(vshrq_n_s16(vreinterpretq_s16_u16(a), 15))
#define tv_ziplo8(a, b)  vreinterpretq_u16_u8(vzip1q_u8(TV8(a), TV8(b)))
#define tv_ziphi8(a, b)  vreinterpretq_u16_u8(vzip2q_u8(TV8(a), TV8(b)))
#define tv_ziplo16(a, b) vzip1q_u16(a, b)
#define tv_ziphi16(a, b) vzip2q_u16(a, b)
#define tv_ziplo32(a, b) vreinterpretq_u16_u32(vzip1q_u32(TV32(a), TV32(b)))
#define tv_ziphi32(a, b) vreinterpretq_u16_u32(vzip2q_u32(TV32(a), TV32(b)))
#define tv_ziplo64(a, b) vreinterpretq_u16_u64(vzip1q_u64(TV64(a), TV64(b)))
#define tv_swap64(a)    vextq_u16(a, a, 4)
#define tv_narrow(a)    vreinterpretq_u16_u8(vcombine_u8(vqmovn_u16(a), vqmovn_u16(a)))

#define TEXTURE_DECODER_FLOATS 1
typedef float32x4_t tex_floats;
#define tf_splat(x)     vdupq_n_f32(x)
#define tf_add(a, b)    vaddq_f32(a, b)
#define tf_sub(a, b)    vsubq_f32(a, b)
#define tf_mul(a, b)    vmulq_f32(a, b)
static INLINE tex_vec tf_texels(tex_floats r, tex_floats g, tex_floats b)
{
   const uint8x8_t rb = vqmovun_s16(vcombine_s16(
         vqmovn_s32(vcvtq_s32_f32(r)), vqmovn_s32(vcvtq_s32_f32(b))));
   const uint8x8_t ga = vqmovun_s16(vcombine_s16(
         vqmovn_s32(vcvtq_s32_f32(g)), vdup_n_s16(255)));
   const uint8x8x2_t zipped = vzip_u8(rb, ga); /* r g ..., then b a ... */
   const uint16x4x2_t texels = vzip_u16(
         vreinterpret_u16_u8(zipped.val[0]), vreinterpret_u16_u8(zipped.val[1]));
   return vcombine_u16(texels.val[0], texels.val[1]);
}
static INLINE void tf_load_yuv(const u8 *p, tex_floats *y, tex_floats *u, tex_floats *v)
{
   const uint8x8_t in = vld1_u8(p);
   const uint16x4_t y16 = vand_u16(vreinterpret_u16_u8(in), vdup_n_u16(0x00ff));
   const uint32x2_t pairs = vreinterpret_u32_u8(in);
   const uint32x4_t c32 = vcombine_u32(vdup_lane_u32(pairs, 0), vdup_lane_u32(pairs, 1));
   const int32x4_t half = vdupq_n_s32(128);
   *y = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vmovl_u16(y16)), vdupq_n_s32(16)));
   *u = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vandq_u32(
         vshrq_n_u32(c32, 8), vdupq_n_u32(0xff))), half));
   *v = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(c32, 24)), half));
}

#else

typedef struct
{
   u16 w[8];
} tex_vec;

static INLINE tex_vec tv_load(const void *p)
{
   tex_vec v;
   memcpy(v.w, p, sizeof(v.w));
   return v;
}
#define tv_store(p, v) \
   do \
   { \
      const tex_vec tv_stored = (v); \
      memcpy(p, tv_stored.w, sizeof(tv_stored.w)); \
   } while (0)

#define TV_LANES(name, args, expr) \
   static INLINE tex_vec name args \
   { \
      tex_vec r; \
      int i; \
      for (i = 0; i < 8; i++) \
         r.w[i] = (u16)(expr); \
      return r; \
   }
TV_LANES(tv_splat16, (unsigned x), x)
TV_LANES(tv_and, (tex_vec a, tex_vec b), a.w[i] & b.w[i])
TV_LANES(tv_or, (tex_vec a, tex_vec b), a.w[i] | b.w[i])
TV_LANES(tv_andnot, (tex_vec a, tex_vec m), a.w[i] & ~m.w[i])
TV_LANES(tv_add16, (tex_vec a, tex_vec b), a.w[i] + b.w[i])
TV_LANES(tv_shl16, (tex_vec a, int n), a.w[i] << n)
TV_LANES(tv_shr16, (tex_vec a, int n), a.w[i] >> n)
TV_LANES(tv_sign16, (tex_vec a), (a.w[i] & 0x8000) ? 0xffff : 0)
TV_LANES(tv_swap64, (tex_vec a), a.w[i ^ 4])
#undef TV_LANES

/* the bytes of a and b by turns in groups of size, from byte first of each */
static INLINE tex_vec tv_zip(tex_vec a, tex_vec b, size_t size, size_t first)
{
   u8 x[16], y[16], out[16];
   tex_vec r;
   size_t i;
   memcpy(x, a.w, sizeof(x));
   memcpy(y, b.w, sizeof(y));
   for (i = 0; i < 8; i += size)
   {
      memcpy(out + 2 * i, x + first + i, size);
      memcpy(out + 2 * i + size, y + first + i, size);
   }
   memcpy(r.w, out, sizeof(out));
   return r;
}
#define tv_ziplo8(a, b)  tv_zip(a, b, 1, 0)
#define tv_ziphi8(a, b)  tv_zip(a, b, 1, 8)
#define tv_ziplo16(a, b) tv_zip(a, b, 2, 0)
#define tv_ziphi16(a, b) tv_zip(a, b, 2, 8)
#define tv_ziplo32(a, b) tv_zip(a, b, 4, 0)
#define tv_ziphi32(a, b) tv_zip(a, b, 4, 8)
#define tv_ziplo64(a, b) tv_zip(a, b, 8, 0)

static INLINE tex_vec tv_narrow(tex_vec a)
{
   u8 out[16];
   tex_vec r;
   int i;
   for (i = 0; i < 16; i++)
      out[i] = (u8)(a.w[i & 7] > 255 ? 255 : a.w[i & 7]);
   memcpy(r.w, out, sizeof(out));
   return r;
}

#endif

#endif
