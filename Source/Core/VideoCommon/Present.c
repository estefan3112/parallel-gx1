/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/Present.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/HookableEvent.h"
#include "Common/PointerWrap.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/SystemC.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/PostProcessing.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/Widescreen.h"

/* The XFB copies handed on in place at a time */
#define HELD_ENTRIES 4
/* No XFB's: the next one is never taken for a repeat */
#define NO_XFB_ID (~(u64)0)

bool g_frontend_takes_frames = false;

static struct
{
   bool active;

   /* The output, and where in it the picture goes: with black borders where their aspect ratios
    * differ */
   int backbuffer_width;
   int backbuffer_height;
   u32 backbuffer_format;
   struct gfx_rect target_rect;

   /* What is shown: the XFB's copy, locked, and its size at the internal resolution */
   struct tcache_entry *xfb_entry;
   struct gfx_rect xfb_rect;

   /* The XFB copy last handed on in place, while the frontend shows it. Fields that repeat it keep
    * it as xfb_entry, locked; fields that blank the screen present nothing, so it is locked here
    * until a picture replaces it. */
   struct tcache_entry *handed_entry;
   bool handed_locked;
   /* The XFB copies handed on in place that whoever shows the pictures may still read, from
    * another thread with a threaded output: kept alive, so their textures go to nothing else,
    * until the output lets them go */
   struct tcache_entry *held_entries[HELD_ENTRIES];

   u64 frame_count;
   u64 present_count;

   /* The last XFB, as the game has it: its id tells a repeat */
   u64 last_xfb_id;
   u64 last_xfb_ticks;
   u32 last_xfb_addr;
   u32 last_xfb_width;
   u32 last_xfb_stride;
   u32 last_xfb_height;

   /* The window size asked for last */
   int requested_width;
   int requested_height;

   /* When the next field is thought to be shown, for the immediate XFBs, which do not say */
   u64 next_swap_ticks;
   /* cleared by the CPU thread */
   retro_atomic_int_t immediate_swap_this_field;

   event_hook_t config_hook;
   event_hook_t end_field_hook;
} s_present;

static const video_interface_t *video_interface(void)
{
   return core_system_video_interface(core_system_instance());
}

static float custom_aspect_ratio(void)
{
   return (float)g_ActiveConfig.custom_aspect_width / g_ActiveConfig.custom_aspect_height;
}

/* From about 4:3, as the console's picture is, to about 16:9 */
static float aspect_to_widescreen(float aspect)
{
   return aspect * ((16.0f / 9.0f) / (4.0f / 3.0f));
}

/* Rounding both width and height might give an aspect ratio further from the one wanted, and so
 * might rounding both up or down: of the four sizes around, the one closest to it */
static void closest_integer_size(
      float width, float height, float aspect_ratio, int *out_width, int *out_height)
{
   int widths[2];
   int heights[2];
   float min_distance = FLT_MAX;
   int w, h;

   widths[0] = (int)ceilf(width);
   widths[1] = (int)floorf(width);
   heights[0] = (int)ceilf(height);
   heights[1] = (int)floorf(height);
   *out_width = widths[1];
   *out_height = heights[1];
   for (w = 0; w < 2; w++)
   {
      for (h = 0; h < 2; h++)
      {
         const float aspect = (float)widths[w] / heights[h];
         const float distance = fabsf((aspect / aspect_ratio) - 1.f);
         if (distance < min_distance)
         {
            min_distance = distance;
            *out_width = widths[w];
            *out_height = heights[h];
         }
      }
   }
}

/* A size a pixel (at the native resolution) off the XFB's in one direction becomes the XFB's: the
 * best quality, with the least scaling. The VI's aspect ratio is a little inaccurate, and some
 * resolutions are rounded where others are floored. Off in both directions it is left alone, as
 * the aspect ratio would change too much. */
static void snap_to_xfb_size(int *width, int *height, int xfb_width, int xfb_height)
{
   const unsigned scale = g_fbm.scale;
   const unsigned difference_x = abs(*width - xfb_width);
   const unsigned difference_y = abs(*height - xfb_height);

   /* the screen is blank, as it is while a game starts */
   if (xfb_width == 0 || xfb_height == 0)
      return;
   if ((difference_x <= scale && difference_y == 0) || (difference_y <= scale && difference_x == 0))
   {
      *width = xfb_width;
      *height = xfb_height;
   }
}

