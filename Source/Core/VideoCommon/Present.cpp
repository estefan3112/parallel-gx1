// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/Present.h"
#include "VideoCommon/PresentC.h"

#include <cmath>
#include <limits>
#include <retro_miscellaneous.h>

#include "Common/PointerWrap.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/System.h"

#include "Present.h"
#include "VideoCommon/FrameOutput.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/PostProcessing.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/Widescreen.h"

VideoCommon::Presenter* g_presenter = nullptr;

namespace VideoCommon
{
bool g_frontend_takes_frames = false;

static float GetCustomAspectRatio()
{
  return static_cast<float>(g_ActiveConfig.custom_aspect_width) /
         g_ActiveConfig.custom_aspect_height;
}

// Stretches the native/internal analog resolution aspect ratio from ~4:3 to ~16:9
static float SourceAspectRatioToWidescreen(float source_aspect)
{
  return source_aspect * ((16.0f / 9.0f) / (4.0f / 3.0f));
}

static void FindClosestIntegerResolution(float width, float height, float aspect_ratio,
                                         int* out_width, int* out_height)
{
  // We can't round both the x and y resolution as that might generate an aspect ratio
  // further away from the target one, we also can't either ceil or floor both sides,
  // so we find the combination or flooring and ceiling that is closest to the target ar.
  const int ceiled_width = static_cast<int>(std::ceil(width));
  const int ceiled_height = static_cast<int>(std::ceil(height));
  const int floored_width = static_cast<int>(std::floor(width));
  const int floored_height = static_cast<int>(std::floor(height));

  int int_width = floored_width;
  int int_height = floored_height;

  float min_aspect_ratio_distance = std::numeric_limits<float>::max();
  const int widths[2] = {ceiled_width, floored_width};
  const int heights[2] = {ceiled_height, floored_height};
  for (const int new_width : widths)
  {
    for (const int new_height : heights)
    {
      const float new_aspect_ratio = static_cast<float>(new_width) / new_height;
      const float aspect_ratio_distance = std::abs((new_aspect_ratio / aspect_ratio) - 1.f);
      if (aspect_ratio_distance < min_aspect_ratio_distance)
      {
        min_aspect_ratio_distance = aspect_ratio_distance;
        int_width = new_width;
        int_height = new_height;
      }
    }
  }

  *out_width = int_width;
  *out_height = int_height;
}

static void TryToSnapToXFBSize(int& width, int& height, int xfb_width, int xfb_height)
{
  // Screen is blanking (e.g. game booting up), nothing to do here
  if (xfb_width == 0 || xfb_height == 0)
    return;

  // If there's only 1 pixel of either horizontal or vertical resolution difference,
  // make the output size match a multiple of the XFB native resolution,
  // to achieve the highest quality (least scaling).
  // The reason why the threshold is 1 pixel (per internal resolution multiplier) is because of
  // minor inaccuracies of the VI aspect ratio (and because some resolutions are rounded
  // while other are floored).
  const unsigned int efb_scale = g_fbm.scale;
  const unsigned int pixel_difference_width = std::abs(width - xfb_width);
  const unsigned int pixel_difference_height = std::abs(height - xfb_height);
  // We ignore this if there's an offset on both hor and ver size,
  // as then we'd be changing the aspect ratio too much and would need to
  // re-calculate a lot of stuff (like black bars).
  if ((pixel_difference_width <= efb_scale && pixel_difference_height == 0) ||
      (pixel_difference_height <= efb_scale && pixel_difference_width == 0))
  {
    width = xfb_width;
    height = xfb_height;
  }
}

Presenter::Presenter()
{
  video_events_t& video_events = *video_events_get();

  event_hook_register(
      &m_config_changed, &video_events.config_changed_event,
      [](void* user, void* bits) {
        static_cast<Presenter*>(user)->ConfigChanged(*static_cast<const u32*>(bits));
      },
      this);

  event_hook_register(
      &m_end_field_hook, &video_events.vi_end_field_event,
      [](void* user, void*) {
        retro_atomic_store_relaxed_int(
            &static_cast<Presenter*>(user)->m_immediate_swap_happened_this_field, 0);
      },
      this);
}

Presenter::~Presenter()
{
  event_hook_remove(&m_end_field_hook);
  event_hook_remove(&m_config_changed);
  tcache_entry_set(&m_xfb_entry, nullptr);
  tcache_entry_set(&m_handed_entry, nullptr);
  for (int i = 0; i < HELD_ENTRIES; i++)
    tcache_entry_set(&m_held_entries[i], nullptr);
  delete m_post_processor;
}

bool Presenter::Initialize()
{
  UpdateDrawRectangle();

  retro_atomic_store_relaxed_int(&m_immediate_swap_happened_this_field, 0);

  if (!gfx_is_headless())
  {
    SetBackbuffer(gfx_get_surface_info());

    delete m_post_processor;
    m_post_processor = new VideoCommon::PostProcessing();
    if (!m_post_processor->Initialize(m_backbuffer_format))
      return false;
  }

  return true;
}

bool Presenter::FetchXFB(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
  ReleaseXFBContentLock();
  u64 old_xfb_id = m_last_xfb_id;

  if (fb_width == 0 || fb_height == 0)
  {
    // Game is blanking the screen
    tcache_entry_set(&m_xfb_entry, nullptr);
    if (m_handed_entry && !m_handed_locked)
    {
      m_handed_entry->locks++;
      m_handed_locked = true;
    }
    m_xfb_rect = gfx_rect_make(0, 0, 0, 0);
    m_last_xfb_id = std::numeric_limits<u64>::max();
  }
  else
  {
    tcache_entry_set(&m_xfb_entry,
                     texture_cache_get_xfb(xfb_addr, fb_width, fb_height, fb_stride, &m_xfb_rect));
    /* no picture to show: the frontend keeps the one it has */
    if (m_xfb_entry)
    {
      m_last_xfb_id = m_xfb_entry->id;
      m_xfb_entry->locks++;
    }
  }
  m_last_xfb_addr = xfb_addr;
  m_last_xfb_ticks = ticks;
  m_last_xfb_width = fb_width;
  m_last_xfb_stride = fb_stride;
  m_last_xfb_height = fb_height;

  return old_xfb_id == m_last_xfb_id;
}

void Presenter::ViSwap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
  bool is_duplicate = FetchXFB(xfb_addr, fb_width, fb_stride, fb_height, ticks);

