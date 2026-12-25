/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/GXPipelineTypes.h"

#include "Common/Logging/LogC.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfigC.h"

/* Points and lines expanded to triangles in the vertex shader, which reads the vertices itself */
static void expand_in_vertex_shader(struct gx_pipeline_uid *uid)
{
   const struct gfx_vertex_decl *decl = &uid->vertex_format->decl;
   struct vertex_shader_uid_data *vs = &uid->vs_uid;
   const PrimitiveType primitive = g_backend_info.bSupportsPrimitiveRestart
      ? PRIMITIVE_TYPE_TRIANGLE_STRIP : PRIMITIVE_TYPE_TRIANGLES;
   int i;

   vs->position_has_3_elems = decl->position.components >= 3;
   for (i = 0; i < 8; i++)
   {
      if (decl->texcoords[i].enable)
         vs->texGenInfo[i].texcoord_elem_count = decl->texcoords[i].components;
   }
   vs->vs_expand = uid->rasterization_state.primitive == PRIMITIVE_TYPE_POINTS
      ? VS_EXPAND_POINT : VS_EXPAND_LINE;
   uid->vertex_format = NULL;
   uid->rasterization_state.primitive = primitive;
   uid->gs_uid.primitive_type = primitive;
}

void gx_pipeline_uid_apply_driver_bugs(struct gx_pipeline_uid *uid)
{
   struct pixel_shader_uid_data *ps = &uid->ps_uid;
   BlendingState blend = uid->blending_state;

   /* No need to force early depth test if you're not writing z */
   if (ps->ztest == EMULATED_Z_FORCED_EARLY && !uid->depth_state.update_enable)
      ps->ztest = EMULATED_Z_EARLY;

   /* If framebuffer fetch is available, we can emulate logic ops in the fragment shader and don't
    * need the below blend approximation */
   if (blend.logic_op_enable && !g_backend_info.bSupportsLogicOp
         && !g_backend_info.bSupportsFramebufferFetch)
   {
      if (!blending_state_approximation_is_exact(blend))
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Approximating logic op with blending, this will produce incorrect rendering.");
      if (blending_state_approximation_wants_shader(blend))
      {
         ps->emulate_logic_op_with_blend = true;
         ps->logic_op_mode = blend.logic_mode;
      }
      blending_state_approximate_logic_op(&blend);
   }

   /* A second blend source where it is not needed is left out: on drivers that don't support it
    * very well, and where the motion vectors are the second target, which it would go to */
   if (((!g_backend_info.bSupportsDualSourceBlend && g_backend_info.bSupportsFramebufferFetch)
            || driver_has_bug(DRIVER_BUG_BROKEN_DUAL_SOURCE_BLENDING)
            || shader_host_config_current().motion_vectors)
         && !blending_state_requires_dual_src(blend))
   {
      ps->no_dual_src = true;
      blend.use_dual_src = false;
   }

   if (g_backend_info.bSupportsFramebufferFetch)
   {
      bool fbfetch_blend = false;
      if ((driver_has_bug(DRIVER_BUG_BROKEN_DISCARD_WITH_EARLY_Z)
               || !g_backend_info.bSupportsEarlyZ)
            && ps->ztest == EMULATED_Z_FORCED_EARLY)
      {
         ps->ztest = EMULATED_Z_EARLY_WITH_FB_FETCH;
         ps->no_dual_src = true;
         fbfetch_blend = blend.blend_enable;
      }
      if (blend.logic_op_enable && !g_backend_info.bSupportsLogicOp)
         fbfetch_blend = true;
      if (blend.use_dual_src && !g_backend_info.bSupportsDualSourceBlend)
         fbfetch_blend = true;
      if (fbfetch_blend)
      {
         ps->no_dual_src = true;
         if (blend.logic_op_enable)
         {
            ps->logic_op_enable = true;
            ps->logic_op_mode = blend.logic_mode;
            blend.logic_op_enable = false;
         }
         if (blend.blend_enable)
         {
            ps->blend_enable = true;
            ps->blend_src_factor = blend.src_factor;
            ps->blend_src_factor_alpha = blend.src_factor_alpha;
            ps->blend_dst_factor = blend.dst_factor;
            ps->blend_dst_factor_alpha = blend.dst_factor_alpha;
            ps->blend_subtract = blend.subtract;
            ps->blend_subtract_alpha = blend.subtract_alpha;
            blend.blend_enable = false;
         }
      }
   }

   /* force dual src off if we can't support it */
   if (!g_backend_info.bSupportsDualSourceBlend)
   {
      ps->no_dual_src = true;
      blend.use_dual_src = false;
   }

   uid->blending_state = blend;

   /* ZCOMPLOC HACK:
    * The only way to emulate alpha test + early-z is to force early-z in the shader.
    * As this isn't available on all drivers and as we can't emulate this feature otherwise, we are
    * only able to choose which one we want to respect more.
    * Tests seem to have proven that writing depth even when the alpha test fails is more important
    * that a reliable alpha test, so we just force the alpha test to always succeed. At least this
    * seems to be less buggy. */
   if (ps->ztest == EMULATED_Z_FORCED_EARLY && !g_backend_info.bSupportsEarlyZ)
      ps->ztest = EMULATED_Z_EARLY_WITH_Z_COMPLOC_HACK;

   if (video_config_vs_line_point_expand(&g_ActiveConfig)
         && (uid->rasterization_state.primitive == PRIMITIVE_TYPE_POINTS
               || uid->rasterization_state.primitive == PRIMITIVE_TYPE_LINES))
      expand_in_vertex_shader(uid);
}