/* rect without what the user crops off its sides */
static struct gfx_rect custom_crop(const struct gfx_rect *rect)
{
   const int width = gfx_rect_width(rect);
   const int height = gfx_rect_height(rect);
   const int scale = g_fbm.scale;
   int left, right, top, bottom;

   if (!g_ActiveConfig.bCropCustom)
      return *rect;
   left = MIN(g_ActiveConfig.iCropCustomLeft * scale, width);
   right = MIN(g_ActiveConfig.iCropCustomRight * scale, width - left);
   top = MIN(g_ActiveConfig.iCropCustomTop * scale, height);
   bottom = MIN(g_ActiveConfig.iCropCustomBottom * scale, height - top);
   return gfx_rect_make(
         rect->left + left, rect->top + top, rect->right - right, rect->bottom - bottom);
}

/* The console's aspect ratio, as that crop leaves it */
static float cropped_vi_aspect_ratio(void)
{
   const float aspect = vi_aspect_ratio(video_interface());
   const struct gfx_rect *const rect = &s_present.xfb_rect;
   struct gfx_rect cropped;
   float x, y;

   if (!g_ActiveConfig.bCropCustom || gfx_rect_width(rect) <= 0 || gfx_rect_height(rect) <= 0)
      return aspect;
   cropped = custom_crop(rect);
   x = (float)gfx_rect_width(&cropped) / (float)gfx_rect_width(rect);
   y = (float)gfx_rect_height(&cropped) / (float)gfx_rect_height(rect);
   return aspect * (x / y);
}

