// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexShaderManager.h"

#include <float.h>
#include <math.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Matrix.h"
#include "Common/PointerWrap.h"
#include "Core/System.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModActionData.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

// The identity view, unit scales and a 4:3 display; the rest zero
libretro_vr_camera_t g_libretro_vr_camera = {
    .view = {{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
              0.0f, 1.0f}},
    .scale_x = 1.0f,
    .scale_y = 1.0f,
    .display_aspect = 4.0f / 3.0f,
};

// The headset only replaces what is drawn to the screen. Render-to-texture passes such as shadows
// and reflections draw into smaller viewports and keep the game's projection.
static bool IsLibretroVRScreenViewport()
{
  return g_libretro_vr_camera.enabled && fabsf(2.0f * xfmem.viewport.wd) >= EFB_WIDTH * 0.75f &&
         fabsf(2.0f * xfmem.viewport.ht) >= EFB_HEIGHT * 0.5f;
}

static bool UseLibretroVRCamera()
{
  return IsLibretroVRScreenViewport() && xfmem.projection.type == ProjectionType::Perspective;
}

// Textured 2D such as menus and HUD. Untextured 2D (fades) and 2D drawn from a copy of the frame
// (bloom, blur) cover the scene, which fills the headset's view, so they stay full size.
static bool UseLibretroVRScreen()
{
  return IsLibretroVRScreenViewport() &&
         xfmem.projection.type == ProjectionType::Orthographic &&
         g_libretro_vr_camera.draw_textured && !g_libretro_vr_camera.draw_samples_copy;
}

static bool LibretroVRCameraChanged()
{
  const bool camera = UseLibretroVRCamera();
  const bool screen = UseLibretroVRScreen();
  return camera != g_libretro_vr_camera.applied ||
         screen != g_libretro_vr_camera.screen_applied ||
         ((camera || screen) && g_libretro_vr_camera.dirty);
}

void vsm_init(vertex_shader_manager_t* vsm)
{
  static const float identity[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};

  vsm->projection_graphics_mod_change = false;
  memset((void*)&vsm->constants, 0, sizeof(vsm->constants));
  memcpy(vsm->projection_matrix, identity, sizeof(vsm->projection_matrix));
  vsm->dirty = true;
}