  struct present_info info
  {
    .present_count = m_present_count++, .emulated_timestamp = ticks, .frame_buffer_width = fb_width,
    .frame_buffer_height = fb_height,
  };

  if (is_duplicate)
  {
    info.frame_count = m_frame_count - 1;  // Previous frame
    info.reason = PRESENT_REASON_VIDEO_INTERFACE_DUPLICATE;
  }
  else
  {
    info.frame_count = m_frame_count++;
    info.reason = PRESENT_REASON_VIDEO_INTERFACE;
  }

  video_events_t& video_events = *video_events_get();

  if (!g_frontend_takes_frames)
  {
    m_last_xfb_id = std::numeric_limits<u64>::max();
    return;
  }

  if (!is_duplicate || !g_ActiveConfig.bSkipPresentingDuplicateXFBs)
  {
    Present();

    hookable_event_trigger(&video_events.after_present_event, &info);
  }
}

void Presenter::ImmediateSwap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height)
{
  if (retro_atomic_exchange_int(&m_immediate_swap_happened_this_field, 1) &&
      config_get_bool(&GFX_HACK_CAP_IMMEDIATE_XFB))
  {
    return;
  }

  const u64 ticks = m_next_swap_estimated_ticks;

  FetchXFB(xfb_addr, fb_width, fb_stride, fb_height, ticks);

  struct present_info info
  {
    .frame_count = m_frame_count++, .present_count = m_present_count++, .emulated_timestamp = ticks,
    .reason = PRESENT_REASON_IMMEDIATE, .frame_buffer_width = fb_width,
    .frame_buffer_height = fb_height,
  };

  video_events_t& video_events = *video_events_get();

  Present();

  hookable_event_trigger(&video_events.after_present_event, &info);
}

void Presenter::SetNextSwapEstimatedTicks(u64 ticks)
{
  m_next_swap_estimated_ticks = ticks;
}

void Presenter::SetBackbuffer(int backbuffer_width, int backbuffer_height)
{
  const bool is_first = m_backbuffer_width == 0 && m_backbuffer_height == 0;
  const bool size_changed =
      (m_backbuffer_width != backbuffer_width || m_backbuffer_height != backbuffer_height);
  m_backbuffer_width = backbuffer_width;
  m_backbuffer_height = backbuffer_height;
  UpdateDrawRectangle();

  OnBackbufferSet(size_changed, is_first);
}

void Presenter::SetBackbuffer(struct gfx_surface_info info)
{
  const bool is_first = m_backbuffer_width == 0 && m_backbuffer_height == 0;
  const bool size_changed =
      (m_backbuffer_width != (int)info.width || m_backbuffer_height != (int)info.height);
  m_backbuffer_width = info.width;
  m_backbuffer_height = info.height;
  m_backbuffer_scale = info.scale;
  m_backbuffer_format = info.format;

  OnBackbufferSet(size_changed, is_first);
}

void Presenter::OnBackbufferSet(bool size_changed, bool is_first_set)
{
  UpdateDrawRectangle();

  // Automatically update the resolution scale if the window size changed,
  // or if the game XFB resolution changed.
  if (size_changed && !is_first_set && g_ActiveConfig.iEFBScale == EFB_SCALE_AUTO_INTEGRAL &&
      m_auto_resolution_scale != AutoIntegralScale())
  {
    fbm_recreate(g_ActiveConfig.iEFBScale);
  }
  if (size_changed || is_first_set)
  {
    m_auto_resolution_scale = AutoIntegralScale();
  }
}

