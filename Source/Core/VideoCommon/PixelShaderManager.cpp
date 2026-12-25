// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/PixelShaderManager.h"

#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/XFMemory.h"

void psm_init(pixel_shader_manager_t* psm)
{
  int component;

  memset((void*)&psm->constants, 0, sizeof(psm->constants));

  /* the constants that are not 0 when bpmem is */
  psm->fog_range_adjusted_changed = true;
  psm->viewport_changed = false;

  psm_set_ind_matrix_changed(psm, 0);
  psm_set_ind_matrix_changed(psm, 1);
  psm_set_ind_matrix_changed(psm, 2);
  psm_set_ztexture_type_changed(psm);
  psm_set_tex_coord_changed(psm, 0);
  psm_set_tex_coord_changed(psm, 1);
  psm_set_tex_coord_changed(psm, 2);
  psm_set_tex_coord_changed(psm, 3);
  psm_set_tex_coord_changed(psm, 4);
  psm_set_tex_coord_changed(psm, 5);
  psm_set_tex_coord_changed(psm, 6);
  psm_set_tex_coord_changed(psm, 7);

  // fixed Konstants
  for (component = 0; component < 4; component++)
  {
    psm->constants.konst[0][component] = 255;  // 1
    psm->constants.konst[1][component] = 223;  // 7/8
    psm->constants.konst[2][component] = 191;  // 3/4
    psm->constants.konst[3][component] = 159;  // 5/8
    psm->constants.konst[4][component] = 128;  // 1/2
    psm->constants.konst[5][component] = 96;   // 3/8
    psm->constants.konst[6][component] = 64;   // 1/4
    psm->constants.konst[7][component] = 32;   // 1/8

    // Invalid Konstants (reads as zero on hardware)
    psm->constants.konst[8][component] = 0;
    psm->constants.konst[9][component] = 0;
    psm->constants.konst[10][component] = 0;
    psm->constants.konst[11][component] = 0;

    // Annoyingly, alpha reads zero values for the .rgb colors (officially
    // defined as invalid)
    // If it wasn't for this, we could just use one of the first 3 columns
    // instead of
    // wasting an entire 4th column just for alpha.
    if (component == 3)
    {
      psm->constants.konst[12][component] = 0;
      psm->constants.konst[13][component] = 0;
      psm->constants.konst[14][component] = 0;
      psm->constants.konst[15][component] = 0;
    }
  }

  psm_redo(psm);
}

void psm_redo(pixel_shader_manager_t* psm)
{
  psm->fog_range_adjusted_changed = true;

  psm_set_efb_scale_changed(psm, g_framebuffer_manager->EFBToScaledXf(1),
                            g_framebuffer_manager->EFBToScaledYf(1));
  psm_set_fog_param_changed(psm);

  psm->dirty = true;
}