/* The projection from XF into vsm->projection_matrix, and with the headset's view into @out */
static void vsm_load_projection(vertex_shader_manager_t* vsm, common_mat44_t* out)
{
  const float* const rawProjection = xfmem.projection.rawProjection;
  float* const proj = vsm->projection_matrix;
  LibretroVRCamera* const vr = &g_libretro_vr_camera;
  const bool use_vr_camera = UseLibretroVRCamera();
  const bool use_vr_screen = UseLibretroVRScreen();

  switch (xfmem.projection.type)
  {
  case ProjectionType::Perspective:
  {
    proj[0] = rawProjection[0] * g_ActiveConfig.fAspectRatioHackW;
    proj[1] = 0.0f;
    proj[2] = rawProjection[1] * g_ActiveConfig.fAspectRatioHackW;
    proj[3] = 0.0f;

    proj[4] = 0.0f;
    proj[5] = rawProjection[2] * g_ActiveConfig.fAspectRatioHackH;
    proj[6] = rawProjection[3] * g_ActiveConfig.fAspectRatioHackH;
    proj[7] = 0.0f;

    proj[8] = 0.0f;
    proj[9] = 0.0f;
    proj[10] = rawProjection[4];
    proj[11] = rawProjection[5];

    proj[12] = 0.0f;
    proj[13] = 0.0f;

    proj[14] = -1.0f;
    proj[15] = 0.0f;
  }
  break;

  case ProjectionType::Orthographic:
  {
    proj[0] = rawProjection[0];
    proj[1] = 0.0f;
    proj[2] = 0.0f;
    proj[3] = rawProjection[1];

    proj[4] = 0.0f;
    proj[5] = rawProjection[2];
    proj[6] = 0.0f;
    proj[7] = rawProjection[3];

    proj[8] = 0.0f;
    proj[9] = 0.0f;
    proj[10] = rawProjection[4];
    proj[11] = rawProjection[5];

    proj[12] = 0.0f;
    proj[13] = 0.0f;

    proj[14] = 0.0f;
    proj[15] = 1.0f;
  }
  break;

  default:
    ERROR_LOG(VIDEO, "Unknown projection type: %u", (unsigned)xfmem.projection.type);
  }

  PRIM_LOG("Projection: %g %g %g %g %g %g", (double)rawProjection[0], (double)rawProjection[1],
           (double)rawProjection[2], (double)rawProjection[3], (double)rawProjection[4],
           (double)rawProjection[5]);

  if (use_vr_camera)
  {
    /* the headset's field of view, keeping the sign of a mirrored projection */
    const float sign_x = rawProjection[0] < 0.0f ? -1.0f : 1.0f;
    const float sign_y = rawProjection[2] < 0.0f ? -1.0f : 1.0f;

    // Remember how wide the game's camera sees, for the 2D screen.
    vr->game_tan_x = 1.0f / fabsf(proj[0]);
    vr->game_tan_y = 1.0f / fabsf(proj[5]);

    proj[0] = vr->scale_x * sign_x;
    proj[2] = vr->offset_x * sign_x;
    proj[5] = vr->scale_y * sign_y;
    proj[6] = vr->offset_y * sign_y;
    vr->dirty = false;
  }
  else if (use_vr_screen)
  {
    // Full-screen 2D
    const float tan_x = vr->game_tan_x > 0.0f ? vr->game_tan_x : 0.58f;
    const float tan_y = vr->game_tan_y > 0.0f ? vr->game_tan_y : 0.58f / vr->display_aspect;
    const float scale_x = tan_x * vr->scale_x;
    const float scale_y = tan_y * vr->scale_y;
    proj[0] *= scale_x;
    proj[3] = proj[3] * scale_x - vr->offset_x;
    proj[5] *= scale_y;
    proj[7] = proj[7] * scale_y - vr->offset_y;
    vr->dirty = false;
  }
  // The per-eye stereo offsets depend on whether this projection uses the headset.
  if (use_vr_camera || use_vr_screen || vr->applied || vr->screen_applied)
    Core::System::GetInstance().GetGeometryShaderManager().projection_changed = true;
  vr->applied = use_vr_camera;
  vr->screen_applied = use_vr_screen;

  memcpy(out->data, proj, sizeof(vsm->projection_matrix));

  if (use_vr_camera)
    common_mat44_mul(out, &vr->view, out);
}

void vsm_set_projection_matrix(vertex_shader_manager_t* vsm, xf_state_t* xf_state)
{
  if (xf_state->projection_changed || LibretroVRCameraChanged())
  {
    common_mat44_t corrected_matrix;
    xf_state->projection_changed = false;
    vsm_load_projection(vsm, &corrected_matrix);
    memcpy(vsm->constants.projection, corrected_matrix.data, 4 * sizeof(float4));
  }
}

bool vsm_use_vertex_depth_range(void)
{
  // Backend has full support for unrestricted depth ranges including the ability to clamp the
  // final depth value to MAX_EFB_DEPTH.
  if (g_backend_info.bSupportsUnrestrictedDepthRange)
    return false;

  // We can't compute the depth range in the vertex shader if we don't support depth clamp.
  if (!g_backend_info.bSupportsDepthClamp)
    return false;

  // We need a full depth range if a ztexture is used.
  if (bpmem.ztex2.op != ZTexOp::Disabled && !bpmem.zcontrol.early_ztest)
    return true;

  // If an inverted depth range is unsupported, we also need to check if the range is inverted.
  if (!g_backend_info.bSupportsReversedDepthRange)
  {
    if (xfmem.viewport.zRange < 0.0f)
      return true;

    if (xfmem.viewport.zRange > xfmem.viewport.farZ)
      return true;
  }

  // If an oversized depth range or a ztexture is used, we need to calculate the depth range
  // in the vertex shader.
  return fabs(xfmem.viewport.zRange) > 16777215.0f || fabs(xfmem.viewport.farZ) > 16777215.0f;
}

/* A light's direction made unit length; what is not a number made 0, and what is infinite 1 */
static float vsm_sanitize(float f)
{
  /* TODO: Hardware testing is needed to confirm that this normalization is correct */
  if (f != f)
    return 0.0f;
  if (f > FLT_MAX)
    return 1.0f;
  if (f < -FLT_MAX)
    return -1.0f;
  return f;
}

