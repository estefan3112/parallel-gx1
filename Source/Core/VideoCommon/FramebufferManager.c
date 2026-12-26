/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/FramebufferManager.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/SystemC.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"

#define EFB_WIDTH GFX_NATIVE_EFB_WIDTH
#define EFB_HEIGHT GFX_NATIVE_EFB_HEIGHT

/* The most vertices poked in one batch: a poke is 6 at most */
#define MAX_POKE_VERTICES 32768

struct fbm_poke_vertex
{
   float position[4];
   u32   color;
};

struct fbm_cache_tile
{
   bool present;
   /* a bit for each of the last frames the game read it in, the latest lowest */
   u8   frame_access_mask;
};

struct framebuffer_manager g_fbm;

static void fbm_alert(const char *message)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, "%s",
         message);
}

/* Frees one of the EFB's own, and forgets it */
static void drop_texture(struct gfx_texture **texture)
{
   gfx_texture_delete(*texture);
   *texture = NULL;
}

static void drop_framebuffer(struct gfx_framebuffer **framebuffer)
{
   gfx_framebuffer_delete(*framebuffer);
   *framebuffer = NULL;
}

static void drop_pipeline(struct gfx_pipeline **pipeline)
{
   gfx_pipeline_delete(*pipeline);
   *pipeline = NULL;
}

static bool is_multisampled(void)
{
   return g_fbm.color->config.samples > 1;
}

u32 fbm_color_format(void)
{
   /* The EFB can be set to different pixel formats by the game through the BPMEM_ZCOMPARE register
    * (which should probably have a different name). They are:
    * - 24-bit RGB (8-bit components) with 24-bit Z
    * - 24-bit RGBA (6-bit components) with 24-bit Z
    * - Multisampled 16-bit RGB (5-6-5 format) with 16-bit Z
    * We only use one EFB format here: 32-bit ARGB with 32-bit Z.
    * Multisampling depends on user settings.
    * The distinction becomes important for certain operations, i.e. the alpha channel should be
    * ignored if the EFB does not have one. */
   return GFX_TEXFMT_RGBA8;
}

u32 fbm_depth_format(void)
{
   /* 32-bit depth clears are broken in the Adreno Vulkan driver, and have no effect. To work around
    * this, we use a D24_S8 buffer instead, which results in a loss of accuracy. We still resolve
    * this to a R32F texture, as there is no 24-bit format. */
   return driver_has_bug(DRIVER_BUG_BROKEN_D32F_CLEAR) ? GFX_TEXFMT_D24_S8 : GFX_TEXFMT_D32F;
}

u32 fbm_depth_copy_format(void)
{
   return GFX_TEXFMT_R32F;
}

FramebufferState fbm_framebuffer_state(void)
{
   FramebufferState state;
   state.hex = 0;
   state.color_texture_format = g_fbm.color->config.format;
   state.depth_texture_format = g_fbm.depth->config.format;
   state.per_sample_shading = is_multisampled() && g_ActiveConfig.bSSAA;
   state.samples = g_fbm.color->config.samples;
   state.motion_vectors = g_fbm.motion_vectors != NULL;
   return state;
}

float fbm_scale_xf(float x)
{
   return x * ((float)fbm_width() / (float)EFB_WIDTH);
}

float fbm_scale_yf(float y)
{
   return y * ((float)fbm_height() / (float)EFB_HEIGHT);
}

struct gfx_rect fbm_scale_rect(const struct gfx_rect *rect)
{
   return gfx_rect_make(fbm_scale(rect->left), fbm_scale(rect->top), fbm_scale(rect->right),
         fbm_scale(rect->bottom));
}

/* What utility drawing over the EFB, or over a texture of a format, is done with */
static struct gfx_pipeline_config utility_config(FramebufferState framebuffer)
{
   struct gfx_pipeline_config config;
   config.vertex_format = NULL;
   config.vertex_shader = NULL;
   config.geometry_shader = NULL;
   config.pixel_shader = NULL;
   config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
   config.depth = depth_state_no_test().hex;
   config.blending = blending_state_no_blend().hex;
   config.framebuffer = framebuffer.hex;
   config.usage = GFX_PIPELINE_UTILITY;
   return config;
}

/* A geometry shader only where there is a layer for each eye */
static const struct gfx_shader *texcoord_geometry_shader(void)
{
   return fbm_layers() > 1 ? shader_cache_texcoord_geometry_shader() : NULL;
}

static const struct gfx_shader *color_geometry_shader(void)
{
   return fbm_layers() > 1 ? shader_cache_color_geometry_shader() : NULL;
}

/* The pipeline of a pixel shader built for it alone; NULL when either is not made */
static struct gfx_pipeline *pipeline_with_shader(struct gfx_pipeline_config *config,
      shader_build_fn build, const void *arg, const char *name)
{
   struct gfx_shader *shader = gfx_create_shader_from_build(GFX_STAGE_PIXEL, build, arg, name);
   struct gfx_pipeline *pipeline;
   if (!shader)
      return NULL;
   config->pixel_shader = shader;
   pipeline = gfx_create_pipeline(config, NULL, 0);
   gfx_shader_delete(shader);
   return pipeline;
}

/* The scale, and the EFB's size with it */
static void set_scale(int efb_scale, u32 *width, u32 *height)
{
   const u32 most = MAX(g_backend_info.MaxTextureSize / EFB_WIDTH, 1u);
   const u32 scale = efb_scale == EFB_SCALE_AUTO_INTEGRAL
      ? presenter_auto_integral_scale() : (u32)MAX(efb_scale, 1);

   g_fbm.scale = MIN(MAX(scale, 1u), most);
   *width = EFB_WIDTH * g_fbm.scale;
   *height = EFB_HEIGHT * g_fbm.scale;
}

/* The ring the depth and motion vectors are lent from: the EFB's own pair its first, and as many
 * more as there is memory for */
