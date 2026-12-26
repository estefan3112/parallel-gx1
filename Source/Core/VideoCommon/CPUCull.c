/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/CPUCull.h"

#include "Common/CPUDetect.h"
#include "Common/Inline.h"
#include "Common/MemoryUtil.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/XFMemory.h"

/* Things like c.w * a.x - a.w * c.x are to stay symmetric, so they cancel to zero on degenerate
 * triangles: no fused multiply-add but where one is asked for. GCC has no way to say so in a file;
 * at worst, culling is worse at finding degenerate triangles there. (Most likely on ARM, as the
 * x86 culling code is not compiled for FMA.) */
#if defined(_MSC_VER)
#pragma fp_contract(off)
#elif defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#if defined(_M_X86) || defined(_M_X86_64)
#include <immintrin.h>
#define CULL_SSE
typedef __m128 cull_vector;
#define CULL_BROADCAST(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
#define CULL_BROADCAST2(v, i) _mm256_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
#define CULL_LOAD2(low, high)                                                                      \
   _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(low)), _mm_load_ps(high), 1)
#elif defined(_M_ARM_64)
#include <arm_neon.h>
#define CULL_NEON
typedef float32x4_t cull_vector;
#else
typedef struct cull_vector
{
   float x, y, z, w;
} cull_vector;
#endif

/* The most vertices a draw has: their count is 16 bits */
#define MAX_VERTICES 65536

struct cull_functions
{
   /* To clip space, by whether they have a z and a matrix index. projection is row by row, and
    * aligned as the matrices in XF's memory are. */
   void (*transform[2][2])(
         cull_vector *output, const u8 *vertices, u32 stride, u32 count, const float *projection);
   /* Whether nothing is seen of them, by primitive up to the triangle fan and by cull mode but
    * for the one that culls all */
   bool (*cull[5][3])(const cull_vector *vertices, u32 count);
};

#include "VideoCommon/CPUCullImpl.h"
#ifdef CULL_SSE
#define CULL_SSE3
#include "VideoCommon/CPUCullImpl.h"
#define CULL_SSE41
#include "VideoCommon/CPUCullImpl.h"
#define CULL_AVX
#include "VideoCommon/CPUCullImpl.h"
#define CULL_FMA
#include "VideoCommon/CPUCullImpl.h"
#endif

static const struct cull_functions *s_functions;
static cull_vector *s_transformed;

void cpu_cull_init(void)
{
#if defined(CULL_SSE)
   if (cpu_info.bAVX)
      s_functions = cpu_info.bFMA ? &s_functions_fma : &s_functions_avx;
   else if (cpu_info.bSSE4_1)
      s_functions = &s_functions_sse41;
   else
      s_functions = cpu_info.bSSE3 ? &s_functions_sse3 : &s_functions_sse;
#elif defined(CULL_NEON)
   s_functions = &s_functions_neon;
#else
   s_functions = &s_functions_scalar;
#endif
   if (!s_transformed)
      s_transformed = (cull_vector *)common_allocate_aligned_memory(
            MAX_VERTICES * sizeof(cull_vector), 32);
}

void cpu_cull_free(void)
{
   common_free_aligned_memory(s_transformed);
   s_transformed = NULL;
}

bool cpu_cull_all_culled(
      const struct gfx_vertex_decl *decl, u32 primitive, const u8 *src, u32 count)
{
   core_system_t *const system = core_system_instance();
   vertex_shader_manager_t *const vsm = core_system_vertex_shader_manager(system);
   CullMode mode = bpmem.genMode.cull_mode;

   if (!s_transformed || count > MAX_VERTICES)
      return false;
   if (mode == CULL_MODE_ALL)
      return true;
   /* as the software renderer's Clipper.cpp tells the back from the front */
   if (xfmem.viewport.ht > 0 && mode != CULL_MODE_NONE)
      mode = mode == CULL_MODE_BACK ? CULL_MODE_FRONT : CULL_MODE_BACK;

   vsm_set_projection_matrix(vsm, core_system_xf_state(system));
   s_functions->transform[decl->position.components >= 3 ? 1 : 0][decl->posmtx.enable ? 1 : 0](
         s_transformed, src, decl->stride, count, &vsm->constants.projection[0][0]);
   return s_functions->cull[primitive][mode](s_transformed, count);
}
