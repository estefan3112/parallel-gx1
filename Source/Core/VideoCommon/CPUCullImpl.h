/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* One set of the culling functions, for the instructions CULL_* says: CPUCull.c, whose this is,
 * includes it for each. Without a guard, therefore. */

#if defined(CULL_FMA)
#define CULL_NAME(name) name##_fma
#define CULL_PLAIN(name) name##_avx
#elif defined(CULL_AVX)
#define CULL_NAME(name) name##_avx
#define CULL_PLAIN(name) name##_avx
#elif defined(CULL_SSE41)
#define CULL_NAME(name) name##_sse41
#define CULL_PLAIN(name) name##_sse41
#elif defined(CULL_SSE3)
#define CULL_NAME(name) name##_sse3
#define CULL_PLAIN(name) name##_sse3
#elif defined(CULL_SSE)
#define CULL_NAME(name) name##_sse
#define CULL_PLAIN(name) name##_sse
#elif defined(CULL_NEON)
#define CULL_NAME(name) name##_neon
#define CULL_PLAIN(name) name##_neon
#else
#define CULL_NAME(name) name##_scalar
#define CULL_PLAIN(name) name##_scalar
#endif

#if defined(__GNUC__) && defined(CULL_FMA) && !(defined(__AVX__) && defined(__FMA__))
#define CULL_TARGET __attribute__((target("avx,fma")))
#elif defined(__GNUC__) && defined(CULL_AVX) && !defined(__AVX__)
#define CULL_TARGET __attribute__((target("avx")))
#elif defined(__GNUC__) && defined(CULL_SSE41) && !defined(__SSE4_1__)
#define CULL_TARGET __attribute__((target("sse4.1")))
#elif defined(__GNUC__) && defined(CULL_SSE3) && !defined(__SSE3__)
#define CULL_TARGET __attribute__((target("sse3")))
#else
#define CULL_TARGET
#endif

#define CULL_INLINE CULL_TARGET static DOLPHIN_FORCE_INLINE

/* a * b + c */
#if defined(CULL_FMA)
#define CULL_MADD(a, b, c) _mm_fmadd_ps(a, b, c)
#define CULL_MADD2(a, b, c) _mm256_fmadd_ps(a, b, c)
#elif defined(CULL_SSE)
#define CULL_MADD(a, b, c) _mm_add_ps(c, _mm_mul_ps(a, b))
#define CULL_MADD2(a, b, c) _mm256_add_ps(c, _mm256_mul_ps(a, b))
#endif

#ifdef CULL_AVX
/* Two vertices at a time: a vector of each */
CULL_INLINE void CULL_NAME(transpose2)(__m256 *rows)
{
   const __m256d tmp0 = _mm256_castps_pd(_mm256_unpacklo_ps(rows[0], rows[1]));
   const __m256d tmp1 = _mm256_castps_pd(_mm256_unpacklo_ps(rows[2], rows[3]));
   const __m256d tmp2 = _mm256_castps_pd(_mm256_unpackhi_ps(rows[0], rows[1]));
   const __m256d tmp3 = _mm256_castps_pd(_mm256_unpackhi_ps(rows[2], rows[3]));
   rows[0] = _mm256_castpd_ps(_mm256_unpacklo_pd(tmp0, tmp1));
   rows[1] = _mm256_castpd_ps(_mm256_unpackhi_pd(tmp0, tmp1));
   rows[2] = _mm256_castpd_ps(_mm256_unpacklo_pd(tmp2, tmp3));
   rows[3] = _mm256_castpd_ps(_mm256_unpackhi_pd(tmp2, tmp3));
}

CULL_INLINE void CULL_NAME(load_projection2)(__m256 *proj, const float *source)
{
   proj[0] = _mm256_broadcast_ps((const __m128 *)&source[0]);
   proj[1] = _mm256_broadcast_ps((const __m128 *)&source[4]);
   proj[2] = _mm256_broadcast_ps((const __m128 *)&source[8]);
   proj[3] = _mm256_broadcast_ps((const __m128 *)&source[12]);
   CULL_NAME(transpose2)(proj);
}