static void create_lend_ring(const struct gfx_texture_config *depth_config)
{
   g_fbm.lend[0].depth = g_fbm.depth;
   g_fbm.lend[0].motion_vectors = g_fbm.motion_vectors;
   g_fbm.lend[0].framebuffers[0] = g_fbm.framebuffer;
   g_fbm.lend[0].framebuffers[1] = g_fbm.convert_framebuffer;
   for (g_fbm.lend_slots = 1; g_fbm.lend_slots < FBM_LEND_SLOTS; g_fbm.lend_slots++)
   {
      struct fbm_lend_slot *slot = &g_fbm.lend[g_fbm.lend_slots];
      slot->depth = gfx_create_texture(depth_config, "EFB depth texture");
      slot->motion_vectors =
         gfx_create_texture(&g_fbm.motion_vectors->config, "EFB motion vector texture");
      if (slot->depth && slot->motion_vectors)
      {
         slot->framebuffers[0] =
            gfx_create_framebuffer_mv(g_fbm.color, slot->depth, slot->motion_vectors);
         slot->framebuffers[1] =
            gfx_create_framebuffer_mv(g_fbm.convert_color, slot->depth, slot->motion_vectors);
      }
      if (!slot->framebuffers[0] || !slot->framebuffers[1])
      {
         drop_framebuffer(&slot->framebuffers[0]);
         drop_framebuffer(&slot->framebuffers[1]);
         drop_texture(&slot->depth);
         drop_texture(&slot->motion_vectors);
         break;
      }
      /* drawn over first by the copy that lends to it, which clears the depth and motion */
   }
}

/* Drawn for the temporal upscaler: its motion vectors beside the colour, in both framebuffers as
 * the depth is (Upscaler.h). Where the backend makes none, the frames are drawn as they always
 * are. */
static void create_motion_vectors(const struct gfx_texture_config *color_config,
      const struct gfx_texture_config *depth_config)
{
   struct gfx_texture_config config = *color_config;
   config.format = GFX_TEXFMT_RG16F;
   g_fbm.motion_vectors = gfx_create_texture(&config, "EFB motion vector texture");
   if (!g_fbm.motion_vectors)
      return;

   g_fbm.framebuffer =
      gfx_create_framebuffer_mv(g_fbm.color, g_fbm.depth, g_fbm.motion_vectors);
   g_fbm.convert_framebuffer =
      gfx_create_framebuffer_mv(g_fbm.convert_color, g_fbm.depth, g_fbm.motion_vectors);
   if (g_fbm.framebuffer && g_fbm.convert_framebuffer)
   {
      create_lend_ring(depth_config);
      return;
   }
   drop_framebuffer(&g_fbm.framebuffer);
   drop_framebuffer(&g_fbm.convert_framebuffer);
   drop_texture(&g_fbm.motion_vectors);
}

/* The single sampled textures the EFB is resolved to */
static bool create_resolve_textures(const struct gfx_texture_config *color_config,
      const struct gfx_texture_config *depth_config)
{
   struct gfx_texture_config config = *color_config;
   const bool partial = g_backend_info.bSupportsPartialMultisampleResolve;

   if (is_multisampled())
   {
      config.samples = 1;
      config.flags = partial ? 0 : GFX_TEXFLAG_RENDER_TARGET;
      g_fbm.resolved_color = gfx_create_texture(&config, "EFB color resolve texture");
      if (!g_fbm.resolved_color)
         return false;
      if (!partial)
      {
         g_fbm.resolve_color_framebuffer = gfx_create_framebuffer(g_fbm.resolved_color, NULL);
         if (!g_fbm.resolve_color_framebuffer)
            return false;
      }
   }

   /* The depth is drawn to a format it can be copied from */
   config = *depth_config;
   config.samples = 1;
   config.format = fbm_depth_copy_format();
   g_fbm.resolved_depth = gfx_create_texture(&config, "EFB depth resolve texture");
   if (!g_fbm.resolved_depth)
      return false;
   g_fbm.resolve_depth_framebuffer = gfx_create_framebuffer(g_fbm.resolved_depth, NULL);
   return g_fbm.resolve_depth_framebuffer != NULL;
}

static float far_depth(void)
{
   return g_backend_info.bSupportsReversedDepthRange ? 1.0f : 0.0f;
}