float presenter_draw_aspect_ratio(aspect_mode_t aspect_mode, bool allow_stretch)
{
   float aspect;

   if (!allow_stretch && aspect_mode == ASPECT_MODE_STRETCH)
      aspect_mode = ASPECT_MODE_AUTO;

   switch (aspect_mode)
   {
      case ASPECT_MODE_STRETCH:
         /* the window's */
         aspect = (float)s_present.backbuffer_width / (float)s_present.backbuffer_height;
         break;
      case ASPECT_MODE_CUSTOM:
         aspect = cropped_vi_aspect_ratio() * (custom_aspect_ratio() / (4.0f / 3.0f));
         break;
      case ASPECT_MODE_CUSTOM_STRETCH:
         /* exactly this one, however far the console's is from 4:3 */
         aspect = custom_aspect_ratio();
         break;
      case ASPECT_MODE_RAW:
         aspect = s_present.xfb_entry ?
               ((float)s_present.last_xfb_width / s_present.last_xfb_height) : 1.f;
         break;
      default:
         /* not the XFB's own, which means nothing */
         aspect = cropped_vi_aspect_ratio();
         if (aspect_mode == ASPECT_MODE_FORCE_WIDE
               || (aspect_mode == ASPECT_MODE_AUTO && widescreen_is_game_widescreen()))
            aspect = aspect_to_widescreen(aspect);
         break;
   }

   /* Twice as wide or as tall for each eye to be drawn whole, as 3D halves it again */
   if (g_ActiveConfig.stereo_per_eye_resolution_full)
   {
      if (g_ActiveConfig.stereo_mode == STEREO_MODE_SIDE_BY_SIDE)
         aspect *= 2.0f;
      else if (g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
         aspect /= 2.0f;
   }
   return aspect;
}

/* Crops a size to exactly the aspect ratio that is forced, where that is wanted */
static void crop_to_aspect_ratio(float *width, float *height, bool allow_stretch)
{
   aspect_mode_t aspect_mode = g_ActiveConfig.aspect_mode;
   float aspect;

   if (!allow_stretch && aspect_mode == ASPECT_MODE_STRETCH)
      aspect_mode = ASPECT_MODE_AUTO;
   if (!g_ActiveConfig.bCropToAspectRatio || aspect_mode == ASPECT_MODE_STRETCH
         || aspect_mode == ASPECT_MODE_RAW)
      return;

   switch (aspect_mode)
   {
      case ASPECT_MODE_FORCE_WIDE:
         aspect = 16.0f / 9.0f;
         break;
      case ASPECT_MODE_FORCE_STANDARD:
         aspect = 4.0f / 3.0f;
         break;
      case ASPECT_MODE_CUSTOM:
      case ASPECT_MODE_CUSTOM_STRETCH:
         aspect = custom_aspect_ratio();
         break;
      default:
         aspect = widescreen_is_game_widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f;
         break;
   }

   if (*width / *height > aspect)
      *width = *height * aspect;
   else
      *height = *width / aspect;
}

/* What the widescreen hack makes the projection wider or higher by, from the next frame on */
static void update_widescreen_hack(float draw_aspect)
{
   float adjust;
   g_Config.fAspectRatioHackW = 1;
   g_Config.fAspectRatioHackH = 1;
   if (!g_ActiveConfig.bWidescreenHack)
      return;

   adjust = vi_aspect_ratio(video_interface());
   if (widescreen_is_game_widescreen())
      adjust = aspect_to_widescreen(adjust);
   adjust /= draw_aspect;
   if (adjust > 1)
      g_Config.fAspectRatioHackH = 1 / adjust; /* Vert+ */
   else
      g_Config.fAspectRatioHackW = adjust; /* Hor+ */
}

/* Where in the output the picture goes */
static void update_target_rect(void)
{
   const float draw_aspect = presenter_draw_aspect_ratio(g_ActiveConfig.aspect_mode, true);
   const float window_width = (float)s_present.backbuffer_width;
   const float window_height = (float)s_present.backbuffer_height;
   float draw_width = draw_aspect;
   float draw_height = 1;
   float crop_width = draw_width;
   float crop_height = draw_height;
   int width, height;

   update_widescreen_hack(draw_aspect);

   /* as large as fits the window, once it is cropped */
   crop_to_aspect_ratio(&crop_width, &crop_height, true);
   if (window_width / window_height >= crop_width / crop_height)
   {
      draw_width *= window_height / crop_height;
      draw_height *= window_height / crop_height;
   }
   else
   {
      draw_width *= window_width / crop_width;
      draw_height *= window_width / crop_width;
   }

   if (g_ActiveConfig.aspect_mode == ASPECT_MODE_RAW && s_present.xfb_entry)
   {
      const struct gfx_rect rect = custom_crop(&s_present.xfb_rect);
      width = gfx_rect_width(&rect);
      height = gfx_rect_height(&rect);
   }
   else
   {
      /* with the least black borders; no matter to ASPECT_MODE_STRETCH */
      closest_integer_size(draw_width, draw_height, draw_width / draw_height, &width, &height);
      if (!g_ActiveConfig.bCropToAspectRatio)
      {
         if (g_ActiveConfig.aspect_mode != ASPECT_MODE_STRETCH)
         {
            const struct gfx_rect rect = custom_crop(&s_present.xfb_rect);
            snap_to_xfb_size(&width, &height, gfx_rect_width(&rect), gfx_rect_height(&rect));
         }
         /* larger than the window, it would be cropped */
         width = MIN(width, (int)window_width);
         height = MIN(height, (int)window_height);
      }
   }

   s_present.target_rect.left = (int)round(window_width / 2.0 - width / 2.0);
   s_present.target_rect.top = (int)round(window_height / 2.0 - height / 2.0);
   s_present.target_rect.right = s_present.target_rect.left + width;
   s_present.target_rect.bottom = s_present.target_rect.top + height;
}

u32 presenter_auto_integral_scale(void)
{
   /* The XFB's native size, given the picture's aspect ratio, is multiplied until it is no smaller
    * than the picture either way */
   const u32 target_width = gfx_rect_width(&s_present.target_rect);
   const u32 target_height = gfx_rect_height(&s_present.target_rect);
   const float target_aspect = (float)target_width / target_height;
   /* no texture larger than there can be */
   const u32 max_scale = (u32)config_get_int(&GFX_MAX_EFB_SCALE);
   u32 width = s_present.last_xfb_width;
   u32 height = s_present.last_xfb_height;
   u32 scale_x, scale_y;

   if ((float)width / height >= target_aspect)
      width = (u32)roundf(height * target_aspect);
   else
      height = (u32)roundf(width / target_aspect);
   scale_x = width > 0 ? (target_width + (width - 1)) / width : 1;
   scale_y = height > 0 ? (target_height + (height - 1)) / height : 1;
   return MIN(MAX(scale_x, scale_y), max_scale);
}

/* Asks the frontend for a window that suits a picture of this size. That depends on the guest's
 * state: it is called for every frame. */
static void suggest_window_size(void)
{
   const struct gfx_rect rect = custom_crop(&s_present.xfb_rect);
   const aspect_mode_t aspect_mode = g_ActiveConfig.aspect_mode;
   /* not with ASPECT_MODE_STRETCH, which would follow the window's own size */
   const float aspect = presenter_draw_aspect_ratio(aspect_mode, false);
   float scaled_width = (float)MAX(gfx_rect_width(&rect), 1);
   float scaled_height = (float)MAX(gfx_rect_height(&rect), 1);
   int width, height;

   /* only ever larger, to keep as much of the resolution as there is */
   if (scaled_width / scaled_height >= aspect)
      scaled_height = scaled_width / aspect;
   else
      scaled_width = scaled_height * aspect;
   crop_to_aspect_ratio(&scaled_width, &scaled_height, false);

   if (g_ActiveConfig.bCropToAspectRatio)
   {
      width = (int)ceilf(scaled_width);
      height = (int)ceilf(scaled_height);
   }
   else
   {
      /* without a small black line along one of the edges */
      closest_integer_size(scaled_width, scaled_height, aspect, &width, &height);
      if (aspect_mode != ASPECT_MODE_RAW)
         snap_to_xfb_size(&width, &height, gfx_rect_width(&s_present.xfb_rect),
               gfx_rect_height(&s_present.xfb_rect));
   }

   if (width == s_present.requested_width && height == s_present.requested_height)
      return;
   s_present.requested_width = width;
   s_present.requested_height = height;
   host_request_render_window_size(width, height);
}

static void on_config_changed(void *user, void *bits)
{
   (void)user;
   /* the pipelines of the final pass are for a stereo mode */
   if ((*(const u32 *)bits & CONFIG_CHANGE_BIT_STEREO_MODE) && !gfx_is_headless())
      post_processing_recompile();
}

/* The CPU thread */
static void on_end_field(void *user, void *data)
{
   (void)user;
   (void)data;
   retro_atomic_store_relaxed_int(&s_present.immediate_swap_this_field, 0);
}

bool presenter_init(void)
{
   video_events_t *const events = video_events_get();

   memset(&s_present, 0, sizeof(s_present));
   s_present.active = true;
   s_present.backbuffer_format = GFX_TEXFMT_UNDEFINED;
   s_present.xfb_rect = gfx_rect_make(0, 0, MAX_XFB_WIDTH, MAX_XFB_HEIGHT);
   s_present.last_xfb_id = NO_XFB_ID;
   s_present.last_xfb_width = MAX_XFB_WIDTH;
   s_present.last_xfb_height = MAX_XFB_HEIGHT;
   retro_atomic_int_init(&s_present.immediate_swap_this_field, 0);

   event_hook_register(
         &s_present.config_hook, &events->config_changed_event, on_config_changed, NULL);
   event_hook_register(&s_present.end_field_hook, &events->vi_end_field_event, on_end_field, NULL);

   if (!gfx_is_headless())
   {
      const struct gfx_surface_info info = gfx_get_surface_info();
      s_present.backbuffer_width = (int)info.width;
      s_present.backbuffer_height = (int)info.height;
      s_present.backbuffer_format = info.format;
   }
   update_target_rect();
   return gfx_is_headless() || post_processing_init(s_present.backbuffer_format);
}

void presenter_free(void)
{
   int i;
   if (!s_present.active)
      return;
   event_hook_remove(&s_present.end_field_hook);
   event_hook_remove(&s_present.config_hook);
   tcache_entry_set(&s_present.xfb_entry, NULL);
   tcache_entry_set(&s_present.handed_entry, NULL);
   for (i = 0; i < HELD_ENTRIES; i++)
      tcache_entry_set(&s_present.held_entries[i], NULL);
   post_processing_free();
   s_present.active = false;
}

bool presenter_active(void)
{
   return s_present.active;
}

/* Takes the XFB's copy from the texture cache; whether it is the last one again */
static bool fetch_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
   const u64 old_id = s_present.last_xfb_id;

   if (s_present.xfb_entry)
      s_present.xfb_entry->locks--;

   if (fb_width == 0 || fb_height == 0)
   {
      /* the game blanks the screen */
      tcache_entry_set(&s_present.xfb_entry, NULL);
      if (s_present.handed_entry && !s_present.handed_locked)
      {
         s_present.handed_entry->locks++;
         s_present.handed_locked = true;
      }
      s_present.xfb_rect = gfx_rect_make(0, 0, 0, 0);
      s_present.last_xfb_id = NO_XFB_ID;
   }
   else
   {
      tcache_entry_set(&s_present.xfb_entry,
            texture_cache_get_xfb(xfb_addr, fb_width, fb_height, fb_stride, &s_present.xfb_rect));
      /* no picture to show: the frontend keeps the one it has */
      if (s_present.xfb_entry)
      {
         s_present.last_xfb_id = s_present.xfb_entry->id;
         s_present.xfb_entry->locks++;
      }
   }
   s_present.last_xfb_addr = xfb_addr;
   s_present.last_xfb_ticks = ticks;
   s_present.last_xfb_width = fb_width;
   s_present.last_xfb_stride = fb_stride;
   s_present.last_xfb_height = fb_height;

   return old_id == s_present.last_xfb_id;
}

