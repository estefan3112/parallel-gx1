// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/XFStateManager.h"

#include <string.h>

#include "Common/PointerWrap.h"

#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/XFMemory.h"

void xf_state_init(xf_state_t* xf)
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

  memset((void*)&xfmem, 0, sizeof(xfmem));
}

void xf_state_do_state(xf_state_t* xf, pointer_wrap_t* p)
{
  pointer_wrap_do(p, xf->minmax_transform_matrices_changed,
                  sizeof(xf->minmax_transform_matrices_changed));
  pointer_wrap_do(p, xf->minmax_normal_matrices_changed,
                  sizeof(xf->minmax_normal_matrices_changed));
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

void xf_state_invalidate_range(xf_state_t* xf, int start, int end)
{
  if (((u32)start >= (u32)g_main_cp_state.matrix_index_a.PosNormalMtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_a.PosNormalMtxIdx * 4 + 12) ||
      ((u32)start >=
           XFMEM_NORMALMATRICES + ((u32)g_main_cp_state.matrix_index_a.PosNormalMtxIdx & 31) * 3 &&
       (u32)start < XFMEM_NORMALMATRICES +
                        ((u32)g_main_cp_state.matrix_index_a.PosNormalMtxIdx & 31) * 3 + 9))
  {
    xf->pos_normal_matrix_changed = true;
  }

  if (((u32)start >= (u32)g_main_cp_state.matrix_index_a.Tex0MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_a.Tex0MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_a.Tex1MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_a.Tex1MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_a.Tex2MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_a.Tex2MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_a.Tex3MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_a.Tex3MtxIdx * 4 + 12))
  {
    xf->tex_matrices_changed[0] = true;
  }

  if (((u32)start >= (u32)g_main_cp_state.matrix_index_b.Tex4MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_b.Tex4MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_b.Tex5MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_b.Tex5MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_b.Tex6MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_b.Tex6MtxIdx * 4 + 12) ||
      ((u32)start >= (u32)g_main_cp_state.matrix_index_b.Tex7MtxIdx * 4 &&
       (u32)start < (u32)g_main_cp_state.matrix_index_b.Tex7MtxIdx * 4 + 12))
  {
    xf->tex_matrices_changed[1] = true;
  }

  if (start < XFMEM_POSMATRICES_END)
  {
    if (xf->minmax_transform_matrices_changed[0] == -1)
    {
      xf->minmax_transform_matrices_changed[0] = start;
      xf->minmax_transform_matrices_changed[1] =
          end > XFMEM_POSMATRICES_END ? XFMEM_POSMATRICES_END : end;
    }
    else
    {
      if (xf->minmax_transform_matrices_changed[0] > start)
        xf->minmax_transform_matrices_changed[0] = start;

      if (xf->minmax_transform_matrices_changed[1] < end)
        xf->minmax_transform_matrices_changed[1] =
            end > XFMEM_POSMATRICES_END ? XFMEM_POSMATRICES_END : end;
    }
  }

  if (start < XFMEM_NORMALMATRICES_END && end > XFMEM_NORMALMATRICES)
  {
    int first = start < XFMEM_NORMALMATRICES ? 0 : start - XFMEM_NORMALMATRICES;
    int last = end < XFMEM_NORMALMATRICES_END ? end - XFMEM_NORMALMATRICES :
                                                XFMEM_NORMALMATRICES_END - XFMEM_NORMALMATRICES;

    if (xf->minmax_normal_matrices_changed[0] == -1)
    {
      xf->minmax_normal_matrices_changed[0] = first;
      xf->minmax_normal_matrices_changed[1] = last;
    }
    else
    {
      if (xf->minmax_normal_matrices_changed[0] > first)
        xf->minmax_normal_matrices_changed[0] = first;

      if (xf->minmax_normal_matrices_changed[1] < last)
        xf->minmax_normal_matrices_changed[1] = last;
    }
  }

  if (start < XFMEM_POSTMATRICES_END && end > XFMEM_POSTMATRICES)
  {
    int first = start < XFMEM_POSTMATRICES ? XFMEM_POSTMATRICES : start - XFMEM_POSTMATRICES;
    int last = end < XFMEM_POSTMATRICES_END ? end - XFMEM_POSTMATRICES :
                                              XFMEM_POSTMATRICES_END - XFMEM_POSTMATRICES;

    if (xf->minmax_post_transform_matrices_changed[0] == -1)
    {
      xf->minmax_post_transform_matrices_changed[0] = first;
      xf->minmax_post_transform_matrices_changed[1] = last;
    }
    else
    {
      if (xf->minmax_post_transform_matrices_changed[0] > first)
        xf->minmax_post_transform_matrices_changed[0] = first;

      if (xf->minmax_post_transform_matrices_changed[1] < last)
        xf->minmax_post_transform_matrices_changed[1] = last;
    }
  }

  if (start < XFMEM_LIGHTS_END && end > XFMEM_LIGHTS)
  {
    int first = start < XFMEM_LIGHTS ? XFMEM_LIGHTS : start - XFMEM_LIGHTS;
    int last = end < XFMEM_LIGHTS_END ? end - XFMEM_LIGHTS : XFMEM_LIGHTS_END - XFMEM_LIGHTS;

    if (xf->minmax_lights_changed[0] == -1)
    {
      xf->minmax_lights_changed[0] = first;
      xf->minmax_lights_changed[1] = last;
    }
    else
    {
      if (xf->minmax_lights_changed[0] > first)
        xf->minmax_lights_changed[0] = first;

      if (xf->minmax_lights_changed[1] < last)
        xf->minmax_lights_changed[1] = last;
    }
  }
}

void xf_state_set_tex_matrix_changed_a(xf_state_t* xf, u32 value)
{
  if (g_main_cp_state.matrix_index_a.Hex != value)
  {
    g_vertex_manager->Flush();
    if (g_main_cp_state.matrix_index_a.PosNormalMtxIdx != (value & 0x3f))
      xf->pos_normal_matrix_changed = true;
    xf->tex_matrices_changed[0] = true;
    g_main_cp_state.matrix_index_a.Hex = value;
  }
}

void xf_state_set_tex_matrix_changed_b(xf_state_t* xf, u32 value)
{
  if (g_main_cp_state.matrix_index_b.Hex != value)
  {
    g_vertex_manager->Flush();
    xf->tex_matrices_changed[1] = true;
    g_main_cp_state.matrix_index_b.Hex = value;
  }
}