static bool create_efb(int efb_scale)
{
   const u32 layers = g_ActiveConfig.stereo_mode != STEREO_MODE_OFF ? 2 : 1;
   struct gfx_texture_config color_config;
   struct gfx_texture_config depth_config;
   u32 width, height;

   set_scale(efb_scale, &width, &height);
   color_config = gfx_texture_config_make(width, height, 1, layers, g_ActiveConfig.iMultisamples,
         fbm_color_format(), GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
   depth_config = color_config;
   depth_config.format = fbm_depth_format();

   /* We need a second texture to swap with for changing pixel formats */
   g_fbm.color = gfx_create_texture(&color_config, "EFB color texture");
   g_fbm.depth = gfx_create_texture(&depth_config, "EFB depth texture");
   g_fbm.convert_color = gfx_create_texture(&color_config, "EFB convert color texture");
   if (!g_fbm.color || !g_fbm.depth || !g_fbm.convert_color)
      return false;

   if (shader_host_config_current().motion_vectors)
      create_motion_vectors(&color_config, &depth_config);
   if (!g_fbm.framebuffer)
   {
      g_fbm.framebuffer = gfx_create_framebuffer(g_fbm.color, g_fbm.depth);
      g_fbm.convert_framebuffer = gfx_create_framebuffer(g_fbm.convert_color, g_fbm.depth);
      if (!g_fbm.framebuffer || !g_fbm.convert_framebuffer)
         return false;
   }

   if (!create_resolve_textures(&color_config, &depth_config))
      return false;

   /* Clear the renderable textures out. */
   gfx_set_and_clear_framebuffer(g_fbm.framebuffer, NULL, far_depth());

   /* The pixel shaders have the scale as a constant */
   psm_redo(core_system_pixel_shader_manager(core_system_instance()));
   return true;
}

static void destroy_efb(void)
{
   u32 i;
   /* the ring but the EFB's own, deleted below */
   for (i = 0; i < g_fbm.lend_slots; i++)
   {
      struct fbm_lend_slot *slot = &g_fbm.lend[i];
      if (slot->depth != g_fbm.depth)
      {
         gfx_framebuffer_delete(slot->framebuffers[0]);
         gfx_framebuffer_delete(slot->framebuffers[1]);
         gfx_texture_delete(slot->depth);
         gfx_texture_delete(slot->motion_vectors);
      }
   }
   memset(g_fbm.lend, 0, sizeof(g_fbm.lend));
   g_fbm.lend_slots = 0;
   g_fbm.lend_current = 0;
   g_fbm.color_swapped = false;
   drop_framebuffer(&g_fbm.framebuffer);
   drop_framebuffer(&g_fbm.convert_framebuffer);
   drop_framebuffer(&g_fbm.resolve_color_framebuffer);
   drop_framebuffer(&g_fbm.resolve_depth_framebuffer);
   drop_texture(&g_fbm.color);
   drop_texture(&g_fbm.convert_color);
   drop_texture(&g_fbm.depth);
   drop_texture(&g_fbm.motion_vectors);
   drop_texture(&g_fbm.resolved_color);
   drop_texture(&g_fbm.resolved_depth);
}

bool fbm_lend(const struct gfx_rect *rect, bool depth_cleared, u32 busy, s8 *slot,
      u32 *generation)
{
   const u32 slots = g_fbm.lend_slots;
   const int width = (int)fbm_width();
   const int height = (int)fbm_height();
   const struct gfx_rect copied = fbm_scale_rect(rect);
   const struct fbm_lend_slot *from;
   struct fbm_lend_slot *to;
   struct gfx_rect kept[2];
   u32 num_kept = 0;
   u32 next = 0;
   u32 i, layer;

   /* the free one lent longest ago: the copies not shown yet keep theirs longest */
   for (i = 1; i < slots; i++)
   {
      next = (g_fbm.lend_current + i) % slots;
      if (!(busy & (1u << next)))
         break;
   }
   if (i >= slots)
      return false;

   from = &g_fbm.lend[g_fbm.lend_current];
   to = &g_fbm.lend[next];
   *slot = (s8)g_fbm.lend_current;
   *generation = from->generation;

   /* what is not cleared keeps its depth: everything, or what the copy leaves out, to the right of
    * it, then below; Direct3D copies a depth texture only whole */
   if (!depth_cleared || g_backend_info.api_type == API_TYPE_D3D)
      kept[num_kept++] = gfx_rect_make(0, 0, width, height);
   else
   {
      if (copied.right < width)
         kept[num_kept++] = gfx_rect_make(copied.right, 0, width, copied.bottom);
      if (copied.bottom < height)
         kept[num_kept++] = gfx_rect_make(0, copied.bottom, width, height);
   }
   if (num_kept)
   {
      fbm_flush_pokes();
      gfx_texture_finished_rendering(from->depth);
      for (i = 0; i < num_kept; i++)
      {
         for (layer = 0; layer < fbm_layers(); layer++)
            gfx_texture_copy_rectangle(to->depth, from->depth, &kept[i], layer, 0, &kept[i],
                  layer, 0);
      }
   }

   to->generation++;
   g_fbm.lend_current = next;
   g_fbm.depth = to->depth;
   g_fbm.motion_vectors = to->motion_vectors;
   g_fbm.framebuffer = to->framebuffers[g_fbm.color_swapped];
   g_fbm.convert_framebuffer = to->framebuffers[!g_fbm.color_swapped];

   fbm_bind();
   fbm_flag_peeks_out_of_date();
   return true;
}

bool fbm_lent(s8 slot, u32 generation, struct gfx_texture **depth,
      struct gfx_texture **motion_vectors)
{
   const struct fbm_lend_slot *lent;
   if (slot < 0 || (u32)slot >= g_fbm.lend_slots || (u32)slot == g_fbm.lend_current)
      return false;
   lent = &g_fbm.lend[slot];
   if (lent->generation != generation)
      return false;
   *depth = lent->depth;
   *motion_vectors = lent->motion_vectors;
   return true;
}

/* Draws a texture over the same region of a framebuffer of its size; begun and ended here */
static void draw_over(struct gfx_framebuffer *dst, const struct gfx_pipeline *pipeline,
      struct gfx_texture *src, struct gfx_rect region)
{
   gfx_begin_utility_drawing();
   gfx_texture_finished_rendering(src);
   gfx_set_and_discard_framebuffer(dst);
   gfx_set_pipeline(pipeline);
   gfx_set_texture(0, src);
   gfx_set_sampler_state(0, sampler_state_point());
   gfx_set_viewport_and_scissor(region);
   gfx_draw(0, 3);
   gfx_texture_finished_rendering(dst->color_attachment);
   gfx_end_utility_drawing();
}

/* region, without what is outside the EFB */
static struct gfx_rect region_in_efb(const struct gfx_rect *region)
{
   struct gfx_rect clamped = *region;
   gfx_rect_clamp(&clamped, 0, 0, (int)fbm_width(), (int)fbm_height());
   return clamped;
}

struct gfx_texture *fbm_resolve_color(const struct gfx_rect *region)
{
   struct gfx_rect clamped;
   u32 layer;

   if (!is_multisampled())
      return g_fbm.color;

   clamped = region_in_efb(region);
   if (g_backend_info.bSupportsPartialMultisampleResolve)
   {
      for (layer = 0; layer < fbm_layers(); layer++)
         gfx_texture_resolve(g_fbm.resolved_color, g_fbm.color, &clamped, layer, 0);
      gfx_texture_finished_rendering(g_fbm.resolved_color);
   }
   else
      draw_over(g_fbm.resolve_color_framebuffer, g_fbm.resolve_color_pipeline, g_fbm.color,
            clamped);
   return g_fbm.resolved_color;
}

struct gfx_texture *fbm_resolve_depth(const struct gfx_rect *region, bool as_r32f)
{
   const bool multisampled = is_multisampled();
   if (!multisampled && (!as_r32f || g_fbm.depth->config.format == GFX_TEXFMT_D32F))
      return g_fbm.depth;

   draw_over(g_fbm.resolve_depth_framebuffer,
         multisampled ? g_fbm.resolve_depth_pipeline : g_fbm.depth_cache.copy_pipeline,
         g_fbm.depth, region_in_efb(region));
   return g_fbm.resolved_depth;
}

bool fbm_reinterpret_pixels(EFBReinterpretType type)
{
   struct gfx_texture *color = g_fbm.color;
   struct gfx_framebuffer *framebuffer = g_fbm.framebuffer;

   if (type >= NUM_EFB_REINTERPRET_TYPES || !g_fbm.convert_pipelines[type])
      return false;

   /* Draw to the secondary framebuffer. We don't discard here because discarding the framebuffer
    * also throws away the depth buffer, which we want to preserve. If we find this to be hindering
    * performance in the future (e.g. on mobile/tilers), it may be worth discarding only the color
    * buffer. */
   gfx_begin_utility_drawing();
   gfx_texture_finished_rendering(color);
   gfx_set_framebuffer(g_fbm.convert_framebuffer);
   gfx_set_viewport_and_scissor(gfx_framebuffer_rect(framebuffer));
   gfx_set_pipeline(g_fbm.convert_pipelines[type]);
   gfx_set_texture(0, color);
   gfx_draw(0, 3);

   /* And swap the framebuffers around, so we do new drawing to the converted framebuffer. */
   g_fbm.color = g_fbm.convert_color;
   g_fbm.convert_color = color;
   g_fbm.framebuffer = g_fbm.convert_framebuffer;
   g_fbm.convert_framebuffer = framebuffer;
   g_fbm.color_swapped = !g_fbm.color_swapped;
   gfx_end_utility_drawing();
   fbm_invalidate_peeks(true);
   return true;
}

static bool compile_convert_pipelines(void)
{
   u32 i;
   for (i = 0; i < NUM_EFB_REINTERPRET_TYPES; i++)
   {
      struct gfx_pipeline_config config = utility_config(fbm_framebuffer_state());
      struct fb_format_conversion_args args;
      char name[64];
      args.convtype = i;
      args.samples = g_fbm.color->config.samples;
      snprintf(name, sizeof(name), "Framebuffer conversion pixel shader %u", (unsigned)i);
      config.vertex_shader = shader_cache_screen_quad_vertex_shader();
      config.geometry_shader = texcoord_geometry_shader();
      g_fbm.convert_pipelines[i] =
         pipeline_with_shader(&config, fb_format_conversion_build, &args, name);
      if (!g_fbm.convert_pipelines[i])
         return false;
   }
   return true;
}

static bool compile_readback_pipelines(void)
{
   struct gfx_pipeline_config config =
      utility_config(framebuffer_state_color(fbm_color_format()));
   const struct gfx_shader *copy_shader = shader_cache_texture_copy_pixel_shader();
   const u32 depth_framebuffer = framebuffer_state_color(fbm_depth_copy_format()).hex;
   const u32 color_framebuffer = config.framebuffer;
   const u32 samples = g_fbm.color->config.samples;
   FramebufferState efb = fbm_framebuffer_state();

   config.vertex_shader = shader_cache_texture_copy_vertex_shader();
   config.geometry_shader = texcoord_geometry_shader();
   config.pixel_shader = copy_shader;
   g_fbm.color_cache.copy_pipeline = gfx_create_pipeline(&config, NULL, 0);

   /* same for depth, except different format */
   config.framebuffer = depth_framebuffer;
   g_fbm.depth_cache.copy_pipeline = gfx_create_pipeline(&config, NULL, 0);
   if (!g_fbm.color_cache.copy_pipeline || !g_fbm.depth_cache.copy_pipeline)
      return false;

   if (samples > 1)
   {
      g_fbm.resolve_depth_pipeline = pipeline_with_shader(&config, fb_resolve_depth_pixel_build,
            &samples, "Depth resolve pixel shader");
      if (!g_fbm.resolve_depth_pipeline)
         return false;
      if (!g_backend_info.bSupportsPartialMultisampleResolve)
      {
         config.framebuffer = color_framebuffer;
         g_fbm.resolve_color_pipeline = pipeline_with_shader(&config,
               fb_resolve_color_pixel_build, &samples, "Color resolve pixel shader");
         if (!g_fbm.resolve_color_pipeline)
            return false;
      }
   }

   /* what a savestate held, over the EFB */
   efb.per_sample_shading = 0;
   config.framebuffer = efb.hex;
   config.depth = depth_state_always_write().hex;
   config.vertex_shader = shader_cache_screen_quad_vertex_shader();
   g_fbm.restore_pipeline = pipeline_with_shader(&config, fb_efb_restore_pixel_build, NULL,
         "EFB restore pixel shader");
   return g_fbm.restore_pipeline != NULL;
}

static bool compile_clear_pipelines(void)
{
   struct gfx_pipeline_config config = utility_config(fbm_framebuffer_state());
   struct gfx_shader *vertex_shader = gfx_create_shader_from_build(GFX_STAGE_VERTEX,
         fb_clear_vertex_build, NULL, "Clear vertex shader");
   bool made = true;
   u32 i;
   if (!vertex_shader)
      return false;

   config.vertex_shader = vertex_shader;
   config.geometry_shader = color_geometry_shader();
   config.pixel_shader = shader_cache_color_pixel_shader();
   for (i = 0; i < 8 && made; i++)
   {
      const u32 color = i >> 2;
      const u32 alpha = (i >> 1) & 1;
      const u32 z = i & 1;
      BlendingState blending = blending_state_no_blend();
      DepthState depth = depth_state_always_write();
      blending.color_update = color;
      blending.alpha_update = alpha;
      depth.test_enable = z;
      depth.update_enable = z;
      config.blending = blending.hex;
      config.depth = depth.hex;
      g_fbm.clear_pipelines[color][alpha][z] = gfx_create_pipeline(&config, NULL, 0);
      made = g_fbm.clear_pipelines[color][alpha][z] != NULL;
   }

   gfx_shader_delete(vertex_shader);
   return made;
}

static bool compile_poke_pipelines(void)
{
   struct gfx_pipeline_config config = utility_config(fbm_framebuffer_state());
   struct gfx_vertex_decl decl;
   struct gfx_shader *vertex_shader;

   memset(&decl, 0, sizeof(decl));
   decl.position.enable = true;
   decl.position.type = COMPONENT_FORMAT_FLOAT;
   decl.position.components = 4;
   decl.position.offset = offsetof(struct fbm_poke_vertex, position);
   decl.colors[0].enable = true;
   decl.colors[0].type = COMPONENT_FORMAT_UBYTE;
   decl.colors[0].components = 4;
   decl.colors[0].offset = offsetof(struct fbm_poke_vertex, color);
   decl.stride = sizeof(struct fbm_poke_vertex);
   g_fbm.poke_vertex_format = gfx_create_vertex_format(&decl);
   if (!g_fbm.poke_vertex_format)
      return false;

   vertex_shader = gfx_create_shader_from_build(GFX_STAGE_VERTEX, fb_efb_poke_vertex_build, NULL,
         "EFB poke vertex shader");
   if (!vertex_shader)
      return false;

   config.vertex_format = g_fbm.poke_vertex_format;
   config.vertex_shader = vertex_shader;
   config.geometry_shader = color_geometry_shader();
   config.pixel_shader = shader_cache_color_pixel_shader();
   if (g_backend_info.bSupportsLargePoints)
      config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_POINTS).hex;
   g_fbm.color_pokes.pipeline = gfx_create_pipeline(&config, NULL, 0);

   /* Turn off color writes, depth writes on for depth pokes. */
   config.depth = depth_state_always_write().hex;
   config.blending = blending_state_no_color_write().hex;
   g_fbm.depth_pokes.pipeline = gfx_create_pipeline(&config, NULL, 0);

   gfx_shader_delete(vertex_shader);
   return g_fbm.color_pokes.pipeline && g_fbm.depth_pokes.pipeline;
}