void psm_set_constants(pixel_shader_manager_t* psm)
{
  /* XF's, not tracked as it is written: compared as the draws go */
  if (psm->constants.xfmem_numTexGen != xfmem.numTexGen.numTexGens)
  {
    psm->constants.xfmem_numTexGen = xfmem.numTexGen.numTexGens;
    psm->dirty = true;
  }
  if (psm->fog_range_adjusted_changed)
  {
    // set by two components, so keep changed flag here
    // TODO: try to split both registers and move this logic to the shader
    if (bpmem.fogRange.Base.Enabled == 1)
    {
      // bpmem.fogRange.Base.Center : center of the viewport in x axis. observation:
      // bpmem.fogRange.Base.Center = realcenter + 342;
      const float scale = 4.0f;
      int center = ((u32)bpmem.fogRange.Base.Center) - 342;
      float ScreenSpaceCenter;
      size_t i, vec_index = 0;
      // normalize center to make calculations easy
      ScreenSpaceCenter = center / (2.0f * xfmem.viewport.wd);
      ScreenSpaceCenter = (ScreenSpaceCenter * 2.0f) - 1.0f;
      // bpmem.fogRange.K seems to be  a table of precalculated coefficients for the adjust factor
      // observations: bpmem.fogRange.K[0].LO appears to be the lowest value and
      // bpmem.fogRange.K[4].HI the largest
      // they always seems to be larger than 256 so my theory is :
      // they are the coefficients from the center to the border of the screen
      // so to simplify I use the hi coefficient as K in the shader taking 256 as the scale
      // TODO: Shouldn't this be EFBToScaledXf?
      psm->constants.fogf[2] = ScreenSpaceCenter;
      psm->constants.fogf[3] =
          (float)g_framebuffer_manager->EFBToScaledX((int)(2.0f * xfmem.viewport.wd));

      for (i = 0; i < sizeof(bpmem.fogRange.K) / sizeof(bpmem.fogRange.K[0]); i++)
      {
        float4* const range = psm->constants.fogrange;
        range[vec_index / 4][vec_index % 4] = fog_range_k(bpmem.fogRange.K[i], 0) * scale;
        vec_index++;
        range[vec_index / 4][vec_index % 4] = fog_range_k(bpmem.fogRange.K[i], 1) * scale;
        vec_index++;
      }
    }
    else
    {
      psm->constants.fogf[2] = 0;
      psm->constants.fogf[3] = 1;
    }
    psm->dirty = true;

    psm->fog_range_adjusted_changed = false;
  }

  if (psm->viewport_changed)
  {
    psm->constants.zbias[1][0] = (s32)xfmem.viewport.farZ;
    psm->constants.zbias[1][1] = (s32)xfmem.viewport.zRange;
    psm->dirty = true;
    psm->viewport_changed = false;
  }

  if (psm->indirect_dirty)
  {
    u32 i;
    for (i = 0; i < 4; i++)
      psm->constants.pack1[i][3] = 0;

    for (i = 0; i < (bpmem.genMode.numtevstages + 1u); ++i)
    {
      const u32 stage = bpmem.tevind[i].bt;

      // Note: a tevind of zero just happens to be a passthrough, so no need
      // to set an extra bit.  Furthermore, wrap and add to previous apply even if there is no
      // indirect stage.
      psm->constants.pack1[i][2] = bpmem.tevind[i].hex;

      // We use an extra bit (1 << 16) to provide a fast way of testing if this feature is in use.
      // Note also that this is indexed by indirect stage, not by TEV stage.
      if (tev_indirect_is_active(bpmem.tevind[i]) && stage < bpmem.genMode.numindstages)
        psm->constants.pack1[stage][3] = iref_texcoord(bpmem.tevindref, stage) |
                                         iref_texmap(bpmem.tevindref, stage) << 8 | 1 << 16;
    }

    psm->dirty = true;
    psm->indirect_dirty = false;
  }

  if (psm->dest_alpha_dirty)
  {
    // Destination alpha is only enabled if alpha writes are enabled. Force entire uniform to zero
    // when disabled.
    u32 dstalpha = bpmem.blendmode.alpha_update && bpmem.dstalpha.enable &&
                           bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24 ?
                       bpmem.dstalpha.hex :
                       0;

    if (psm->constants.dstalpha != dstalpha)
    {
      psm->constants.dstalpha = dstalpha;
      psm->dirty = true;
    }
  }
}

void psm_set_tev_color(pixel_shader_manager_t* psm, int index, int component, s32 value)
{
  const s32* const c = psm->constants.colors[index];
  psm->constants.colors[index][component] = value;
  psm->dirty = true;

  PRIM_LOG("tev color%d: %d %d %d %d", index, c[0], c[1], c[2], c[3]);
}

void psm_set_tev_konst_color(pixel_shader_manager_t* psm, int index, int component, s32 value)
{
  const s32* const c = psm->constants.kcolors[index];
  psm->constants.kcolors[index][component] = value;
  psm->dirty = true;

  // Konst for ubershaders. We build the whole array on cpu so the gpu can do a single indirect
  // access.
  if (component != 3)  // Alpha doesn't included in the .rgb konsts
    psm->constants.konst[index + 12][component] = value;

  // .rrrr .gggg .bbbb .aaaa konsts
  psm->constants.konst[index + 16 + component * 4][0] = value;
  psm->constants.konst[index + 16 + component * 4][1] = value;
  psm->constants.konst[index + 16 + component * 4][2] = value;
  psm->constants.konst[index + 16 + component * 4][3] = value;

  PRIM_LOG("tev konst color%d: %d %d %d %d", index, c[0], c[1], c[2], c[3]);
}