CULL_INLINE void CULL_NAME(load_position2)(__m256 *pos, const float *source)
{
   pos[0] = _mm256_broadcast_ps((const __m128 *)&source[0]);
   pos[1] = _mm256_broadcast_ps((const __m128 *)&source[4]);
   pos[2] = _mm256_broadcast_ps((const __m128 *)&source[8]);
   pos[3] = _mm256_setr_ps(0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f);
   CULL_NAME(transpose2)(pos);
}

CULL_INLINE __m256 CULL_NAME(project2)(__m256 v, const __m256 *proj)
{
   __m256 output = _mm256_mul_ps(CULL_BROADCAST2(v, 0), proj[0]);
   output = CULL_MADD2(CULL_BROADCAST2(v, 1), proj[1], output);
   output = CULL_MADD2(CULL_BROADCAST2(v, 2), proj[2], output);
   output = CULL_MADD2(CULL_BROADCAST2(v, 3), proj[3], output);
   return output;
}

/* The vertices at v0 and v1, transformed by the matrix that pos is, or by those they name, as they
 * have */
CULL_INLINE __m256 CULL_NAME(transform2)(const u8 *v0, const u8 *v1, const __m256 *pos,
      const __m256 *proj, bool has_z, bool has_matrix)
{
   __m256 v01;
   if (has_matrix)
   {
      /* The matrix index always comes first where there is one, then the position */
      const float *const m0 = &xfmem.posMatrices[(v0[0] & 0x3f) * 4];
      const float *const m1 = &xfmem.posMatrices[(v1[0] & 0x3f) * 4];
      const float *const f0 = (const float *)(v0 + sizeof(u32));
      const float *const f1 = (const float *)(v1 + sizeof(u32));
      __m256 x, y, z;
      if (has_z)
         v01 = _mm256_blend_ps(_mm256_loadu2_m128(f1, f0), _mm256_set1_ps(1.0f), 0x88);
      else
      {
         const __m256 base = _mm256_unpacklo_ps(_mm256_setzero_ps(), _mm256_set1_ps(1.0f));
         const __m256 high = _mm256_castpd_ps(_mm256_broadcast_sd((const double *)f1));
         const __m128 low = _mm_loadl_pi(_mm_setzero_ps(), (const __m64 *)f0);
         v01 = _mm256_blend_ps(_mm256_castps128_ps256(low), high, 0x30);
         v01 = _mm256_blend_ps(v01, base, 0xcc);
      }
      x = _mm256_mul_ps(v01, CULL_LOAD2(&m0[0], &m1[0]));
      y = _mm256_mul_ps(v01, CULL_LOAD2(&m0[4], &m1[4]));
      z = _mm256_mul_ps(v01, CULL_LOAD2(&m0[8], &m1[8]));
      v01 = _mm256_hadd_ps(_mm256_hadd_ps(x, y),
            _mm256_hadd_ps(z, _mm256_setr_ps(0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f)));
   }
   else
   {
      const float *const f0 = (const float *)v0;
      const float *const f1 = (const float *)v1;
      __m256 output;
      if (has_z)
         v01 = _mm256_loadu2_m128(f1, f0);
      else
      {
         const __m256 high = _mm256_castpd_ps(_mm256_broadcast_sd((const double *)f1));
         const __m128 low = _mm_loadl_pi(_mm_setzero_ps(), (const __m64 *)f0);
         v01 = _mm256_blend_ps(_mm256_castps128_ps256(low), high, 0x30);
      }
#ifdef __clang__
      /* Clang's optimizer sees the broadcasts below, and broadcasts before the two vertices are
       * put together, to use vbroadcastss, which is slower: kept from it here */
      __asm__("" : "+x"(v01)::);
#endif
      output = pos[3]; /* w is always 1.0 */
      output = CULL_MADD2(CULL_BROADCAST2(v01, 0), pos[0], output);
      output = CULL_MADD2(CULL_BROADCAST2(v01, 1), pos[1], output);
      if (has_z)
         output = CULL_MADD2(CULL_BROADCAST2(v01, 2), pos[2], output);
      v01 = output;
   }
   return CULL_NAME(project2)(v01, proj);
}
#else
CULL_INLINE void CULL_NAME(load_projection)(cull_vector *proj, const float *source)
{
#if defined(CULL_SSE)
   proj[0] = _mm_load_ps(&source[0]);
   proj[1] = _mm_load_ps(&source[4]);
   proj[2] = _mm_load_ps(&source[8]);
   proj[3] = _mm_load_ps(&source[12]);
   _MM_TRANSPOSE4_PS(proj[0], proj[1], proj[2], proj[3]);
#elif defined(CULL_NEON)
   const float32x4x4_t ld = vld4q_f32(source);
   proj[0] = ld.val[0];
   proj[1] = ld.val[1];
   proj[2] = ld.val[2];
   proj[3] = ld.val[3];
#else
   int i;
   for (i = 0; i < 4; i++)
   {
      proj[i].x = source[i];
      proj[i].y = source[i + 4];
      proj[i].z = source[i + 8];
      proj[i].w = source[i + 12];
   }
#endif
}