static bool compile_pipelines(void)
{
   return compile_readback_pipelines() && compile_convert_pipelines()
      && compile_clear_pipelines() && compile_poke_pipelines();
}

static void destroy_pipelines(void)
{
   u32 i;
   for (i = 0; i < 8; i++)
      drop_pipeline(&g_fbm.clear_pipelines[i >> 2][(i >> 1) & 1][i & 1]);
   for (i = 0; i < NUM_EFB_REINTERPRET_TYPES; i++)
      drop_pipeline(&g_fbm.convert_pipelines[i]);
   drop_pipeline(&g_fbm.depth_pokes.pipeline);
   drop_pipeline(&g_fbm.color_pokes.pipeline);
   gfx_vertex_format_delete(g_fbm.poke_vertex_format);
   g_fbm.poke_vertex_format = NULL;
   drop_pipeline(&g_fbm.restore_pipeline);
   drop_pipeline(&g_fbm.resolve_color_pipeline);
   drop_pipeline(&g_fbm.resolve_depth_pipeline);
   drop_pipeline(&g_fbm.depth_cache.copy_pipeline);
   drop_pipeline(&g_fbm.color_cache.copy_pipeline);
}

/* Whether the depth is drawn to a texture on its way to the CPU, at any scale: where a depth
 * texture is not copied to a staging one, or not in part, as Direct3D's */