/* Lets go of the held copies the output no longer holds; the index of a free place, or -1 */
static int prune_held_entries(void)
{
   int free_place = -1;
   int i;
   for (i = 0; i < HELD_ENTRIES; i++)
   {
      if (s_present.held_entries[i] && !gfx_is_texture_held(s_present.held_entries[i]->texture))
         tcache_entry_set(&s_present.held_entries[i], NULL);
      if (!s_present.held_entries[i])
         free_place = i;
   }
   return free_place;
}

static void release_handed_entry(void)
{
   if (s_present.handed_locked)
      s_present.handed_entry->locks--;
   s_present.handed_locked = false;
   tcache_entry_set(&s_present.handed_entry, NULL);
}

/* Crops a picture that goes over the sides of the output, and its source as much: they need not
 * be the same size */
static void fit_to_backbuffer(struct gfx_rect *target, struct gfx_rect *source)
{
   const int target_width = gfx_rect_width(target);
   const int target_height = gfx_rect_height(target);
   const int source_width = gfx_rect_width(source);
   const int source_height = gfx_rect_height(source);
   if (target->left < 0)
   {
      source->left += -target->left * source_width / target_width;
      target->left = 0;
   }
   if (target->right > s_present.backbuffer_width)
   {
      const int over = target->right - s_present.backbuffer_width;
      source->right -= over * source_width / target_width;
      target->right -= over;
   }
   if (target->top < 0)
   {
      source->top += -target->top * source_height / target_height;
      target->top = 0;
   }
   if (target->bottom > s_present.backbuffer_height)
   {
      const int over = target->bottom - s_present.backbuffer_height;
      source->bottom -= over * source_height / target_height;
      target->bottom -= over;
   }
}