void psm_set_tev_order(pixel_shader_manager_t* psm, int index, u32 order)
{
  if (psm->constants.pack2[index][0] != order)
  {
    psm->constants.pack2[index][0] = order;
    psm->dirty = true;
  }
}

void psm_set_tev_ksel(pixel_shader_manager_t* psm, int index, u32 ksel)
{
  if (psm->constants.pack2[index][1] != ksel)
  {
    psm->constants.pack2[index][1] = ksel;
    psm->dirty = true;
  }
}

void psm_set_tev_combiner(pixel_shader_manager_t* psm, int index, int alpha, u32 combiner)
{
  if (psm->constants.pack1[index][alpha] != combiner)
  {
    psm->constants.pack1[index][alpha] = combiner;
    psm->dirty = true;
  }
}

void psm_set_alpha(pixel_shader_manager_t* psm)
{
  psm->constants.alpha[0] = bpmem.alpha_test.ref0;
  psm->constants.alpha[1] = bpmem.alpha_test.ref1;
  psm->constants.alpha[3] = (s32)(bpmem.dstalpha.alpha);
  psm->dirty = true;
}

void psm_set_alpha_test_changed(pixel_shader_manager_t* psm)
{
  // Force alphaTest Uniform to zero if it will always pass.
  // (set an extra bit to distinguish from "never && never")
  // TODO: we could optimize this further and check the actual constants,
  // i.e. "a <= 0" and "a >= 255" will always pass.
  u32 alpha_test =
      alpha_test_result(bpmem.alpha_test) != ALPHA_TEST_PASS ? bpmem.alpha_test.hex | 1 << 31 : 0;
  if (psm->constants.alphaTest != alpha_test)
  {
    psm->constants.alphaTest = alpha_test;
    psm->dirty = true;
  }
}

void psm_set_tex_dims(pixel_shader_manager_t* psm, int texmapid, u32 width, u32 height)
{
  // TODO: move this check out to callee. There we could just call this function on texture changes
  // or better, use textureSize() in glsl
  if (psm->constants.texdims[texmapid][0] != width || psm->constants.texdims[texmapid][1] != height)
    psm->dirty = true;

  psm->constants.texdims[texmapid][0] = width;
  psm->constants.texdims[texmapid][1] = height;
}

void psm_set_sampler_state(pixel_shader_manager_t* psm, int texmapid, u32 tm0, u32 tm1)
{
  if (psm->constants.pack2[texmapid][2] != tm0 || psm->constants.pack2[texmapid][3] != tm1)
    psm->dirty = true;

  psm->constants.pack2[texmapid][2] = tm0;
  psm->constants.pack2[texmapid][3] = tm1;
}

void psm_set_ztexture_bias(pixel_shader_manager_t* psm)
{
  psm->constants.zbias[1][3] = bpmem.ztex1.bias;
  psm->dirty = true;
}

void psm_set_viewport_changed(pixel_shader_manager_t* psm)
{
  psm->viewport_changed = true;
  psm->fog_range_adjusted_changed =
      true;  // TODO: Shouldn't be necessary with an accurate fog range adjust implementation
}

void psm_set_efb_scale_changed(pixel_shader_manager_t* psm, float scalex, float scaley)
{
  psm->constants.efbscale[0] = 1.0f / scalex;
  psm->constants.efbscale[1] = 1.0f / scaley;
  psm->dirty = true;
}

void psm_set_zslope(pixel_shader_manager_t* psm, float dfdx, float dfdy, float f0)
{
  psm->constants.zslope[0] = dfdx;
  psm->constants.zslope[1] = dfdy;
  psm->constants.zslope[2] = f0;
  psm->dirty = true;
}

void psm_set_ind_tex_scale_changed(pixel_shader_manager_t* psm, bool high)
{
  psm->constants.indtexscale[high][0] = bpmem.texscale[high].ss0;
  psm->constants.indtexscale[high][1] = bpmem.texscale[high].ts0;
  psm->constants.indtexscale[high][2] = bpmem.texscale[high].ss1;
  psm->constants.indtexscale[high][3] = bpmem.texscale[high].ts1;
  psm->dirty = true;
}