static void vsm_set_light(VertexShaderConstants::Light* dstlight, const Light* light)
{
  double norm;

  // xfmem.light.color is packed as abgr in u8[4], so we have to swap the order
  dstlight->color[0] = light->color[3];
  dstlight->color[1] = light->color[2];
  dstlight->color[2] = light->color[1];
  dstlight->color[3] = light->color[0];

  dstlight->cosatt[0] = light->cosatt[0];
  dstlight->cosatt[1] = light->cosatt[1];
  dstlight->cosatt[2] = light->cosatt[2];

  if (fabs(light->distatt[0]) < 0.00001f && fabs(light->distatt[1]) < 0.00001f &&
      fabs(light->distatt[2]) < 0.00001f)
  {
    // dist attenuation, make sure not equal to 0!!!
    dstlight->distatt[0] = .00001f;
  }
  else
  {
    dstlight->distatt[0] = light->distatt[0];
  }
  dstlight->distatt[1] = light->distatt[1];
  dstlight->distatt[2] = light->distatt[2];

  dstlight->pos[0] = light->dpos[0];
  dstlight->pos[1] = light->dpos[1];
  dstlight->pos[2] = light->dpos[2];

  norm = (double)light->ddir[0] * (double)light->ddir[0] +
         (double)light->ddir[1] * (double)light->ddir[1] +
         (double)light->ddir[2] * (double)light->ddir[2];
  norm = 1.0 / sqrt(norm);
  dstlight->dir[0] = vsm_sanitize((float)(light->ddir[0] * norm));
  dstlight->dir[1] = vsm_sanitize((float)(light->ddir[1] * norm));
  dstlight->dir[2] = vsm_sanitize((float)(light->ddir[2] * norm));
}

static void vsm_set_viewport(vertex_shader_manager_t* vsm)
{
  VertexShaderConstants* const constants = &vsm->constants;
  // The console GPU places the pixel center at 7/12 unless antialiasing
  // is enabled, while D3D and OpenGL place it at 0.5. See the comment
  // in VertexShaderGen.cpp for details.
  // NOTE: If we ever emulate antialiasing, the sample locations set by
  // BP registers 0x01-0x04 need to be considered here.
  const float pixel_center_correction = 7.0f / 12.0f - 0.5f;
  const bool bUseVertexRounding = video_config_vertex_rounding(&g_ActiveConfig);
  const float viewport_width = bUseVertexRounding ?
                                   (2.f * xfmem.viewport.wd) :
                                   g_framebuffer_manager->EFBToScaledXf(2.f * xfmem.viewport.wd);
  const float viewport_height = bUseVertexRounding ?
                                    (2.f * xfmem.viewport.ht) :
                                    g_framebuffer_manager->EFBToScaledXf(2.f * xfmem.viewport.ht);
  const float pixel_size_x = 2.f / viewport_width;
  const float pixel_size_y = 2.f / viewport_height;
  constants->pixelcentercorrection[0] = pixel_center_correction * pixel_size_x;
  constants->pixelcentercorrection[1] = pixel_center_correction * pixel_size_y;

  // By default we don't change the depth value at all in the vertex shader.
  constants->pixelcentercorrection[2] = 1.0f;
  constants->pixelcentercorrection[3] = 0.0f;

  constants->viewport[0] = (2.f * xfmem.viewport.wd);
  constants->viewport[1] = (2.f * xfmem.viewport.ht);

  if (vsm_use_vertex_depth_range())
  {
    // Oversized depth ranges are handled in the vertex shader. We need to reverse
    // the far value to use the reversed-Z trick.
    if (g_backend_info.bSupportsReversedDepthRange)
    {
      // Sometimes the console also tries to use the reversed-Z trick. We can only do
      // that with the expected accuracy if the backend can reverse the depth range.
      constants->pixelcentercorrection[2] = fabs(xfmem.viewport.zRange) / 16777215.0f;
      if (xfmem.viewport.zRange < 0.0f)
        constants->pixelcentercorrection[3] = xfmem.viewport.farZ / 16777215.0f;
      else
        constants->pixelcentercorrection[3] = 1.0f - xfmem.viewport.farZ / 16777215.0f;
    }
    else
    {
      // For backends that don't support reversing the depth range we can still render
      // cases where the console uses the reversed-Z trick. But we simply can't provide
      // the expected accuracy, which might result in z-fighting.
      constants->pixelcentercorrection[2] = xfmem.viewport.zRange / 16777215.0f;
      constants->pixelcentercorrection[3] = 1.0f - xfmem.viewport.farZ / 16777215.0f;
    }
  }

  vsm->dirty = true;
  BPFunctions::SetScissorAndViewport(g_framebuffer_manager, bpmem.scissorTL, bpmem.scissorBR,
                                     bpmem.scissorOffset, xfmem.viewport);
}