/* Hands the frontend the XFB texture itself when drawing it would be a plain copy of all of it
 * onto all of the backbuffer; false when that takes a draw, or the backend only hands on its own
 * targets */
static bool present_in_place(const struct gfx_rect *target, const struct gfx_rect *source)
{
   struct tcache_entry *const entry = s_present.xfb_entry;
   const struct gfx_texture_config *const config = &entry->texture->config;
   const int width = gfx_rect_width(source);
   const int height = gfx_rect_height(source);
   struct gfx_texture *depth = NULL;
   struct gfx_texture *motion_vectors = NULL;
   int free_place;
   int i;

   /* what the draw would do is a copy: one layer, no correction or resampling, the whole
    * backbuffer from the texture's top-left corner at the same size */
   if (g_ActiveConfig.stereo_mode != STEREO_MODE_OFF
         || g_ActiveConfig.color_correction.bCorrectColorSpace
         || g_ActiveConfig.color_correction.bCorrectGamma
         || s_present.backbuffer_format != GFX_TEXFMT_RGBA8
         || config->format != GFX_TEXFMT_RGBA8 || config->layers != 1 || config->levels != 1)
      return false;
   if (source->left != 0 || source->top != 0 || target->left != 0 || target->top != 0
         || gfx_rect_width(target) != s_present.backbuffer_width
         || gfx_rect_height(target) != s_present.backbuffer_height)
      return false;
   /* of another size it would be stretched over the whole backbuffer: for the temporal upscaler
    * it goes as it is, the size its depth and motion vectors are, and the frontend stretches it */
   if ((width != s_present.backbuffer_width || height != s_present.backbuffer_height)
         && (!upscaler_active() || width > s_present.backbuffer_width
               || height > s_present.backbuffer_height || entry->lend_slot < 0))
      return false;

   /* every place held is one more picture in flight than an output keeps: drawn this time */
   free_place = prune_held_entries();
   if (free_place < 0)
      return false;
   /* the depth and motion vectors drawn with it, lent with it, or none */
   {
      const bool lent =
            fbm_lent(entry->lend_slot, entry->lend_generation, &depth, &motion_vectors);
      gfx_output_lend_next(depth, motion_vectors, lent ? entry->lend_slot : -1);
   }
   if (!gfx_present_texture(entry->texture, (u32)width, (u32)height))
      return false;
   for (i = 0; i < HELD_ENTRIES && s_present.held_entries[i] != entry; i++)
   {
   }
   if (i == HELD_ENTRIES)
      tcache_entry_set(&s_present.held_entries[free_place], entry);

   release_handed_entry();
   tcache_entry_set(&s_present.handed_entry, entry);
   return true;
}