void psm_set_ind_matrix_changed(pixel_shader_manager_t* psm, int matrixidx)
{
  const u8 scale = ind_mtx_scale(&bpmem.indmtx[matrixidx]);

  // xyz - static matrix
  // w - dynamic matrix scale / 128
  psm->constants.indtexmtx[2 * matrixidx][0] = bpmem.indmtx[matrixidx].col0.ma;
  psm->constants.indtexmtx[2 * matrixidx][1] = bpmem.indmtx[matrixidx].col1.mc;
  psm->constants.indtexmtx[2 * matrixidx][2] = bpmem.indmtx[matrixidx].col2.me;
  psm->constants.indtexmtx[2 * matrixidx][3] = 17 - scale;
  psm->constants.indtexmtx[2 * matrixidx + 1][0] = bpmem.indmtx[matrixidx].col0.mb;
  psm->constants.indtexmtx[2 * matrixidx + 1][1] = bpmem.indmtx[matrixidx].col1.md;
  psm->constants.indtexmtx[2 * matrixidx + 1][2] = bpmem.indmtx[matrixidx].col2.mf;
  psm->constants.indtexmtx[2 * matrixidx + 1][3] = 17 - scale;
  psm->dirty = true;

  PRIM_LOG("indmtx%d: scale=%u, mat=(%d %d %d; %d %d %d)", matrixidx, (unsigned)scale,
           bpmem.indmtx[matrixidx].col0.ma, bpmem.indmtx[matrixidx].col1.mc,
           bpmem.indmtx[matrixidx].col2.me, bpmem.indmtx[matrixidx].col0.mb,
           bpmem.indmtx[matrixidx].col1.md, bpmem.indmtx[matrixidx].col2.mf);
}

void psm_set_ztexture_type_changed(pixel_shader_manager_t* psm)
{
  switch (bpmem.ztex2.type)
  {
  case ZTEX_FORMAT_U8:
    psm->constants.zbias[0][0] = 0;
    psm->constants.zbias[0][1] = 0;
    psm->constants.zbias[0][2] = 0;
    psm->constants.zbias[0][3] = 1;
    break;
  case ZTEX_FORMAT_U16:
    psm->constants.zbias[0][0] = 1;
    psm->constants.zbias[0][1] = 0;
    psm->constants.zbias[0][2] = 0;
    psm->constants.zbias[0][3] = 256;
    break;
  case ZTEX_FORMAT_U24:
    psm->constants.zbias[0][0] = 65536;
    psm->constants.zbias[0][1] = 256;
    psm->constants.zbias[0][2] = 1;
    psm->constants.zbias[0][3] = 0;
    break;
  default:
    PanicAlert("Invalid ztex format %u", (unsigned)(bpmem.ztex2.type));
    break;
  }
  psm->dirty = true;
}

void psm_set_ztexture_op_changed(pixel_shader_manager_t* psm)
{
  psm->constants.ztex_op = bpmem.ztex2.op;
  psm->dirty = true;
}

void psm_set_tex_coord_changed(pixel_shader_manager_t* psm, u8 texmapid)
{
  const TCoordInfo* const tc = &bpmem.texcoords[texmapid];
  psm->constants.texdims[texmapid][2] = tc->s.scale_minus_1 + 1;
  psm->constants.texdims[texmapid][3] = tc->t.scale_minus_1 + 1;
  psm->dirty = true;
}

void psm_set_fog_color_changed(pixel_shader_manager_t* psm)
{
  psm->constants.fogcolor[0] = bpmem.fog.color.r;
  psm->constants.fogcolor[1] = bpmem.fog.color.g;
  psm->constants.fogcolor[2] = bpmem.fog.color.b;
  psm->dirty = true;
}

void psm_set_fog_param_changed(pixel_shader_manager_t* psm)
{
  psm->constants.fogf[0] = fog_params_a(&bpmem.fog);
  psm->constants.fogf[1] = fog_params_c(&bpmem.fog);
  psm->constants.fogi[1] = bpmem.fog.b_magnitude;
  psm->constants.fogi[3] = bpmem.fog.b_shift;
  psm->constants.fogParam3 = bpmem.fog.c_proj_fsel.hex;
  psm->dirty = true;
}