static bool depth_needs_draw(void)
{
   return !g_backend_info.bSupportsDepthReadback
      || (g_fbm.tile_size && !g_backend_info.bSupportsPartialDepthCopies)
      || !gfx_format_depth_matches_color(g_fbm.depth->config.format, fbm_depth_copy_format());
}

static bool create_cache(struct fbm_cache *cache, u32 format, bool drawn,
      const char *texture_name)
{
   struct gfx_texture_config config = gfx_texture_config_make(EFB_WIDTH, EFB_HEIGHT, 1, 1, 1,
         format, 0, GFX_TEXTYPE_2D_ARRAY);

   /* The staging texture has the full EFB dimensions, as this is the buffer for the whole cache. */
   cache->readback = gfx_create_staging_texture(GFX_STAGING_MUTABLE, &config);
   if (!cache->readback)
      return false;

   if (drawn)
   {
      if (g_fbm.tile_size)
         config.width = config.height = g_fbm.tile_size;
      config.flags = GFX_TEXFLAG_RENDER_TARGET;
      cache->texture = gfx_create_texture(&config, texture_name);
      if (!cache->texture)
         return false;
      cache->framebuffer = gfx_create_framebuffer(cache->texture, NULL);
      if (!cache->framebuffer)
         return false;
   }

   if (g_fbm.num_tiles > cache->tiles_capacity)
   {
      struct fbm_cache_tile *tiles = (struct fbm_cache_tile*)realloc(cache->tiles,
            g_fbm.num_tiles * sizeof(*tiles));
      if (!tiles)
         return false;
      cache->tiles = tiles;
      cache->tiles_capacity = g_fbm.num_tiles;
   }
   memset(cache->tiles, 0, g_fbm.num_tiles * sizeof(*cache->tiles));
   return true;
}