/* The two halves of the output an eye's picture each goes to, for a target over the whole of it */
static void stereo_rects(
      const struct gfx_rect *target, struct gfx_rect *left, struct gfx_rect *right)
{
   *left = *target;
   *right = *target;
   if (g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
   {
      /* The height may be negative due to flipped rectangles */
      const int quarter = (target->bottom - target->top) / 4;
      const int offset = s_present.backbuffer_height / 4;
      left->top += quarter - offset;
      left->bottom -= quarter + offset;
      right->top += quarter + offset;
      right->bottom += offset - quarter;
   }
   else
   {
      const int quarter = (target->right - target->left) / 4;
      const int offset = s_present.backbuffer_width / 4;
      left->left += quarter - offset;
      left->right -= quarter + offset;
      right->left += quarter + offset;
      right->right += offset - quarter;
   }
}

/* Draws the XFB into the backbuffer, which is bound */
static void draw_xfb(const struct gfx_rect *target, const struct gfx_rect *source)
{
   const struct gfx_texture *const texture = s_present.xfb_entry->texture;
   const struct gfx_rect *const window = &s_present.target_rect;

   if (g_ActiveConfig.stereo_mode == STEREO_MODE_QUAD_BUFFER
         && g_backend_info.bUsesExplictQuadBuffering)
   {
      /* Quad-buffered stereo is annoying on GL */
      gfx_select_left_buffer();
      post_processing_blit(target, source, texture, 0, window);
      gfx_select_right_buffer();
      post_processing_blit(target, source, texture, 1, window);
      gfx_select_main_buffer();
   }
   else if (g_ActiveConfig.stereo_mode == STEREO_MODE_SIDE_BY_SIDE
            || g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
   {
      struct gfx_rect left, right;
      stereo_rects(target, &left, &right);
      post_processing_blit(&left, source, texture, 0, window);
      post_processing_blit(&right, source, texture, 1, window);
   }
   else
      post_processing_blit(target, source, texture, 0, window);
}

static void present(void)
{
   struct gfx_rect target;
   struct gfx_rect source;
   bool gba_screens;

   s_present.present_count++;

   if (gfx_is_headless() || !s_present.xfb_entry)
      return;

   if (!gfx_supports_utility_drawing())
   {
      /* the software renderer has no final pass: its picture is shown as it is */
      source = custom_crop(&s_present.xfb_rect);
      gfx_show_image(s_present.xfb_entry->texture, &source);
      suggest_window_size();
      return;
   }

   /* The batch the game's vertices are gathered in is in the buffers that are drawn with here */
   vertex_manager_flush();

   update_target_rect();
   target = s_present.target_rect;
   source = custom_crop(&s_present.xfb_rect);
   fit_to_backbuffer(&target, &source);

   /* the GBAs' screens go over the picture: drawn then, not handed on */
   gba_screens = gba_screens_update();
   if (!gba_screens && present_in_place(&target, &source))
   {
      suggest_window_size();
      return;
   }

   gfx_begin_utility_drawing();
   if (gfx_bind_backbuffer())
   {
      draw_xfb(&target, &source);
      if (gba_screens)
         gba_screens_draw(s_present.backbuffer_width, s_present.backbuffer_height);
   }
   gfx_present_backbuffer();

   /* what the frontend shows now was drawn */
   release_handed_entry();
   prune_held_entries();

   suggest_window_size();
   gfx_end_utility_drawing();
}

void presenter_vi_swap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
   const bool duplicate = fetch_xfb(xfb_addr, fb_width, fb_stride, fb_height, ticks);
   struct present_info info;
   info.present_count = s_present.present_count++;
   info.emulated_timestamp = ticks;
   info.frame_buffer_width = fb_width;
   info.frame_buffer_height = fb_height;
   if (duplicate)
   {
      info.frame_count = s_present.frame_count - 1;
      info.reason = PRESENT_REASON_VIDEO_INTERFACE_DUPLICATE;
   }
   else
   {
      info.frame_count = s_present.frame_count++;
      info.reason = PRESENT_REASON_VIDEO_INTERFACE;
   }

   if (!g_frontend_takes_frames)
   {
      s_present.last_xfb_id = NO_XFB_ID;
      return;
   }

   if (!duplicate || !g_ActiveConfig.bSkipPresentingDuplicateXFBs)
   {
      present();
      hookable_event_trigger(&video_events_get()->after_present_event, &info);
   }
}

void presenter_immediate_swap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height)
{
   const u64 ticks = s_present.next_swap_ticks;
   struct present_info info;

   if (retro_atomic_exchange_int(&s_present.immediate_swap_this_field, 1)
         && config_get_bool(&GFX_HACK_CAP_IMMEDIATE_XFB))
      return;

   fetch_xfb(xfb_addr, fb_width, fb_stride, fb_height, ticks);
   info.frame_count = s_present.frame_count++;
   info.present_count = s_present.present_count++;
   info.emulated_timestamp = ticks;
   info.reason = PRESENT_REASON_IMMEDIATE;
   info.frame_buffer_width = fb_width;
   info.frame_buffer_height = fb_height;
   present();
   hookable_event_trigger(&video_events_get()->after_present_event, &info);
}