CULL_INLINE void CULL_NAME(load_position)(cull_vector *pos, const float *source)
{
#if defined(CULL_SSE)
   pos[0] = _mm_load_ps(&source[0]);
   pos[1] = _mm_load_ps(&source[4]);
   pos[2] = _mm_load_ps(&source[8]);
   pos[3] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
   _MM_TRANSPOSE4_PS(pos[0], pos[1], pos[2], pos[3]);
#elif defined(CULL_NEON)
   const float32x4x2_t ld01 = vld2q_f32(source);
   const float32x4_t last = vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 3);
   const float32x4_t row2 = vld1q_f32(&source[8]);
   const float32x4_t xz2 = vuzp1q_f32(row2, last);
   const float32x4_t yw2 = vuzp2q_f32(row2, last);
   pos[0] = vuzp1q_f32(ld01.val[0], xz2);
   pos[2] = vuzp2q_f32(ld01.val[0], xz2);
   pos[1] = vuzp1q_f32(ld01.val[1], yw2);
   pos[3] = vuzp2q_f32(ld01.val[1], yw2);
#else
   int i;
   for (i = 0; i < 4; i++)
   {
      pos[i].x = source[i];
      pos[i].y = source[i + 4];
      pos[i].z = source[i + 8];
      pos[i].w = i == 3 ? 1.0f : 0.0f;
   }
#endif
}
#endif

CULL_INLINE cull_vector CULL_NAME(project)(cull_vector v, const cull_vector *proj)
{
   cull_vector output;
#if defined(CULL_SSE)
   output = _mm_mul_ps(CULL_BROADCAST(v, 0), proj[0]);
   output = CULL_MADD(CULL_BROADCAST(v, 1), proj[1], output);
   output = CULL_MADD(CULL_BROADCAST(v, 2), proj[2], output);
   output = CULL_MADD(CULL_BROADCAST(v, 3), proj[3], output);
#elif defined(CULL_NEON)
   output = vmulq_laneq_f32(proj[0], v, 0);
   output = vfmaq_laneq_f32(output, proj[1], v, 1);
   output = vfmaq_laneq_f32(output, proj[2], v, 2);
   output = vfmaq_laneq_f32(output, proj[3], v, 3);
#else
   output.x = v.x * proj[0].x + v.y * proj[1].x + v.z * proj[2].x + v.w * proj[3].x;
   output.y = v.x * proj[0].y + v.y * proj[1].y + v.z * proj[2].y + v.w * proj[3].y;
   output.z = v.x * proj[0].z + v.y * proj[1].z + v.z * proj[2].z + v.w * proj[3].z;
   output.w = v.x * proj[0].w + v.y * proj[1].w + v.z * proj[2].w + v.w * proj[3].w;
#endif
   return output;
}

