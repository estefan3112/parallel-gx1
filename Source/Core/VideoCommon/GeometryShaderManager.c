/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/GeometryShaderManager.h"

#include <math.h>
#include <string.h>
#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

#include "VideoCommon/VertexShaderManager.h"

static const u8 LINE_PT_TEX_OFFSETS[8] = {0, 16, 8, 4, 2, 1, 1, 1};

void gsm_init(geometry_shader_manager_t *gsm)
{
   memset(&gsm->constants, 0, sizeof(gsm->constants));

   /* the constants that are not 0 when bpmem is */
   gsm->viewport_changed = true;
   gsm->projection_changed = true;

   gsm->dirty = true;
}

/* After a state is loaded: what depends on settings is made again */
static void gsm_redo(geometry_shader_manager_t *gsm)
{
   gsm->projection_changed = true;
   /* uses the EFB scale */
   gsm_set_line_pt_width_changed(gsm);
   gsm->dirty = true;
}

static void gsm_set_vs_expand(geometry_shader_manager_t *gsm, VSExpand expand)
{
   if (gsm->constants.vs_expand != expand)
   {
      gsm->constants.vs_expand = expand;
      gsm->dirty = true;
   }
}

void gsm_set_constants(geometry_shader_manager_t *gsm, PrimitiveType prim)
{
   GeometryShaderConstants *const constants = &gsm->constants;
   if (gsm->projection_changed && g_ActiveConfig.stereo_mode != STEREO_MODE_OFF)
   {
      gsm->projection_changed = false;

      if (xfmem.projection.type == PROJECTION_TYPE_PERSPECTIVE)
      {
         const float offset = g_ActiveConfig.stereo_depth;
         constants->stereoparams[0] = g_ActiveConfig.bStereoSwapEyes ? offset : -offset;
         constants->stereoparams[1] = g_ActiveConfig.bStereoSwapEyes ? -offset : offset;
      }
      else
         constants->stereoparams[0] = constants->stereoparams[1] = 0;

      constants->stereoparams[2] = g_ActiveConfig.stereo_convergence;

      if (g_libretro_vr_camera.applied)
      {
         /* Move each eye onto its own headset frustum as well as separating it. The shader adds
          * hoffset * (w - convergence), so scaling the convergence keeps the separation's constant
          * term while hoffset gains the frustum offset. */
         const float offset = g_ActiveConfig.stereo_depth;
         const float eye_offset = g_libretro_vr_camera.eye_offset_x;
         const float left = eye_offset - offset;
         constants->stereoparams[0] = left;
         constants->stereoparams[1] = -left;
         constants->stereoparams[2] = fabsf(left) > 1e-6f ?
               g_ActiveConfig.stereo_convergence * -offset / left :
               0.0f;
      }
      else if (g_libretro_vr_camera.screen_applied)
      {
         /* 2D has w = 1, so this moves each eye's copy of the screen onto its own frustum. Both
          * eyes then see it in the same direction. */
         const float eye_offset = g_libretro_vr_camera.eye_offset_x;
         constants->stereoparams[0] = eye_offset;
         constants->stereoparams[1] = -eye_offset;
         constants->stereoparams[2] = 0.0f;
      }

      gsm->dirty = true;
   }

   if (video_config_vs_line_point_expand(&g_ActiveConfig))
   {
      if (prim == PRIMITIVE_TYPE_POINTS)
         gsm_set_vs_expand(gsm, VS_EXPAND_POINT);
      else if (prim == PRIMITIVE_TYPE_LINES)
         gsm_set_vs_expand(gsm, VS_EXPAND_LINE);
      else
         gsm_set_vs_expand(gsm, VS_EXPAND_NONE);
   }

   if (gsm->viewport_changed)
   {
      gsm->viewport_changed = false;

      constants->lineptparams[0] = 2.0f * xfmem.viewport.wd;
      constants->lineptparams[1] = -2.0f * xfmem.viewport.ht;

      gsm->dirty = true;
   }
}

void gsm_set_line_pt_width_changed(geometry_shader_manager_t *gsm)
{
   GeometryShaderConstants *const constants = &gsm->constants;
   constants->lineptparams[2] = bpmem.lineptwidth.linesize / 6.f;
   constants->lineptparams[3] = bpmem.lineptwidth.pointsize / 6.f;
   constants->texoffset[2] = LINE_PT_TEX_OFFSETS[bpmem.lineptwidth.lineoff];
   constants->texoffset[3] = LINE_PT_TEX_OFFSETS[bpmem.lineptwidth.pointoff];
   gsm->dirty = true;
}

void gsm_set_tex_coord_changed(geometry_shader_manager_t *gsm, u8 texmapid)
{
   GeometryShaderConstants *const constants = &gsm->constants;
   const TCoordInfo *const tc = &bpmem.texcoords[texmapid];
   const int bitmask = 1 << texmapid;
   constants->texoffset[0] &= ~bitmask;
   constants->texoffset[0] |= tc->s.line_offset << texmapid;
   constants->texoffset[1] &= ~bitmask;
   constants->texoffset[1] |= tc->s.point_offset << texmapid;
   gsm->dirty = true;
}

void gsm_do_state(geometry_shader_manager_t *gsm, pointer_wrap_t *p)
{
   pointer_wrap_do_bool(p, &gsm->projection_changed);
   pointer_wrap_do_bool(p, &gsm->viewport_changed);

   POINTER_WRAP_DO(p, gsm->constants);

   /* from the GPU state, which is all loaded by now */
   if (pointer_wrap_is_read(p))
      gsm_redo(gsm);
}