static bool create_caches(void)
{
   const bool scaled = g_fbm.scale != 1;

   g_fbm.tiles_wide = 1;
   g_fbm.num_tiles = 1;
   if (g_fbm.tile_size)
   {
      g_fbm.tiles_wide = (EFB_WIDTH + g_fbm.tile_size - 1) / g_fbm.tile_size;
      g_fbm.num_tiles =
         g_fbm.tiles_wide * ((EFB_HEIGHT + g_fbm.tile_size - 1) / g_fbm.tile_size);
   }
   if (create_cache(&g_fbm.color_cache, fbm_color_format(), scaled, "EFB color cache")
         && create_cache(&g_fbm.depth_cache, fbm_depth_copy_format(),
               scaled || depth_needs_draw(), "EFB depth cache"))
      return true;
   g_fbm.num_tiles = 0;
   return false;
}

static void destroy_cache(struct fbm_cache *cache)
{
   gfx_staging_delete(cache->readback);
   cache->readback = NULL;
   drop_framebuffer(&cache->framebuffer);
   drop_texture(&cache->texture);
   cache->needs_refresh = false;
   cache->has_active_tiles = false;
}

static void destroy_caches(void)
{
   destroy_cache(&g_fbm.color_cache);
   destroy_cache(&g_fbm.depth_cache);
}

static u32 tile_at(u32 x, u32 y)
{
   if (!g_fbm.tile_size)
      return 0;
   return y / g_fbm.tile_size * g_fbm.tiles_wide + x / g_fbm.tile_size;
}

static struct gfx_rect tile_rect(u32 tile)
{
   u32 x, y;
   if (!g_fbm.tile_size)
      return gfx_rect_make(0, 0, EFB_WIDTH, EFB_HEIGHT);
   x = tile % g_fbm.tiles_wide * g_fbm.tile_size;
   y = tile / g_fbm.tiles_wide * g_fbm.tile_size;
   return gfx_rect_make((int)x, (int)y, (int)MIN(x + g_fbm.tile_size, EFB_WIDTH),
         (int)MIN(y + g_fbm.tile_size, EFB_HEIGHT));
}

/* Reads a tile back: waited for, or only begun (async) */
static void populate_tile(struct fbm_cache *cache, u32 tile, bool async)
{
   const bool depth = cache == &g_fbm.depth_cache;
   const struct gfx_rect rect = tile_rect(tile);
   const struct gfx_rect scaled = fbm_scale_rect(&rect);
   struct gfx_texture *src;

   fbm_flush_pokes();
   vertex_manager_on_cpu_efb_access();

   src = depth ? fbm_resolve_depth(&scaled, false) : fbm_resolve_color(&scaled);
   if (cache->framebuffer)
   {
      /* Downsample from internal resolution to 1x.
       * TODO: This won't produce correct results at IRs above 2x. More samples are required. This
       * is the same issue as with EFB copies. */
      const struct gfx_rect drawn =
         gfx_rect_make(0, 0, gfx_rect_width(&rect), gfx_rect_height(&rect));
      const float rcp_width = 1.0f / g_fbm.framebuffer->width;
      const float rcp_height = 1.0f / g_fbm.framebuffer->height;
      float uniforms[4];

      gfx_begin_utility_drawing();
      gfx_texture_finished_rendering(src);

      uniforms[0] = scaled.left * rcp_width;
      uniforms[1] = scaled.top * rcp_height;
      uniforms[2] = gfx_rect_width(&scaled) * rcp_width;
      uniforms[3] = gfx_rect_height(&scaled) * rcp_height;
      vertex_manager_upload_utility_uniforms(uniforms, sizeof(uniforms));

      /* The last row of tiles is not as high as a tile where 528 is not a multiple of it. */
      gfx_set_and_discard_framebuffer(cache->framebuffer);
      gfx_set_viewport_and_scissor(drawn);
      gfx_set_pipeline(cache->copy_pipeline);
      gfx_set_texture(0, src);
      gfx_set_sampler_state(0, depth ? sampler_state_point() : sampler_state_linear());
      gfx_draw(0, 3);

      /* The copy makes the texture ready to be read itself. */
      gfx_staging_copy_from_texture(cache->readback, cache->texture, &drawn, 0, 0, &rect);

      gfx_end_utility_drawing();
   }
   else
      gfx_staging_copy_from_texture(cache->readback, src, &rect, 0, 0, &rect);

   if (!async)
      gfx_staging_flush(cache->readback);
   cache->needs_flush = async;
   cache->has_active_tiles = true;
   cache->out_of_date = false;
   cache->tiles[tile].present = true;
}

/* A texel of the EFB as it is, 32 bits */
static void peek(struct fbm_cache *cache, u32 x, u32 y, void *out)
{
   u32 tile;

   /* The y coordinate here assumes upper-left origin, but the readback texture is lower-left in
    * GL. */
   if (g_backend_info.bUsesLowerLeftOrigin)
      y = EFB_HEIGHT - 1 - y;

   tile = tile_at(x, y);
   if (!cache->tiles[tile].present)
      populate_tile(cache, tile, false);
   cache->tiles[tile].frame_access_mask |= 1;

   if (cache->needs_flush)
   {
      gfx_staging_flush(cache->readback);
      cache->needs_flush = false;
   }
   gfx_staging_read_texel(cache->readback, x, y, out);
}

u32 fbm_peek_color(u32 x, u32 y)
{
   u32 value = 0;
   peek(&g_fbm.color_cache, x, y, &value);
   return value;
}

float fbm_peek_depth(u32 x, u32 y)
{
   float value = 0.0f;
   peek(&g_fbm.depth_cache, x, y, &value);
   return value;
}

void fbm_set_tile_size(u32 size)
{
   if (g_fbm.tile_size == size)
      return;

   fbm_invalidate_peeks(true);
   destroy_caches();
   g_fbm.tile_size = size;
   if (!create_caches())
      fbm_alert("Failed to create EFB readback framebuffers");
}

/* Whether any was begun */
static bool refresh_cache(struct fbm_cache *cache)
{
   bool begun = false;
   u32 i;
   if (!cache->needs_refresh)
      return false;
   for (i = 0; i < g_fbm.num_tiles; i++)
   {
      if (cache->tiles[i].frame_access_mask && !cache->tiles[i].present)
      {
         populate_tile(cache, i, true);
         begun = true;
      }
   }
   cache->needs_refresh = false;
   return begun;
}