/* The vertex at data, transformed as transform2 does */
CULL_INLINE cull_vector CULL_NAME(transform)(
      const u8 *data, const cull_vector *pos, const cull_vector *proj, bool has_z, bool has_matrix)
{
   const float *const f = (const float *)(has_matrix ? data + sizeof(u32) : data);
   cull_vector vertex;
   cull_vector output;
#if defined(CULL_NEON)
   cull_vector own[4];
   if (has_matrix)
   {
      CULL_NAME(load_position)(own, &xfmem.posMatrices[(data[0] & 0x3f) * 4]);
      pos = own;
   }
   vertex = has_z ? vld1q_f32(f) : vcombine_f32(vld1_f32(f), vdup_n_f32(0.0f));
   output = pos[3]; /* w is always 1.0 */
   output = vfmaq_laneq_f32(output, pos[0], vertex, 0);
   output = vfmaq_laneq_f32(output, pos[1], vertex, 1);
   if (has_z)
      output = vfmaq_laneq_f32(output, pos[2], vertex, 2);
#elif defined(CULL_SSE)
   if (has_matrix)
   {
      const float *const matrix = &xfmem.posMatrices[(data[0] & 0x3f) * 4];
      const __m128 last = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
      __m128 x, y, z;
      if (!has_z)
         vertex = _mm_loadl_pi(last, (const __m64 *)f);
      else
      {
#ifdef CULL_SSE41
         vertex = _mm_blend_ps(_mm_loadu_ps(f), _mm_set1_ps(1.0f), 8);
#else
         const __m128 mask = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
         vertex = _mm_or_ps(_mm_and_ps(_mm_loadu_ps(f), mask), last);
#endif
      }
      x = _mm_mul_ps(vertex, _mm_load_ps(&matrix[0]));
      y = _mm_mul_ps(vertex, _mm_load_ps(&matrix[4]));
      z = _mm_mul_ps(vertex, _mm_load_ps(&matrix[8]));
#ifdef CULL_SSE3
      output = _mm_hadd_ps(_mm_hadd_ps(x, y), _mm_hadd_ps(z, last));
#else
      {
         const __m128 xz = _mm_add_ps(_mm_unpacklo_ps(x, z), _mm_unpackhi_ps(x, z));
         const __m128 yw = _mm_add_ps(_mm_unpacklo_ps(y, last), _mm_unpackhi_ps(y, last));
         output = _mm_add_ps(_mm_unpacklo_ps(xz, yw), _mm_unpackhi_ps(xz, yw));
      }
#endif
   }
   else
   {
      vertex = has_z ? _mm_loadu_ps(f) : _mm_loadl_pi(_mm_setzero_ps(), (const __m64 *)f);
      output = pos[3]; /* w is always 1.0 */
      output = CULL_MADD(CULL_BROADCAST(vertex, 0), pos[0], output);
      output = CULL_MADD(CULL_BROADCAST(vertex, 1), pos[1], output);
      if (has_z)
         output = CULL_MADD(CULL_BROADCAST(vertex, 2), pos[2], output);
   }
#else
   vertex.x = f[0];
   vertex.y = f[1];
   vertex.z = has_z ? f[2] : 0.0f;
   if (has_matrix)
   {
      const float *const m = &xfmem.posMatrices[(data[0] & 0x3f) * 4];
      output.x = vertex.x * m[0] + vertex.y * m[1] + vertex.z * m[2] + m[3];
      output.y = vertex.x * m[4] + vertex.y * m[5] + vertex.z * m[6] + m[7];
      output.z = vertex.x * m[8] + vertex.y * m[9] + vertex.z * m[10] + m[11];
   }
   else
   {
      output.x = pos[3].x + (vertex.x * pos[0].x + vertex.y * pos[1].x);
      output.y = pos[3].y + (vertex.x * pos[0].y + vertex.y * pos[1].y);
      output.z = pos[3].z + (vertex.x * pos[0].z + vertex.y * pos[1].z);
      if (has_z)
      {
         output.x += vertex.z * pos[2].x;
         output.y += vertex.z * pos[2].y;
         output.z += vertex.z * pos[2].z;
      }
   }
   output.w = 1.0f;
#endif
   return CULL_NAME(project)(output, proj);
}