static void vsm_set_projection(vertex_shader_manager_t* vsm, const char* const* textures,
                               u32 num_textures, xf_state_t* xf_state)
{
  // the mod manager's action lists, lent: the projection's, then each texture's
  GraphicsModActionList projection_actions[1 + 8];
  u32 num_projection_actions = 0;
  bool have_projection_actions = false;
  u32 i, a;
  if (g_ActiveConfig.bGraphicMods)
  {
    projection_actions[num_projection_actions++] =
        g_graphics_mod_manager->GetProjectionActions(xfmem.projection.type);
    for (i = 0; i < num_textures && i < 8; i++)
    {
      projection_actions[num_projection_actions++] =
          g_graphics_mod_manager->GetProjectionTextureActions(xfmem.projection.type, textures[i]);
    }
    for (i = 0; i < num_projection_actions; i++)
      have_projection_actions = have_projection_actions || projection_actions[i].count != 0;
  }

  if (xf_state->projection_changed || have_projection_actions ||
      vsm->projection_graphics_mod_change || LibretroVRCameraChanged())
  {
    common_mat44_t corrected_matrix;
    GraphicsModActionData::Projection projection;
    xf_state->projection_changed = false;
    vsm->projection_graphics_mod_change = have_projection_actions;

    vsm_load_projection(vsm, &corrected_matrix);

    projection.matrix = &corrected_matrix;
    for (i = 0; i < num_projection_actions; i++)
    {
      for (a = 0; a < projection_actions[i].count; a++)
        projection_actions[i].actions[a]->OnProjection(&projection);
    }

    memcpy(vsm->constants.projection, corrected_matrix.data, 4 * sizeof(float4));
    vsm->dirty = true;
  }
}