void fbm_refresh_peeks(void)
{
   const bool color = refresh_cache(&g_fbm.color_cache);
   const bool depth = refresh_cache(&g_fbm.depth_cache);
   if (color || depth)
      gfx_flush();
}

static void invalidate_cache(struct fbm_cache *cache, bool forced)
{
   u32 i;
   if (!forced && !cache->out_of_date)
      return;
   if (cache->has_active_tiles)
   {
      for (i = 0; i < g_fbm.num_tiles; i++)
         cache->tiles[i].present = false;
      cache->needs_refresh = true;
   }
   cache->has_active_tiles = false;
   cache->out_of_date = false;
}

void fbm_invalidate_peeks(bool forced)
{
   invalidate_cache(&g_fbm.color_cache, forced);
   invalidate_cache(&g_fbm.depth_cache, forced);
}

void fbm_flag_peeks_out_of_date(void)
{
   if (g_fbm.color_cache.has_active_tiles)
      g_fbm.color_cache.out_of_date = true;
   if (g_fbm.depth_cache.has_active_tiles)
      g_fbm.depth_cache.out_of_date = true;

   if (!g_ActiveConfig.bEFBAccessDeferInvalidation)
      fbm_invalidate_peeks(true);
}

static void on_end_of_frame(void *user, void *arg)
{
   u32 i;
   (void)user;
   (void)arg;
   for (i = 0; i < g_fbm.num_tiles; i++)
   {
      g_fbm.color_cache.tiles[i].frame_access_mask <<= 1;
      g_fbm.depth_cache.tiles[i].frame_access_mask <<= 1;
   }
}

void fbm_clear(const struct gfx_rect *rect, bool color_enable, bool alpha_enable, bool z_enable,
      u32 color, u32 z, PixelFormat pixel_format)
{
   const struct gfx_framebuffer *framebuffer = g_fbm.framebuffer;
   struct gfx_rect target = fbm_scale_rect(rect);

   fbm_flush_pokes();
   fbm_flag_peeks_out_of_date();

   target = gfx_framebuffer_rect_native(&target, framebuffer->height);
   gfx_rect_clamp(&target, 0, 0, (int)framebuffer->width, (int)framebuffer->height);

   /* Determine whether the EFB has an alpha channel. If it doesn't, we can clear the alpha channel
    * to 0xFF. On backends that don't allow masking Alpha clears, this allows us to use the fast
    * path almost all the time */
   if (pixel_format == PIXEL_FORMAT_RGB565_Z16 || pixel_format == PIXEL_FORMAT_RGB8_Z24
         || pixel_format == PIXEL_FORMAT_Z24)
   {
      /* Force alpha writes, and clear the alpha channel. */
      alpha_enable = true;
      color &= 0x00ffffff;
   }

   gfx_clear_region(&target, color_enable, alpha_enable, z_enable, color, z);
}

static void set_poke_vertex(struct fbm_poke_vertex *vertex, float x, float y, float z, float w,
      u32 color)
{
   vertex->position[0] = x;
   vertex->position[1] = y;
   vertex->position[2] = z;
   vertex->position[3] = w;
   vertex->color = color;
}

static void add_poke(struct fbm_pokes *pokes, u32 x, u32 y, float z, u32 color)
{
   /* a texel in clip space */
   const float width = 1.0f / EFB_WIDTH * 2.0f;
   const float height = 1.0f / EFB_HEIGHT * 2.0f;
   struct fbm_poke_vertex *out;

   if (pokes->count + 6 > MAX_POKE_VERTICES)
      fbm_flush_pokes();

   if (!pokes->vertices)
   {
      pokes->vertices = (struct fbm_poke_vertex*)malloc(
            MAX_POKE_VERTICES * sizeof(*pokes->vertices));
      if (!pokes->vertices)
         return;
   }
   out = pokes->vertices + pokes->count;

   if (g_backend_info.bSupportsLargePoints)
   {
      /* GPU will expand the point to a quad. */
      set_poke_vertex(out, ((float)x + 0.5f) * width - 1.0f, 1.0f - ((float)y + 0.5f) * height, z,
            (float)g_fbm.scale, color);
      pokes->count++;
   }
   else
   {
      const float x1 = (float)x * width - 1.0f;
      const float y1 = 1.0f - (float)y * height;
      const float x2 = x1 + width;
      const float y2 = y1 - height;
      set_poke_vertex(&out[0], x1, y1, z, 1.0f, color);
      set_poke_vertex(&out[1], x2, y1, z, 1.0f, color);
      set_poke_vertex(&out[2], x1, y2, z, 1.0f, color);
      set_poke_vertex(&out[3], x1, y2, z, 1.0f, color);
      set_poke_vertex(&out[4], x2, y1, z, 1.0f, color);
      set_poke_vertex(&out[5], x2, y2, z, 1.0f, color);
      pokes->count += 6;
   }
}

/* What was read back stays right: the texel poked is known */
static void poke_cache(struct fbm_cache *cache, u32 x, u32 y, const void *texel)
{
   if (g_backend_info.bUsesLowerLeftOrigin)
      y = EFB_HEIGHT - 1 - y;
   if (cache->tiles[tile_at(x, y)].present)
      gfx_staging_write_texel(cache->readback, x, y, texel);
}

void fbm_poke_color(u32 x, u32 y, u32 color)
{
   add_poke(&g_fbm.color_pokes, x, y, 0.0f, color);
   poke_cache(&g_fbm.color_cache, x, y, &color);
}

void fbm_poke_depth(u32 x, u32 y, float depth)
{
   add_poke(&g_fbm.depth_pokes, x, y, depth, 0);
   poke_cache(&g_fbm.depth_cache, x, y, &depth);
}