CULL_INLINE void CULL_NAME(transform_all)(cull_vector *output, const u8 *vertices, u32 stride,
      u32 count, const float *projection, bool has_z, bool has_matrix)
{
   const u32 idx = g_main_cp_state.matrix_index_a.PosNormalMtxIdx & 0x3f;
   const float *const pos_matrix = &xfmem.posMatrices[idx * 4];
   u32 i;
#ifdef CULL_AVX
   __m256 proj[4], pos[4];
   CULL_NAME(load_projection2)(proj, projection);
   CULL_NAME(load_position2)(pos, pos_matrix);
   for (i = 1; i < count; i += 2)
   {
      _mm256_store_ps((float *)output,
            CULL_NAME(transform2)(vertices, vertices + stride, pos, proj, has_z, has_matrix));
      vertices += stride * 2;
      output += 2;
   }
   if (count & 1)
   {
      cull_vector proj1[4], pos1[4];
      for (i = 0; i < 4; i++)
      {
         proj1[i] = _mm256_castps256_ps128(proj[i]);
         pos1[i] = _mm256_castps256_ps128(pos[i]);
      }
      *output = CULL_NAME(transform)(vertices, pos1, proj1, has_z, has_matrix);
   }
#else
   cull_vector proj[4], pos[4];
   CULL_NAME(load_projection)(proj, projection);
   CULL_NAME(load_position)(pos, pos_matrix);
   for (i = 0; i < count; i++)
   {
      *output++ = CULL_NAME(transform)(vertices, pos, proj, has_z, has_matrix);
      vertices += stride;
   }
#endif
}

#ifndef CULL_FMA
/* As the software renderer's Clipper.cpp has it: whether nothing is seen of a triangle */
CULL_INLINE bool CULL_NAME(cull_triangle)(
      const cull_vector *pa, const cull_vector *pb, const cull_vector *pc, CullMode mode)
{
   const cull_vector a = *pa;
   const cull_vector b = *pb;
   const cull_vector c = *pc;
   float normal_z_dir;
#if defined(CULL_SSE)
   const __m128 wxzya = _mm_shuffle_ps(a, a, _MM_SHUFFLE(1, 2, 0, 3));
   const __m128 wxzyc = _mm_shuffle_ps(c, c, _MM_SHUFFLE(1, 2, 0, 3));
   const __m128 ywzxb = _mm_shuffle_ps(b, b, _MM_SHUFFLE(0, 2, 3, 1));
   const __m128 part2 = _mm_mul_ps(_mm_sub_ps(_mm_mul_ps(a, wxzyc), _mm_mul_ps(c, wxzya)), ywzxb);
#ifdef CULL_SSE3
   const __m128 part3 = _mm_movehdup_ps(part2);
#else
   const __m128 part3 = CULL_BROADCAST(part2, 1);
#endif
   normal_z_dir = _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(part2, part3), CULL_BROADCAST(part2, 3)));
#elif defined(CULL_NEON)
   const float32x4_t zero = vdupq_n_f32(0.0f);
   const float32x4_t wx0ya = vextq_f32(a, vzip1q_f32(a, zero), 3);
   const float32x4_t wx0yc = vextq_f32(c, vzip1q_f32(c, zero), 3);
   const float32x4_t ywxxb = vuzp2q_f32(b, vdupq_laneq_f32(b, 0));
   normal_z_dir = vaddvq_f32(vmulq_f32(vsubq_f32(vmulq_f32(a, wx0yc), vmulq_f32(c, wx0ya)), ywxxb));
#else
   normal_z_dir = (c.w * a.x - a.w * c.x) * b.y + (c.x * a.y - a.x * c.y) * b.w
         + (c.y * a.w - a.y * c.w) * b.x;
#endif
   if (mode == CULL_MODE_NONE          ? normal_z_dir == 0 :
               mode == CULL_MODE_FRONT ? normal_z_dir <= 0 :
                                         normal_z_dir >= 0)
      return true;

      /* or all of it is on the outside of one of the sides */
