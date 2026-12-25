/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_PIXEL_SHADER_MANAGER_H
#define VIDEOCOMMON_PIXEL_SHADER_MANAGER_H

/* The pixel shader's constants, made from BP and XF as they change; dirty while the backend has
 * yet to upload them. A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ConstantManager.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

typedef struct pixel_shader_manager
{
   PixelShaderConstants constants;
   bool dirty;

   /* what psm_set_constants makes again from BP and XF before a draw */
   bool fog_range_adjusted_changed;
   bool viewport_changed;
   bool indirect_dirty;   /* set where BP's indirect stages are written */
   bool dest_alpha_dirty; /* set where BP's destination alpha is written */
} pixel_shader_manager_t;

void psm_init(pixel_shader_manager_t *psm);
/* What depends on settings, made again: after a state is loaded or the EFB scale changes */
void psm_redo(pixel_shader_manager_t *psm);
void psm_do_state(pixel_shader_manager_t *psm, struct pointer_wrap *p);

/* Before a draw */
void psm_set_constants(pixel_shader_manager_t *psm);

/* BP and XF written; some read the registers, so are called once they are */
void psm_set_tev_color(pixel_shader_manager_t *psm, int index, int component, s32 value);
void psm_set_tev_konst_color(pixel_shader_manager_t *psm, int index, int component, s32 value);
void psm_set_tev_order(pixel_shader_manager_t *psm, int index, u32 order);
void psm_set_tev_ksel(pixel_shader_manager_t *psm, int index, u32 ksel);
void psm_set_tev_combiner(pixel_shader_manager_t *psm, int index, int alpha, u32 combiner);
void psm_set_alpha(pixel_shader_manager_t *psm);
void psm_set_alpha_test_changed(pixel_shader_manager_t *psm);
void psm_set_tex_dims(pixel_shader_manager_t *psm, int texmapid, u32 width, u32 height);
void psm_set_sampler_state(pixel_shader_manager_t *psm, int texmapid, u32 tm0, u32 tm1);
void psm_set_ztexture_bias(pixel_shader_manager_t *psm);
void psm_set_viewport_changed(pixel_shader_manager_t *psm);
void psm_set_efb_scale_changed(pixel_shader_manager_t *psm, float scalex, float scaley);
void psm_set_zslope(pixel_shader_manager_t *psm, float dfdx, float dfdy, float f0);
void psm_set_ind_matrix_changed(pixel_shader_manager_t *psm, int matrixidx);
void psm_set_ztexture_type_changed(pixel_shader_manager_t *psm);
void psm_set_ztexture_op_changed(pixel_shader_manager_t *psm);
void psm_set_ind_tex_scale_changed(pixel_shader_manager_t *psm, bool high);
void psm_set_tex_coord_changed(pixel_shader_manager_t *psm, u8 texmapid);
void psm_set_fog_color_changed(pixel_shader_manager_t *psm);
void psm_set_fog_param_changed(pixel_shader_manager_t *psm);
void psm_set_fog_range_adjust_changed(pixel_shader_manager_t *psm);
void psm_set_gen_mode_changed(pixel_shader_manager_t *psm);
void psm_set_zmode_control(pixel_shader_manager_t *psm);
void psm_set_blend_mode_changed(pixel_shader_manager_t *psm);
void psm_set_bounding_box_active(pixel_shader_manager_t *psm, bool active);

RETRO_END_DECLS

#endif