static void draw_pokes(struct fbm_pokes *pokes)
{
   u32 base_vertex, base_index;
   const u32 count = pokes->count;
   if (!count)
      return;
   /* none pending first: drawing flushes what is */
   pokes->count = 0;
   gfx_begin_utility_drawing();
   vertex_manager_upload_utility_vertices(pokes->vertices, sizeof(*pokes->vertices), count, NULL,
         0, &base_vertex, &base_index);
   gfx_set_viewport_and_scissor(gfx_framebuffer_rect(g_fbm.framebuffer));
   gfx_set_pipeline(pokes->pipeline);
   gfx_draw(base_vertex, count);
   gfx_end_utility_drawing();
}

void fbm_flush_pokes(void)
{
   draw_pokes(&g_fbm.color_pokes);
   draw_pokes(&g_fbm.depth_pokes);
}

bool fbm_init(int efb_scale)
{
   memset(&g_fbm, 0, sizeof(g_fbm));
   g_fbm.pixel_format = PIXEL_FORMAT_NONE;
   g_fbm.tile_size = (u32)MAX(g_ActiveConfig.iEFBAccessTileSize, 0);

   if (!create_efb(efb_scale))
   {
      fbm_alert("Failed to create EFB framebuffer");
      return false;
   }
   if (!create_caches())
   {
      fbm_alert("Failed to create EFB readback framebuffer");
      return false;
   }
   if (!compile_pipelines())
   {
      fbm_alert("Failed to compile EFB pipelines");
      return false;
   }

   event_hook_register(&g_fbm.end_of_frame, &video_events_get()->after_frame_event,
         on_end_of_frame, NULL);
   return true;
}

void fbm_free(void)
{
   event_hook_remove(&g_fbm.end_of_frame);
   destroy_pipelines();
   destroy_caches();
   destroy_efb();
   free(g_fbm.color_pokes.vertices);
   free(g_fbm.depth_pokes.vertices);
   free(g_fbm.color_cache.tiles);
   free(g_fbm.depth_cache.tiles);
   memset(&g_fbm, 0, sizeof(g_fbm));
}

void fbm_recreate(int efb_scale)
{
   fbm_flush_pokes();
   fbm_invalidate_peeks(true);

   destroy_caches();
   destroy_efb();
   if (!create_efb(efb_scale) || !create_caches())
      fbm_alert("Failed to recreate EFB framebuffer");
}

void fbm_recompile_shaders(void)
{
   destroy_pipelines();
   if (!compile_pipelines())
      fbm_alert("Failed to recompile EFB pipelines");
}

/* A texture's data, not saved as a render target */
static void save_texture(struct gfx_texture *texture, u32 format, struct pointer_wrap *p)
{
   struct gfx_texture_config config = texture->config;
   config.samples = 1;
   config.format = format;
   config.flags = 0;
   texture_cache_serialize_texture(texture, &config, p);
}

static void save_efb(struct pointer_wrap *p)
{
   const struct gfx_rect whole = gfx_texture_config_rect(&g_fbm.color->config, 0);
   struct gfx_texture *color = g_fbm.color;
   struct gfx_texture *depth = g_fbm.depth;

   /* For multisampling, we need to resolve first before we can save. This won't be bit-exact when
    * loading, which could cause interesting rendering side-effects for a frame. But whatever, MSAA
    * doesn't exactly behave that well anyway.
    * Measuring takes the sizes alone, which the resolved textures share with the EFB's: nothing is
    * drawn for it. */
   if (p->mode != POINTER_WRAP_MEASURE)
   {
      color = fbm_resolve_color(&whole);
      depth = fbm_resolve_depth(&whole, true);
   }
   save_texture(color, fbm_color_format(), p);
   save_texture(depth, fbm_depth_copy_format(), p);
}

static void load_efb(struct pointer_wrap *p)
{
   struct gfx_framebuffer *framebuffers[2] = {NULL, NULL};
   struct gfx_texture *color;
   struct gfx_texture *depth;
   int i;

   fbm_invalidate_peeks(true);

   /* This could fail. */
   color = texture_cache_deserialize_texture(p, &framebuffers[0]);
   depth = texture_cache_deserialize_texture(p, &framebuffers[1]);

   /* If the stereo mode is different in the save state, throw it away. */
   if (!color || !depth || color->config.layers != fbm_layers())
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to deserialize EFB contents. Clearing instead.");
      gfx_set_and_clear_framebuffer(g_fbm.framebuffer, NULL, far_depth());
   }
   else
   {
      /* Size differences are okay here, since the linear filtering will downscale/upscale it. Depth
       * buffer is always point sampled, since we don't want to interpolate depth values. */
      const bool rescale =
         color->config.width != fbm_width() || color->config.height != fbm_height();

      gfx_begin_utility_drawing();
      gfx_set_and_discard_framebuffer(g_fbm.framebuffer);
      gfx_set_viewport_and_scissor(gfx_framebuffer_rect(g_fbm.framebuffer));
      gfx_set_pipeline(g_fbm.restore_pipeline);
      gfx_set_texture(0, color);
      gfx_set_texture(1, depth);
      gfx_set_sampler_state(0, rescale ? sampler_state_linear() : sampler_state_point());
      gfx_set_sampler_state(1, sampler_state_point());
      gfx_draw(0, 3);
      gfx_end_utility_drawing();
   }

   /* the backend keeps them until the GPU is done */
   for (i = 0; i < 2; i++)
      gfx_framebuffer_delete(framebuffers[i]);
   gfx_texture_delete(color);
   gfx_texture_delete(depth);
}

void fbm_do_state(struct pointer_wrap *p)
{
   bool save_efb_state = config_get_bool(&GFX_SAVE_TEXTURE_CACHE_TO_STATE);

   fbm_flush_pokes();
   POINTER_WRAP_DO(p, g_fbm.pixel_format);
   pointer_wrap_do_bool(p, &save_efb_state);
   if (!save_efb_state)
      return;

   if (p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_MEASURE)
      save_efb(p);
   else
      load_efb(p);
}