#if defined(CULL_SSE)
   {
      const __m128 xyab = _mm_unpacklo_ps(a, b);
      const __m128 zwab = _mm_unpackhi_ps(a, b);
      const __m128 allx = _mm_shuffle_ps(xyab, c, _MM_SHUFFLE(0, 0, 1, 0));
      const __m128 ally = _mm_shuffle_ps(xyab, c, _MM_SHUFFLE(1, 1, 3, 2));
      const __m128 allpw = _mm_shuffle_ps(zwab, c, _MM_SHUFFLE(3, 3, 3, 2));
      const __m128 allnw = _mm_xor_ps(allpw, _mm_set1_ps(-0.0f));
      const __m128i x_gt_pw = _mm_castps_si128(_mm_cmple_ps(allpw, allx));
      const __m128i y_gt_pw = _mm_castps_si128(_mm_cmple_ps(allpw, ally));
      const __m128i x_lt_nw = _mm_castps_si128(_mm_cmplt_ps(allx, allnw));
      const __m128i y_lt_nw = _mm_castps_si128(_mm_cmplt_ps(ally, allnw));
      const __m128i outside = _mm_packs_epi16(
            _mm_packs_epi32(x_lt_nw, y_lt_nw), _mm_packs_epi32(x_gt_pw, y_gt_pw));
      return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_set1_epi32(~0), outside)) != 0;
   }
#elif defined(CULL_NEON)
   {
      const float64x2_t xyab = vreinterpretq_f64_f32(vzip1q_f32(a, b));
      const float64x2_t xycc = vreinterpretq_f64_f32(vzip1q_f32(c, c));
      const float32x4_t allx = vreinterpretq_f32_f64(vzip1q_f64(xyab, xycc));
      const float32x4_t ally = vreinterpretq_f32_f64(vzip2q_f64(xyab, xycc));
      const float32x4_t allpw = vextq_f32(vzip2q_f32(a, b), vdupq_laneq_f32(c, 3), 2);
      const float32x4_t allnw = vnegq_f32(allpw);
      const uint16x8_t x_gt_pw = vreinterpretq_u16_u32(vcgtq_f32(allx, allpw));
      const uint16x8_t y_gt_pw = vreinterpretq_u16_u32(vcgtq_f32(ally, allpw));
      const uint16x8_t x_lt_nw = vreinterpretq_u16_u32(vcltq_f32(allx, allnw));
      const uint16x8_t y_lt_nw = vreinterpretq_u16_u32(vcltq_f32(ally, allnw));
      const uint8x16_t lt_nw = vreinterpretq_u8_u16(vuzp1q_u16(x_lt_nw, y_lt_nw));
      const uint8x16_t gt_pw = vreinterpretq_u8_u16(vuzp1q_u16(x_gt_pw, y_gt_pw));
      return vmaxvq_u32(vreinterpretq_u32_u8(vuzp1q_u8(lt_nw, gt_pw))) == 0xffffffff;
   }
#else
   return (a.x < -a.w && b.x < -b.w && c.x < -c.w) || (a.y < -a.w && b.y < -b.w && c.y < -c.w)
         || (a.x > a.w && b.x > b.w && c.x > c.w) || (a.y > a.w && b.y > b.w && c.y > c.w);
#endif
}

CULL_INLINE bool CULL_NAME(cull_all)(const cull_vector *v, u32 count, u32 primitive, CullMode mode)
{
   u32 i;
   if (primitive == PRIM_QUADS)
   {
      for (i = 3; i < count; i += 4)
      {
         if (!CULL_NAME(cull_triangle)(&v[i - 3], &v[i - 2], &v[i - 1], mode)
               || !CULL_NAME(cull_triangle)(&v[i - 3], &v[i - 1], &v[i], mode))
            return false;
      }
      /* three vertices left over are a triangle */
      return i != count || CULL_NAME(cull_triangle)(&v[i - 3], &v[i - 2], &v[i - 1], mode);
   }
   if (primitive == PRIM_TRIANGLES)
   {
      for (i = 2; i < count; i += 3)
      {
         if (!CULL_NAME(cull_triangle)(&v[i - 2], &v[i - 1], &v[i], mode))
            return false;
      }
   }
   else if (primitive == PRIM_TRIANGLE_STRIP)
   {
      u32 wind = 0;
      for (i = 2; i < count; i++)
      {
         if (!CULL_NAME(cull_triangle)(&v[i - 2], &v[i - 1 + wind], &v[i - wind], mode))
            return false;
         wind ^= 1;
      }
   }
   else
   {
      for (i = 2; i < count; i++)
      {
         if (!CULL_NAME(cull_triangle)(&v[0], &v[i - 1], &v[i], mode))
            return false;
      }
   }
   return true;
}
#endif