void presenter_set_next_swap_ticks(u64 ticks)
{
   s_present.next_swap_ticks = ticks;
}

int presenter_frame_count(void)
{
   return (int)s_present.frame_count;
}

static u32 lent_bit(const struct tcache_entry *entry)
{
   return entry && entry->lend_slot >= 0 ? 1u << entry->lend_slot : 0;
}

u32 presenter_lent_busy(void)
{
   u32 busy = lent_bit(s_present.xfb_entry) | lent_bit(s_present.handed_entry);
   int i;
   for (i = 0; i < HELD_ENTRIES; i++)
      busy |= lent_bit(s_present.held_entries[i]);
   return busy;
}

void presenter_backbuffer_size(unsigned *width, unsigned *height)
{
   *width = s_present.active ? (unsigned)s_present.backbuffer_width : 0;
   *height = s_present.active ? (unsigned)s_present.backbuffer_height : 0;
}

void presenter_do_state(struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, s_present.frame_count);
   POINTER_WRAP_DO(p, s_present.last_xfb_ticks);
   POINTER_WRAP_DO(p, s_present.last_xfb_addr);
   POINTER_WRAP_DO(p, s_present.last_xfb_width);
   POINTER_WRAP_DO(p, s_present.last_xfb_stride);
   POINTER_WRAP_DO(p, s_present.last_xfb_height);

   if (!pointer_wrap_is_read(p) || s_present.last_xfb_stride == 0)
      return;

   /* This technically counts as the end of the frame */
   hookable_event_trigger(&video_events_get()->after_frame_event, NULL);

   s_present.next_swap_ticks = s_present.last_xfb_ticks;
   retro_atomic_store_relaxed_int(&s_present.immediate_swap_this_field, 0);

   /* shown inside the next retro_run, where the frontend takes pictures, by the next field: never
    * taken for a repeat of what was shown before the load */
   s_present.last_xfb_id = NO_XFB_ID;
}