void psm_set_fog_range_adjust_changed(pixel_shader_manager_t* psm)
{
  psm->fog_range_adjusted_changed = true;

  if (psm->constants.fogRangeBase != bpmem.fogRange.Base.hex)
  {
    psm->constants.fogRangeBase = bpmem.fogRange.Base.hex;
    psm->dirty = true;
  }
}

void psm_set_gen_mode_changed(pixel_shader_manager_t* psm)
{
  psm->constants.genmode = bpmem.genMode.hex;
  psm->indirect_dirty = true;
  psm->dirty = true;
}

void psm_set_zmode_control(pixel_shader_manager_t* psm)
{
  u32 late_ztest = bp_emulated_z(&bpmem) == EMULATED_Z_LATE;
  u32 rgba6_format =
      (bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24 && !g_ActiveConfig.bForceTrueColor) ?
          1 :
          0;
  u32 dither = rgba6_format && bpmem.blendmode.dither;
  if (psm->constants.late_ztest != late_ztest || psm->constants.rgba6_format != rgba6_format ||
      psm->constants.dither != dither)
  {
    psm->constants.late_ztest = late_ztest;
    psm->constants.rgba6_format = rgba6_format;
    psm->constants.dither = dither;
    psm->dirty = true;
  }
  psm->dest_alpha_dirty = true;
}

void psm_set_blend_mode_changed(pixel_shader_manager_t* psm)
{
  const u32 dither = psm->constants.rgba6_format && bpmem.blendmode.dither;
  BlendingState state = {};
  if (psm->constants.dither != dither)
  {
    psm->constants.dither = dither;
    psm->dirty = true;
  }
  state = blending_state_from_bp(&bpmem);
  if (psm->constants.blend_enable != state.blend_enable)
  {
    psm->constants.blend_enable = state.blend_enable;
    psm->dirty = true;
  }
  if (psm->constants.blend_src_factor != state.src_factor)
  {
    psm->constants.blend_src_factor = state.src_factor;
    psm->dirty = true;
  }
  if (psm->constants.blend_src_factor_alpha != state.src_factor_alpha)
  {
    psm->constants.blend_src_factor_alpha = state.src_factor_alpha;
    psm->dirty = true;
  }
  if (psm->constants.blend_dst_factor != state.dst_factor)
  {
    psm->constants.blend_dst_factor = state.dst_factor;
    psm->dirty = true;
  }
  if (psm->constants.blend_dst_factor_alpha != state.dst_factor_alpha)
  {
    psm->constants.blend_dst_factor_alpha = state.dst_factor_alpha;
    psm->dirty = true;
  }
  if (psm->constants.blend_subtract != state.subtract)
  {
    psm->constants.blend_subtract = state.subtract;
    psm->dirty = true;
  }
  if (psm->constants.blend_subtract_alpha != state.subtract_alpha)
  {
    psm->constants.blend_subtract_alpha = state.subtract_alpha;
    psm->dirty = true;
  }
  if (psm->constants.logic_op_enable != state.logic_op_enable)
  {
    psm->constants.logic_op_enable = state.logic_op_enable;
    psm->dirty = true;
  }
  if (psm->constants.logic_op_mode != state.logic_mode)
  {
    psm->constants.logic_op_mode = state.logic_mode;
    psm->dirty = true;
  }
  psm->dest_alpha_dirty = true;
}

void psm_set_bounding_box_active(pixel_shader_manager_t* psm, bool active)
{
  const bool enable = active && g_ActiveConfig.bBBoxEnable;
  if (enable == (psm->constants.bounding_box != 0))
    return;

  psm->constants.bounding_box = active;
  psm->dirty = true;
}

void psm_do_state(pixel_shader_manager_t* psm, pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &psm->fog_range_adjusted_changed);
  pointer_wrap_do_bool(p, &psm->viewport_changed);
  pointer_wrap_do_bool(p, &psm->indirect_dirty);
  pointer_wrap_do_bool(p, &psm->dest_alpha_dirty);

  POINTER_WRAP_DO(p, psm->constants);

  /* from the GPU state, which is all loaded by now */
  if (pointer_wrap_is_read(p))
    psm_redo(psm);
}