/* The function for each kind of vertex, and for each primitive and cull mode. Those with fused
 * multiply-add would not find every degenerate triangle: the ones without are used there. */
#define CULL_TRANSFORM(name, has_z, has_matrix)                                                    \
   CULL_TARGET static void CULL_NAME(name)(                                                        \
         cull_vector * output, const u8 *vertices, u32 stride, u32 count, const float *projection) \
   {                                                                                               \
      CULL_NAME(transform_all)                                                                     \
      (output, vertices, stride, count, projection, has_z, has_matrix);                            \
   }
#define CULL_PRIMITIVE(name, primitive, mode)                                                      \
   CULL_TARGET static bool CULL_NAME(name)(const cull_vector *v, u32 count)                        \
   {                                                                                               \
      return CULL_NAME(cull_all)(v, count, primitive, mode);                                       \
   }

CULL_TRANSFORM(transform_xy, false, false)
CULL_TRANSFORM(transform_matrix_xy, false, true)
CULL_TRANSFORM(transform_xyz, true, false)
CULL_TRANSFORM(transform_matrix_xyz, true, true)

#ifndef CULL_FMA
CULL_PRIMITIVE(quads_none, PRIM_QUADS, CULL_MODE_NONE)
CULL_PRIMITIVE(quads_back, PRIM_QUADS, CULL_MODE_BACK)
CULL_PRIMITIVE(quads_front, PRIM_QUADS, CULL_MODE_FRONT)
CULL_PRIMITIVE(triangles_none, PRIM_TRIANGLES, CULL_MODE_NONE)
CULL_PRIMITIVE(triangles_back, PRIM_TRIANGLES, CULL_MODE_BACK)
CULL_PRIMITIVE(triangles_front, PRIM_TRIANGLES, CULL_MODE_FRONT)
CULL_PRIMITIVE(strip_none, PRIM_TRIANGLE_STRIP, CULL_MODE_NONE)
CULL_PRIMITIVE(strip_back, PRIM_TRIANGLE_STRIP, CULL_MODE_BACK)
CULL_PRIMITIVE(strip_front, PRIM_TRIANGLE_STRIP, CULL_MODE_FRONT)
CULL_PRIMITIVE(fan_none, PRIM_TRIANGLE_FAN, CULL_MODE_NONE)
CULL_PRIMITIVE(fan_back, PRIM_TRIANGLE_FAN, CULL_MODE_BACK)
CULL_PRIMITIVE(fan_front, PRIM_TRIANGLE_FAN, CULL_MODE_FRONT)
#endif

static const struct cull_functions CULL_NAME(s_functions) = {
      {{CULL_NAME(transform_xy), CULL_NAME(transform_matrix_xy)},
            {CULL_NAME(transform_xyz), CULL_NAME(transform_matrix_xyz)}},
      {{CULL_PLAIN(quads_none), CULL_PLAIN(quads_back), CULL_PLAIN(quads_front)},
            {CULL_PLAIN(quads_none), CULL_PLAIN(quads_back), CULL_PLAIN(quads_front)},
            {CULL_PLAIN(triangles_none), CULL_PLAIN(triangles_back), CULL_PLAIN(triangles_front)},
            {CULL_PLAIN(strip_none), CULL_PLAIN(strip_back), CULL_PLAIN(strip_front)},
            {CULL_PLAIN(fan_none), CULL_PLAIN(fan_back), CULL_PLAIN(fan_front)}}};

#undef CULL_PRIMITIVE
#undef CULL_TRANSFORM
#undef CULL_MADD
#undef CULL_MADD2
#undef CULL_INLINE
#undef CULL_TARGET
#undef CULL_PLAIN
#undef CULL_NAME