// Syncs the shader constant buffers with xfmem
void vsm_set_constants(vertex_shader_manager_t* vsm, const char* const* textures,
                       u32 num_textures, xf_state_t* xf_state)
{
  VertexShaderConstants* const constants = &vsm->constants;
  const int* const transform_changed = xf_state->minmax_transform_matrices_changed;
  const int* const normal_changed = xf_state->minmax_normal_matrices_changed;
  const int* const post_changed = xf_state->minmax_post_transform_matrices_changed;
  const int* const light_changes = xf_state->minmax_lights_changed;
  int i;

  if (constants->missing_color_hex != g_ActiveConfig.iMissingColorValue)
  {
    const float a = (g_ActiveConfig.iMissingColorValue) & 0xFF;
    const float b = (g_ActiveConfig.iMissingColorValue >> 8) & 0xFF;
    const float g = (g_ActiveConfig.iMissingColorValue >> 16) & 0xFF;
    const float r = (g_ActiveConfig.iMissingColorValue >> 24) & 0xFF;
    constants->missing_color_hex = g_ActiveConfig.iMissingColorValue;
    constants->missing_color_value[0] = r / 255;
    constants->missing_color_value[1] = g / 255;
    constants->missing_color_value[2] = b / 255;
    constants->missing_color_value[3] = a / 255;

    vsm->dirty = true;
  }

  if (transform_changed[0] >= 0)
  {
    const int startn = transform_changed[0] / 4;
    const int endn = (transform_changed[1] + 3) / 4;
    memcpy(constants->transformmatrices[startn], &xfmem.posMatrices[startn * 4],
           (endn - startn) * sizeof(float4));
    vsm->dirty = true;
    xf_state_reset_range(xf_state->minmax_transform_matrices_changed);
  }

  if (normal_changed[0] >= 0)
  {
    const int startn = normal_changed[0] / 3;
    const int endn = (normal_changed[1] + 2) / 3;
    for (i = startn; i < endn; i++)
      memcpy(constants->normalmatrices[i], &xfmem.normalMatrices[3 * i], 12);
    vsm->dirty = true;
    xf_state_reset_range(xf_state->minmax_normal_matrices_changed);
  }

  if (post_changed[0] >= 0)
  {
    const int startn = post_changed[0] / 4;
    const int endn = (post_changed[1] + 3) / 4;
    memcpy(constants->posttransformmatrices[startn], &xfmem.postMatrices[startn * 4],
           (endn - startn) * sizeof(float4));
    vsm->dirty = true;
    xf_state_reset_range(xf_state->minmax_post_transform_matrices_changed);
  }

  if (light_changes[0] >= 0)
  {
    // lights don't have a 1 to 1 mapping, the color component needs to be converted to 4 floats
    const int istart = light_changes[0] / 0x10;
    const int iend = (light_changes[1] + 15) / 0x10;

    for (i = istart; i < iend; ++i)
      vsm_set_light(&constants->lights[i], &xfmem.lights[i]);
    vsm->dirty = true;

    xf_state_reset_range(xf_state->minmax_lights_changed);
  }

  for (i = 0; i < 4; i++)
  {
    u32 data;
    if (!(xf_state->materials_changed & (1u << i)))
      continue;
    data = i >= 2 ? xfmem.matColor[i - 2] : xfmem.ambColor[i];
    constants->materials[i][0] = (data >> 24) & 0xFF;
    constants->materials[i][1] = (data >> 16) & 0xFF;
    constants->materials[i][2] = (data >> 8) & 0xFF;
    constants->materials[i][3] = data & 0xFF;
    vsm->dirty = true;
  }
  xf_state->materials_changed = 0;

  if (xf_state->pos_normal_matrix_changed)
  {
    const float* const pos =
        &xfmem.posMatrices[g_main_cp_state.matrix_index_a.PosNormalMtxIdx * 4];
    const float* const norm =
        &xfmem.normalMatrices[3 * (g_main_cp_state.matrix_index_a.PosNormalMtxIdx & 31)];
    xf_state->pos_normal_matrix_changed = false;

    memcpy(constants->posnormalmatrix, pos, 3 * sizeof(float4));
    memcpy(constants->posnormalmatrix[3], norm, 3 * sizeof(float));
    memcpy(constants->posnormalmatrix[4], norm + 3, 3 * sizeof(float));
    memcpy(constants->posnormalmatrix[5], norm + 6, 3 * sizeof(float));
    vsm->dirty = true;
  }

  if (xf_state->tex_matrices_changed[0])
  {
    const u32 idx[4] = {g_main_cp_state.matrix_index_a.Tex0MtxIdx,
                        g_main_cp_state.matrix_index_a.Tex1MtxIdx,
                        g_main_cp_state.matrix_index_a.Tex2MtxIdx,
                        g_main_cp_state.matrix_index_a.Tex3MtxIdx};
    xf_state->tex_matrices_changed[0] = false;
    for (i = 0; i < 4; ++i)
      memcpy(constants->texmatrices[3 * i], &xfmem.posMatrices[idx[i] * 4], 3 * sizeof(float4));
    vsm->dirty = true;
  }

  if (xf_state->tex_matrices_changed[1])
  {
    const u32 idx[4] = {g_main_cp_state.matrix_index_b.Tex4MtxIdx,
                        g_main_cp_state.matrix_index_b.Tex5MtxIdx,
                        g_main_cp_state.matrix_index_b.Tex6MtxIdx,
                        g_main_cp_state.matrix_index_b.Tex7MtxIdx};
    xf_state->tex_matrices_changed[1] = false;
    for (i = 0; i < 4; ++i)
    {
      memcpy(constants->texmatrices[3 * i + 12], &xfmem.posMatrices[idx[i] * 4],
             3 * sizeof(float4));
    }
    vsm->dirty = true;
  }

  if (xf_state->viewport_changed)
  {
    xf_state->viewport_changed = false;
    vsm_set_viewport(vsm);
  }

  vsm_set_projection(vsm, textures, num_textures, xf_state);

  if (xf_state->tex_mtx_info_changed)
  {
    xf_state->tex_mtx_info_changed = false;
    constants->xfmem_dualTexInfo = xfmem.dualTexTrans.enabled;
    for (i = 0; i < (int)(sizeof(xfmem.texMtxInfo) / sizeof(xfmem.texMtxInfo[0])); i++)
      constants->xfmem_pack1[i][0] = xfmem.texMtxInfo[i].hex;
    for (i = 0; i < (int)(sizeof(xfmem.postMtxInfo) / sizeof(xfmem.postMtxInfo[0])); i++)
      constants->xfmem_pack1[i][1] = xfmem.postMtxInfo[i].hex;

    vsm->dirty = true;
  }

  if (xf_state->lighting_config_changed)
  {
    xf_state->lighting_config_changed = false;

    for (i = 0; i < 2; i++)
    {
      constants->xfmem_pack1[i][2] = xfmem.color[i].hex;
      constants->xfmem_pack1[i][3] = xfmem.alpha[i].hex;
    }
    constants->xfmem_numColorChans = xfmem.numChan.numColorChans;
    vsm->dirty = true;
  }
}

