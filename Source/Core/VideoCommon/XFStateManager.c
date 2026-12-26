/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/XFStateManager.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/PointerWrap.h"

#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/XFMemory.h"

void xf_state_init(xf_state_t *xf)
{
   xf->tex_matrices_changed[0] = false;
   xf->tex_matrices_changed[1] = false;
   xf->pos_normal_matrix_changed = false;
   xf->projection_changed = false;
   xf->viewport_changed = false;
   xf->tex_mtx_info_changed = false;
   xf->lighting_config_changed = false;
   xf_state_reset_range(xf->minmax_lights_changed);
   xf->materials_changed = 0;
   xf_state_reset_range(xf->minmax_transform_matrices_changed);
   xf_state_reset_range(xf->minmax_normal_matrices_changed);
   xf_state_reset_range(xf->minmax_post_transform_matrices_changed);

   memset(&xfmem, 0, sizeof(xfmem));
}

void xf_state_do_state(xf_state_t *xf, pointer_wrap_t *p)
{
   pointer_wrap_do(
         p, xf->minmax_transform_matrices_changed, sizeof(xf->minmax_transform_matrices_changed));
   pointer_wrap_do(
         p, xf->minmax_normal_matrices_changed, sizeof(xf->minmax_normal_matrices_changed));
   pointer_wrap_do(p, xf->minmax_post_transform_matrices_changed,
         sizeof(xf->minmax_post_transform_matrices_changed));
   pointer_wrap_do(p, xf->minmax_lights_changed, sizeof(xf->minmax_lights_changed));

   POINTER_WRAP_DO(p, xf->materials_changed);
   pointer_wrap_do(p, xf->tex_matrices_changed, sizeof(xf->tex_matrices_changed));
   pointer_wrap_do_bool(p, &xf->pos_normal_matrix_changed);
   pointer_wrap_do_bool(p, &xf->projection_changed);
   pointer_wrap_do_bool(p, &xf->viewport_changed);
   pointer_wrap_do_bool(p, &xf->tex_mtx_info_changed);
   pointer_wrap_do_bool(p, &xf->lighting_config_changed);

   /* after a load: what depends on settings is made again */
   if (pointer_wrap_is_read(p))
      xf->projection_changed = true;
}

/* Whether a register is in the count from first */
static bool in_run(u32 reg, u32 first, u32 count)
{
   return reg - first < count;
}

/* Has a range take in another */
static void grow_range(int range[2], int first, int last)
{
   if (range[0] == -1)
   {
      range[0] = first;
      range[1] = last;
      return;
   }
   if (range[0] > first)
      range[0] = first;
   if (range[1] < last)
      range[1] = last;
}

/* What of [start, end) is in the memory from base to base_end, as a range from base */
static void grow_range_in(int range[2], int start, int end, int base, int base_end)
{
   if (start < base_end && end > base)
      grow_range(range, MAX(start, base) - base, MIN(end, base_end) - base);
}

void xf_state_invalidate_range(xf_state_t *xf, int start, int end)
{
   const TMatrixIndexA a = g_main_cp_state.matrix_index_a;
   const TMatrixIndexB b = g_main_cp_state.matrix_index_b;
   const u32 reg = (u32)start;

   if (in_run(reg, a.PosNormalMtxIdx * 4, 12)
         || in_run(reg, XFMEM_NORMALMATRICES + (a.PosNormalMtxIdx & 31) * 3, 9))
      xf->pos_normal_matrix_changed = true;

   if (in_run(reg, a.Tex0MtxIdx * 4, 12) || in_run(reg, a.Tex1MtxIdx * 4, 12)
         || in_run(reg, a.Tex2MtxIdx * 4, 12) || in_run(reg, a.Tex3MtxIdx * 4, 12))
      xf->tex_matrices_changed[0] = true;

   if (in_run(reg, b.Tex4MtxIdx * 4, 12) || in_run(reg, b.Tex5MtxIdx * 4, 12)
         || in_run(reg, b.Tex6MtxIdx * 4, 12) || in_run(reg, b.Tex7MtxIdx * 4, 12))
      xf->tex_matrices_changed[1] = true;

   grow_range_in(xf->minmax_transform_matrices_changed, start, end, XFMEM_POSMATRICES,
         XFMEM_POSMATRICES_END);
   grow_range_in(xf->minmax_normal_matrices_changed, start, end, XFMEM_NORMALMATRICES,
         XFMEM_NORMALMATRICES_END);
   grow_range_in(xf->minmax_post_transform_matrices_changed, start, end, XFMEM_POSTMATRICES,
         XFMEM_POSTMATRICES_END);
   grow_range_in(xf->minmax_lights_changed, start, end, XFMEM_LIGHTS, XFMEM_LIGHTS_END);
}

void xf_state_set_tex_matrix_changed_a(xf_state_t *xf, u32 value)
{
   if (g_main_cp_state.matrix_index_a.Hex != value)
   {
      vertex_manager_flush();
      if (g_main_cp_state.matrix_index_a.PosNormalMtxIdx != (value & 0x3f))
         xf->pos_normal_matrix_changed = true;
      xf->tex_matrices_changed[0] = true;
      g_main_cp_state.matrix_index_a.Hex = value;
   }
}

void xf_state_set_tex_matrix_changed_b(xf_state_t *xf, u32 value)
{
   if (g_main_cp_state.matrix_index_b.Hex != value)
   {
      vertex_manager_flush();
      xf->tex_matrices_changed[1] = true;
      g_main_cp_state.matrix_index_b.Hex = value;
   }
}