void Presenter::ConfigChanged(u32 changed_bits)
{
  // Stereo mode change requires recompiling our post processing pipeline.
  if (changed_bits & CONFIG_CHANGE_BIT_STEREO_MODE)
  {
    if (m_post_processor)
      m_post_processor->RecompilePipeline();
  }
}

void Presenter::ConvertStereoRectangle(const struct gfx_rect& rc, struct gfx_rect* out_left,
                                       struct gfx_rect* out_right) const
{
  // Resize target to half its original size
  auto draw_rc = rc;
  if (g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
  {
    // The height may be negative due to flipped rectangles
    int height = rc.bottom - rc.top;
    draw_rc.top += height / 4;
    draw_rc.bottom -= height / 4;
  }
  else
  {
    int width = rc.right - rc.left;
    draw_rc.left += width / 4;
    draw_rc.right -= width / 4;
  }

  // Create two target rectangle offset to the sides of the backbuffer
  auto left_rc = draw_rc;
  auto right_rc = draw_rc;
  if (g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
  {
    left_rc.top -= m_backbuffer_height / 4;
    left_rc.bottom -= m_backbuffer_height / 4;
    right_rc.top += m_backbuffer_height / 4;
    right_rc.bottom += m_backbuffer_height / 4;
  }
  else
  {
    left_rc.left -= m_backbuffer_width / 4;
    left_rc.right -= m_backbuffer_width / 4;
    right_rc.left += m_backbuffer_width / 4;
    right_rc.right += m_backbuffer_width / 4;
  }

  *out_left = left_rc;
  *out_right = right_rc;
}

struct gfx_rect Presenter::GetCustomCrop(const struct gfx_rect& rect) const
{
  if (!g_ActiveConfig.bCropCustom)
    return gfx_rect_make(0, 0, 0, 0);

  const int uncropped_source_width = gfx_rect_width(&rect);
  const int uncropped_source_height = gfx_rect_height(&rect);
  const int efb_scale = g_fbm.scale;

  // Determine amount of pixels to crop from the source rect.
  const int source_crop_left =
      MIN(g_ActiveConfig.iCropCustomLeft * efb_scale, uncropped_source_width);
  const int source_crop_right =
      MIN(g_ActiveConfig.iCropCustomRight * efb_scale, uncropped_source_width - source_crop_left);
  const int source_crop_top =
      MIN(g_ActiveConfig.iCropCustomTop * efb_scale, uncropped_source_height);
  const int source_crop_bottom =
      MIN(g_ActiveConfig.iCropCustomBottom * efb_scale, uncropped_source_height - source_crop_top);

  return gfx_rect_make(source_crop_left, source_crop_top, source_crop_right, source_crop_bottom);
}

struct gfx_rect Presenter::AdjustForCustomCrop(const struct gfx_rect& rect) const
{
  const struct gfx_rect crop = GetCustomCrop(rect);
  const struct gfx_rect cropped = gfx_rect_make(rect.left + crop.left, rect.top + crop.top,
                                                rect.right - crop.right, rect.bottom - crop.bottom);
  return cropped;
}

float Presenter::AdjustAspectRatioForCustomCrop(float input_aspect_ratio) const
{
  if (!g_ActiveConfig.bCropCustom)
    return input_aspect_ratio;

  const struct gfx_rect rect = m_xfb_rect;
  if (gfx_rect_width(&rect) <= 0 || gfx_rect_height(&rect) <= 0)
    return input_aspect_ratio;

  const struct gfx_rect cropped = AdjustForCustomCrop(rect);
  const float relative_width_difference =
      static_cast<float>(gfx_rect_width(&cropped)) / static_cast<float>(gfx_rect_width(&rect));
  const float relative_height_difference =
      static_cast<float>(gfx_rect_height(&cropped)) / static_cast<float>(gfx_rect_height(&rect));
  return input_aspect_ratio * (relative_width_difference / relative_height_difference);
}

float Presenter::CalculateDrawAspectRatio(bool allow_stretch) const
{
  return CalculateDrawAspectRatio(g_ActiveConfig.aspect_mode, allow_stretch);
}

float Presenter::CalculateDrawAspectRatio(aspect_mode_t aspect_mode, bool allow_stretch) const
{
  float resulting_aspect_ratio;

  if (!allow_stretch && aspect_mode == ASPECT_MODE_STRETCH)
    aspect_mode = ASPECT_MODE_AUTO;

  // If stretch is enabled, we prefer the aspect ratio of the window.
  if (aspect_mode == ASPECT_MODE_STRETCH)
  {
    resulting_aspect_ratio =
        (static_cast<float>(m_backbuffer_width) / static_cast<float>(m_backbuffer_height));
  }
  else
  {
    // The actual aspect ratio of the XFB texture is irrelevant, the VI one is the one that matters
    const video_interface_t* const vi = &Core::System::GetInstance().GetVideoInterface();
    const float vi_ratio = vi_aspect_ratio(vi);
    const float source_aspect_ratio = AdjustAspectRatioForCustomCrop(vi_ratio);

    // This will scale up the source ~4:3 resolution to its equivalent ~16:9 resolution
    if (aspect_mode == ASPECT_MODE_FORCE_WIDE ||
        (aspect_mode == ASPECT_MODE_AUTO && widescreen_is_game_widescreen()))
    {
      resulting_aspect_ratio = SourceAspectRatioToWidescreen(source_aspect_ratio);
    }
    else if (aspect_mode == ASPECT_MODE_CUSTOM)
    {
      resulting_aspect_ratio = source_aspect_ratio * (GetCustomAspectRatio() / (4.0f / 3.0f));
    }
    // For the "custom stretch" mode, we force the exact target aspect ratio, without
    // acknowledging the difference between the source aspect ratio and 4:3.
    else if (aspect_mode == ASPECT_MODE_CUSTOM_STRETCH)
    {
      resulting_aspect_ratio = GetCustomAspectRatio();
    }
    else if (aspect_mode == ASPECT_MODE_RAW)
    {
      resulting_aspect_ratio =
          m_xfb_entry ? (static_cast<float>(m_last_xfb_width) / m_last_xfb_height) : 1.f;
    }
    else
    {
      resulting_aspect_ratio = source_aspect_ratio;
    }
  }

  if (g_ActiveConfig.stereo_per_eye_resolution_full)
  {
    if (g_ActiveConfig.stereo_mode == STEREO_MODE_SIDE_BY_SIDE)
    {
      // Render twice as wide if using side-by-side 3D, since the 3D will halve the horizontal
      // resolution
      resulting_aspect_ratio *= 2.0;
    }
    else if (g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
    {
      // Render twice as tall if using top-and-bottom 3D, since the 3D will halve the vertical
      // resolution
      resulting_aspect_ratio /= 2.0;
    }
  }

  return resulting_aspect_ratio;
}

void Presenter::AdjustRectanglesToFitBounds(struct gfx_rect* target_rect,
                                            struct gfx_rect* source_rect, int fb_width,
                                            int fb_height)
{
  const int orig_target_width = gfx_rect_width(target_rect);
  const int orig_target_height = gfx_rect_height(target_rect);
  const int orig_source_width = gfx_rect_width(source_rect);
  const int orig_source_height = gfx_rect_height(source_rect);
  if (target_rect->left < 0)
  {
    const int offset = -target_rect->left;
    target_rect->left = 0;
    source_rect->left += offset * orig_source_width / orig_target_width;
  }
  if (target_rect->right > fb_width)
  {
    const int offset = target_rect->right - fb_width;
    target_rect->right -= offset;
    source_rect->right -= offset * orig_source_width / orig_target_width;
  }
  if (target_rect->top < 0)
  {
    const int offset = -target_rect->top;
    target_rect->top = 0;
    source_rect->top += offset * orig_source_height / orig_target_height;
  }
  if (target_rect->bottom > fb_height)
  {
    const int offset = target_rect->bottom - fb_height;
    target_rect->bottom -= offset;
    source_rect->bottom -= offset * orig_source_height / orig_target_height;
  }
}

void Presenter::ReleaseXFBContentLock()
{
  if (m_xfb_entry)
    m_xfb_entry->locks--;
}

u32 Presenter::AutoIntegralScale() const
{
  // Take the source/native resolution (XFB) and stretch it on the target (window) aspect ratio.
  // If the target resolution is larger (on either x or y), we scale the source
  // by a integer multiplier until it won't have to be scaled up anymore.
  // NOTE: this might conflict with "MAIN_RENDER_WINDOW_AUTOSIZE",
  // as they mutually influence each other.
  u32 source_width = m_last_xfb_width;
  u32 source_height = m_last_xfb_height;
  const u32 target_width = gfx_rect_width(&m_target_rectangle);
  const u32 target_height = gfx_rect_height(&m_target_rectangle);
  const float source_aspect_ratio = (float)source_width / source_height;
  const float target_aspect_ratio = (float)target_width / target_height;
  if (source_aspect_ratio >= target_aspect_ratio)
    source_width = std::round(source_height * target_aspect_ratio);
  else
    source_height = std::round(source_width / target_aspect_ratio);
  const u32 width_scale =
      source_width > 0 ? ((target_width + (source_width - 1)) / source_width) : 1;
  const u32 height_scale =
      source_height > 0 ? ((target_height + (source_height - 1)) / source_height) : 1;
  // Limit to the max to avoid creating textures larger than their max supported resolution.
  const u32 max_scale = static_cast<u32>(config_get_int(&GFX_MAX_EFB_SCALE));
  return MIN(MAX(width_scale, height_scale), max_scale);
}

void Presenter::SetSuggestedWindowSize(int width, int height)
{
  // While trying to guess the best window resolution, we can't allow it to use the
  // "ASPECT_MODE_STRETCH" setting because that would self influence the output result,
  // given it would be based on the previous frame resolution
  const bool allow_stretch = false;
  int out_width;
  int out_height;
  CalculateOutputDimensions(width, height, &out_width, &out_height, allow_stretch);

  // Track the last values of width/height to avoid sending a window resize event every frame.
  if (out_width == m_last_window_request_width && out_height == m_last_window_request_height)
    return;

  m_last_window_request_width = out_width;
  m_last_window_request_height = out_height;
  // Pass in the suggested window size. This might not always be acknowledged.
  host_request_render_window_size(out_width, out_height);
}

// Crop to exact forced aspect ratios if enabled and not ASPECT_MODE_STRETCH.
void Presenter::ApplyStandardAspectCrop(float* width, float* height, bool allow_stretch) const
{
  auto aspect_mode = g_ActiveConfig.aspect_mode;

  if (!allow_stretch && aspect_mode == ASPECT_MODE_STRETCH)
    aspect_mode = ASPECT_MODE_AUTO;

  if (!g_ActiveConfig.bCropToAspectRatio || aspect_mode == ASPECT_MODE_STRETCH ||
      aspect_mode == ASPECT_MODE_RAW)
  {
    return;
  }

  // Force aspect ratios by cropping the image.
  const float current_aspect = *width / *height;
  float expected_aspect;
  switch (aspect_mode)
  {
  default:
  case ASPECT_MODE_AUTO:
    expected_aspect = widescreen_is_game_widescreen() ? (16.0f / 9.0f) : (4.0f / 3.0f);
    break;
  case ASPECT_MODE_FORCE_WIDE:
    expected_aspect = 16.0f / 9.0f;
    break;
  case ASPECT_MODE_FORCE_STANDARD:
    expected_aspect = 4.0f / 3.0f;
    break;
  // For the custom (relative) case, we want to crop from the native aspect ratio
  // to the specific target one, as they likely have a small difference
  case ASPECT_MODE_CUSTOM:
  // There should be no cropping needed in the custom stretch case,
  // as output should always exactly match the target aspect ratio
  case ASPECT_MODE_CUSTOM_STRETCH:
    expected_aspect = GetCustomAspectRatio();
    break;
  }

  if (current_aspect > expected_aspect)
  {
    // keep height, crop width
    *width = *height * expected_aspect;
  }
  else
  {
    // keep width, crop height
    *height = *width / expected_aspect;
  }
}

void Presenter::UpdateDrawRectangle()
{
  const float draw_aspect_ratio = CalculateDrawAspectRatio();

  // Update aspect ratio hack values
  // Won't take effect until next frame
  // Don't know if there is a better place for this code so there isn't a 1 frame delay
  if (g_ActiveConfig.bWidescreenHack)
  {
    const video_interface_t* const vi = &Core::System::GetInstance().GetVideoInterface();
    float source_aspect_ratio = vi_aspect_ratio(vi);
    // If the game is meant to be in widescreen (or forced to),
    // scale the source aspect ratio to it.
    if (widescreen_is_game_widescreen())
      source_aspect_ratio = SourceAspectRatioToWidescreen(source_aspect_ratio);

    const float adjust = source_aspect_ratio / draw_aspect_ratio;
    if (adjust > 1)
    {
      // Vert+
      g_Config.fAspectRatioHackW = 1;
      g_Config.fAspectRatioHackH = 1 / adjust;
    }
    else
    {
      // Hor+
      g_Config.fAspectRatioHackW = adjust;
      g_Config.fAspectRatioHackH = 1;
    }
  }
  else
  {
    // Hack is disabled.
    g_Config.fAspectRatioHackW = 1;
    g_Config.fAspectRatioHackH = 1;
  }

  // The rendering window size
  const float win_width = static_cast<float>(m_backbuffer_width);
  const float win_height = static_cast<float>(m_backbuffer_height);
  const float win_aspect_ratio = win_width / win_height;

  float draw_width = draw_aspect_ratio;
  float draw_height = 1;

  // Crop the picture to a standard aspect ratio. (if enabled)
  float crop_width = draw_width;
  float crop_height = draw_height;
  ApplyStandardAspectCrop(&crop_width, &crop_height);
  const float crop_aspect_ratio = crop_width / crop_height;

  // scale the picture to fit the rendering window
  if (win_aspect_ratio >= crop_aspect_ratio)
  {
    // the window is flatter than the picture
    draw_width *= win_height / crop_height;
    crop_width *= win_height / crop_height;
    draw_height *= win_height / crop_height;
    crop_height = win_height;
  }
  else
  {
    // the window is skinnier than the picture
    draw_width *= win_width / crop_width;
    draw_height *= win_width / crop_width;
    crop_height *= win_width / crop_width;
    crop_width = win_width;
  }

  int int_draw_width;
  int int_draw_height;

  if (g_ActiveConfig.aspect_mode != ASPECT_MODE_RAW || !m_xfb_entry)
  {
    // Find the best integer resolution: the closest aspect ratio with the least black bars.
    // This should have no influence if "ASPECT_MODE_STRETCH" is active.
    const float updated_draw_aspect_ratio = draw_width / draw_height;
    FindClosestIntegerResolution(draw_width, draw_height, updated_draw_aspect_ratio,
                                 &int_draw_width, &int_draw_height);
    if (!g_ActiveConfig.bCropToAspectRatio)
    {
      if (g_ActiveConfig.aspect_mode != ASPECT_MODE_STRETCH)
      {
        const struct gfx_rect rect = AdjustForCustomCrop(m_xfb_rect);
        TryToSnapToXFBSize(int_draw_width, int_draw_height, gfx_rect_width(&rect),
                           gfx_rect_height(&rect));
      }
      // We can't draw something bigger than the window, it will crop
      int_draw_width = MIN(int_draw_width, static_cast<int>(win_width));
      int_draw_height = MIN(int_draw_height, static_cast<int>(win_height));
    }
  }
  else
  {
    const struct gfx_rect rect = AdjustForCustomCrop(m_xfb_rect);
    int_draw_width = gfx_rect_width(&rect);
    int_draw_height = gfx_rect_height(&rect);
  }

  m_target_rectangle.left = static_cast<int>(std::round(win_width / 2.0 - int_draw_width / 2.0));
  m_target_rectangle.top = static_cast<int>(std::round(win_height / 2.0 - int_draw_height / 2.0));
  m_target_rectangle.right = m_target_rectangle.left + int_draw_width;
  m_target_rectangle.bottom = m_target_rectangle.top + int_draw_height;
}

void Presenter::ScaleToDisplayAspectRatio(const int width, const int height, float* out_width,
                                          float* out_height, bool allow_stretch) const
{
  // Scale either the width or height depending the content aspect ratio.
  // This way we preserve as much resolution as possible when scaling.
  float scaled_width = static_cast<float>(width);
  float scaled_height = static_cast<float>(height);
  const float draw_aspect = CalculateDrawAspectRatio(allow_stretch);
  if (scaled_width / scaled_height >= draw_aspect)
    scaled_height = scaled_width / draw_aspect;
  else
    scaled_width = scaled_height * draw_aspect;
  *out_width = scaled_width;
  *out_height = scaled_height;
}

void Presenter::CalculateOutputDimensions(int width, int height, int* out_width, int* out_height,
                                          bool allow_stretch) const
{
  // Protect against zero width and height, a minimum of 1 will do
  width = MAX(width, 1);
  height = MAX(height, 1);

  float scaled_width;
  float scaled_height;
  ScaleToDisplayAspectRatio(width, height, &scaled_width, &scaled_height, allow_stretch);

  // Apply crop if enabled.
  ApplyStandardAspectCrop(&scaled_width, &scaled_height, allow_stretch);

  auto aspect_mode = g_ActiveConfig.aspect_mode;

  if (!allow_stretch && aspect_mode == ASPECT_MODE_STRETCH)
    aspect_mode = ASPECT_MODE_AUTO;

  if (!g_ActiveConfig.bCropToAspectRatio && aspect_mode != ASPECT_MODE_STRETCH)
  {
    // Find the closest integer resolution for the aspect ratio,
    // this avoids a small black line from being drawn on one of the four edges
    const float draw_aspect_ratio = CalculateDrawAspectRatio(allow_stretch);
    int int_width;
    int int_height;
    FindClosestIntegerResolution(scaled_width, scaled_height, draw_aspect_ratio, &int_width,
                                 &int_height);
    if (aspect_mode != ASPECT_MODE_RAW)
    {
      TryToSnapToXFBSize(int_width, int_height, gfx_rect_width(&m_xfb_rect),
                         gfx_rect_height(&m_xfb_rect));
    }
    width = int_width;
    height = int_height;
  }
  else
  {
    width = static_cast<int>(std::ceil(scaled_width));
    height = static_cast<int>(std::ceil(scaled_height));
  }

  *out_width = width;
  *out_height = height;
}

void Presenter::RenderXFBToScreen(const struct gfx_rect& target_rc,
                                  const struct gfx_texture* source_texture,
                                  const struct gfx_rect& source_rc)
{
  if (g_ActiveConfig.stereo_mode == STEREO_MODE_QUAD_BUFFER &&
      g_backend_info.bUsesExplictQuadBuffering)
  {
    // Quad-buffered stereo is annoying on GL.
    gfx_select_left_buffer();
    m_post_processor->BlitFromTexture(target_rc, source_rc, source_texture, 0);

    gfx_select_right_buffer();
    m_post_processor->BlitFromTexture(target_rc, source_rc, source_texture, 1);

    gfx_select_main_buffer();
  }
  else if (g_ActiveConfig.stereo_mode == STEREO_MODE_SIDE_BY_SIDE ||
           g_ActiveConfig.stereo_mode == STEREO_MODE_TOP_AND_BOTTOM)
  {
    struct gfx_rect left_rc;
    struct gfx_rect right_rc;
    ConvertStereoRectangle(target_rc, &left_rc, &right_rc);

    m_post_processor->BlitFromTexture(left_rc, source_rc, source_texture, 0);
    m_post_processor->BlitFromTexture(right_rc, source_rc, source_texture, 1);
  }
  // Every other case will be treated the same (stereo or not).
  // If there's multiple source layers, they should all be copied.
  else
  {
    m_post_processor->BlitFromTexture(target_rc, source_rc, source_texture);
  }
}

void Presenter::Present()
{
  m_present_count++;

  if (gfx_is_headless() || !m_xfb_entry)
    return;

  if (!gfx_supports_utility_drawing())
  {
    // Video Software doesn't support drawing a UI or doing post-processing
    // So just show the XFB
    if (m_xfb_entry)
    {
      const struct gfx_rect rect = AdjustForCustomCrop(m_xfb_rect);
      gfx_show_image(m_xfb_entry->texture, &rect);

      // Update the window size based on the frame that was just rendered.
      // Due to depending on guest state, we need to call this every frame.
      SetSuggestedWindowSize(gfx_rect_width(&rect), gfx_rect_height(&rect));
    }
    return;
  }

  // Since we use the common pipelines here and draw vertices if a batch is currently being
  // built by the vertex loader, we end up trampling over its pointer, as we share the buffer
  // with the loader, and it has not been unmapped yet. Force a pipeline flush to avoid this.
  vertex_manager_flush();

  UpdateDrawRectangle();

  /* the GBAs' screens go over the picture: drawn then, not handed on */
  const bool gba_screens = GBAScreensUpdate();
  if (!gba_screens && PresentXFBInPlace())
  {
    const struct gfx_rect rect = AdjustForCustomCrop(m_xfb_rect);
    SetSuggestedWindowSize(gfx_rect_width(&rect), gfx_rect_height(&rect));
    return;
  }

  gfx_begin_utility_drawing();
  const bool backbuffer_bound = gfx_bind_backbuffer();

  // Render the XFB to the screen.
  if (backbuffer_bound && m_xfb_entry)
  {
    // Adjust the source rectangle instead of using an oversized viewport to render the XFB.
    struct gfx_rect render_target_rc = GetTargetRectangle();
    struct gfx_rect render_source_rc = AdjustForCustomCrop(m_xfb_rect);
    AdjustRectanglesToFitBounds(&render_target_rc, &render_source_rc, m_backbuffer_width,
                                m_backbuffer_height);
    RenderXFBToScreen(render_target_rc, m_xfb_entry->texture, render_source_rc);
    if (gba_screens)
      GBAScreensDraw(m_post_processor, m_backbuffer_width, m_backbuffer_height);
  }

  // Present to the window system.
  gfx_present_backbuffer();

  /* what the frontend shows now was drawn */
  ReleaseHandedEntry();
  PruneHeldEntries();

  if (m_xfb_entry)
  {
    // Update the window size based on the frame that was just rendered.
    // Due to depending on guest state, we need to call this every frame.
    const struct gfx_rect rect = AdjustForCustomCrop(m_xfb_rect);
    SetSuggestedWindowSize(gfx_rect_width(&rect), gfx_rect_height(&rect));
  }

  gfx_end_utility_drawing();
}

bool Presenter::PresentXFBInPlace()
{
  const struct gfx_texture* texture = m_xfb_entry->texture;
  const struct gfx_texture_config& config = texture->config;
  struct gfx_rect target_rc = GetTargetRectangle();
  struct gfx_rect source_rc = AdjustForCustomCrop(m_xfb_rect);
  int width;
  int height;

  AdjustRectanglesToFitBounds(&target_rc, &source_rc, m_backbuffer_width, m_backbuffer_height);
  width = gfx_rect_width(&source_rc);
  height = gfx_rect_height(&source_rc);

  /* what the draw would do is a copy: one layer, no correction or
   * resampling, the whole backbuffer from the texture's top-left corner
   * at the same size */
  if (g_ActiveConfig.stereo_mode != STEREO_MODE_OFF ||
      g_ActiveConfig.color_correction.bCorrectColorSpace ||
      g_ActiveConfig.color_correction.bCorrectGamma || m_backbuffer_format != GFX_TEXFMT_RGBA8 ||
      config.format != GFX_TEXFMT_RGBA8 || config.layers != 1 || config.levels != 1)
  {
    return false;
  }
  if (source_rc.left != 0 || source_rc.top != 0 || target_rc.left != 0 || target_rc.top != 0 ||
      gfx_rect_width(&target_rc) != m_backbuffer_width ||
      gfx_rect_height(&target_rc) != m_backbuffer_height)
  {
    return false;
  }
  /* of another size it would be stretched over the whole backbuffer: for the temporal upscaler
   * it goes as it is, the size its depth and motion vectors are, and the frontend stretches it */
  if ((width != m_backbuffer_width || height != m_backbuffer_height) &&
      (!upscaler_active() || width > m_backbuffer_width || height > m_backbuffer_height ||
       m_xfb_entry->lend_slot < 0))
  {
    return false;
  }

  {
    const int free_place = PruneHeldEntries();
    int i;

    /* every place held is one more picture in flight than an output
     * keeps: drawn this time */
    if (free_place < 0)
      return false;
    /* the depth and motion vectors drawn with it, lent with it, or none */
    {
      struct gfx_texture* depth = nullptr;
      struct gfx_texture* motion_vectors = nullptr;
      const bool lent =
          fbm_lent(m_xfb_entry->lend_slot, m_xfb_entry->lend_generation, &depth, &motion_vectors);
      FrameOutputLendNext(depth, motion_vectors, lent ? m_xfb_entry->lend_slot : -1);
    }
    if (!gfx_present_texture(texture, static_cast<u32>(width), static_cast<u32>(height)))
      return false;
    for (i = 0; i < HELD_ENTRIES && m_held_entries[i] != m_xfb_entry; i++)
    {
    }
    if (i == HELD_ENTRIES)
      tcache_entry_set(&m_held_entries[free_place], m_xfb_entry);
  }

  ReleaseHandedEntry();
  tcache_entry_set(&m_handed_entry, m_xfb_entry);
  return true;
}

u32 Presenter::GetLentBusy() const
{
  u32 busy = 0;
  int i;

  if (m_xfb_entry && m_xfb_entry->lend_slot >= 0)
    busy |= 1u << m_xfb_entry->lend_slot;
  if (m_handed_entry && m_handed_entry->lend_slot >= 0)
    busy |= 1u << m_handed_entry->lend_slot;
  for (i = 0; i < HELD_ENTRIES; i++)
  {
    if (m_held_entries[i] && m_held_entries[i]->lend_slot >= 0)
      busy |= 1u << m_held_entries[i]->lend_slot;
  }
  return busy;
}

int Presenter::PruneHeldEntries()
{
  int free_place = -1;
  int i;

  for (i = 0; i < HELD_ENTRIES; i++)
  {
    if (m_held_entries[i] && !gfx_is_texture_held(m_held_entries[i]->texture))
      tcache_entry_set(&m_held_entries[i], nullptr);
    if (!m_held_entries[i])
      free_place = i;
  }
  return free_place;
}

void Presenter::ReleaseHandedEntry()
{
  if (m_handed_locked)
    m_handed_entry->locks--;
  m_handed_locked = false;
  tcache_entry_set(&m_handed_entry, nullptr);
}

void Presenter::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_frame_count);
  POINTER_WRAP_DO(p, m_last_xfb_ticks);
  POINTER_WRAP_DO(p, m_last_xfb_addr);
  POINTER_WRAP_DO(p, m_last_xfb_width);
  POINTER_WRAP_DO(p, m_last_xfb_stride);
  POINTER_WRAP_DO(p, m_last_xfb_height);

  // If we're loading and there is a last XFB, re-display it.
  if (pointer_wrap_is_read(p) && m_last_xfb_stride != 0)
  {
    // This technically counts as the end of the frame
    hookable_event_trigger(&video_events_get()->after_frame_event, nullptr);

    m_next_swap_estimated_ticks = m_last_xfb_ticks;

    retro_atomic_store_relaxed_int(&m_immediate_swap_happened_this_field, 0);

    /* shown inside the next retro_run, where the frontend takes pictures,
     * by the next field: never taken for a repeat of what was shown
     * before the load */
    m_last_xfb_id = std::numeric_limits<u64>::max();
  }
}

}  // namespace VideoCommon

void video_present_backbuffer_size(unsigned* width, unsigned* height)
{
  *width = g_presenter ? (unsigned)g_presenter->GetBackbufferWidth() : 0;
  *height = g_presenter ? (unsigned)g_presenter->GetBackbufferHeight() : 0;
}

/* For C (VideoCommon/VideoC.h) */
int presenter_frame_count(void)
{
  return g_presenter->FrameCount();
}

u32 presenter_auto_integral_scale(void)
{
  return g_presenter->AutoIntegralScale();
}