void vsm_transform_to_clip_space(const vertex_shader_manager_t* vsm, const float* data,
                                 float* out, u32 mtx_idx)
{
  const float* const world_matrix = &xfmem.posMatrices[(mtx_idx & 0x3f) * 4];
  const float* const proj_matrix = vsm->projection_matrix;

  const float t[3] = {data[0] * world_matrix[0] + data[1] * world_matrix[1] +
                          data[2] * world_matrix[2] + world_matrix[3],
                      data[0] * world_matrix[4] + data[1] * world_matrix[5] +
                          data[2] * world_matrix[6] + world_matrix[7],
                      data[0] * world_matrix[8] + data[1] * world_matrix[9] +
                          data[2] * world_matrix[10] + world_matrix[11]};

  out[0] = t[0] * proj_matrix[0] + t[1] * proj_matrix[1] + t[2] * proj_matrix[2] + proj_matrix[3];
  out[1] = t[0] * proj_matrix[4] + t[1] * proj_matrix[5] + t[2] * proj_matrix[6] + proj_matrix[7];
  out[2] = t[0] * proj_matrix[8] + t[1] * proj_matrix[9] + t[2] * proj_matrix[10] + proj_matrix[11];
  out[3] =
      t[0] * proj_matrix[12] + t[1] * proj_matrix[13] + t[2] * proj_matrix[14] + proj_matrix[15];
}

/* Savestates carry a free look camera after the projection: written as one
 * at rest, its six-axis kind, and read past whichever kind was saved. */
static void DoCameraState(pointer_wrap_t* p)
{
  bool present = true;
  int kind = 0;
  float speed = 60.0f;
  float fov_x = 1.0f;
  float fov_y = 1.0f;

  pointer_wrap_do_bool(p, &present);
  if (!present)
    return;
  POINTER_WRAP_DO(p, kind);
  POINTER_WRAP_DO(p, speed);
  POINTER_WRAP_DO(p, fov_x);
  POINTER_WRAP_DO(p, fov_y);
  if (kind == 1 || kind == 2)
  {
    common_vec3_t rotation{};
    common_quat_t rotate_quat = common_quat_identity();
    POINTER_WRAP_DO(p, rotation);
    POINTER_WRAP_DO(p, rotate_quat);
    if (kind == 1)
    {
      common_vec3_t position{};
      POINTER_WRAP_DO(p, position);
    }
    else
    {
      float distance = 0.0f;
      POINTER_WRAP_DO(p, distance);
    }
  }
  else
  {
    common_mat44_t view = common_mat44_identity();
    POINTER_WRAP_DO(p, view);
  }
}

void vsm_do_state(vertex_shader_manager_t* vsm, pointer_wrap_t* p)
{
  pointer_wrap_do(p, vsm->projection_matrix, sizeof(vsm->projection_matrix));
  DoCameraState(p);

  POINTER_WRAP_DO(p, vsm->constants);

  if (pointer_wrap_is_read(p))
    vsm->dirty = true;
}
