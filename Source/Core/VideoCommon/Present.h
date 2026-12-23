// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/MathUtil.h"

#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/TextureConfig.h"
#include "VideoCommon/VideoCommon.h"

#include <memory>

#include <retro_atomic.h>

class AbstractTexture;
struct SurfaceInfo;
enum class AspectMode : int;

namespace VideoCommon
{
class PostProcessing;
/* Set while retro_run runs the emulation, the only time the frontend
 * takes pictures: a field swapped at any other time, while a state is
 * saved or loaded say, is not presented, and the next field is. */
extern bool g_frontend_takes_frames;
// Presenter is a class that deals with putting the final XFB on the screen.
// It also handles post-processing.
class Presenter final
{
public:
  Presenter();
  ~Presenter();
  Presenter(const Presenter&) = delete;
  Presenter& operator=(const Presenter&) = delete;

  void ViSwap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);
  void ImmediateSwap(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height);

  void SetNextSwapEstimatedTicks(u64 ticks);

  void Present();
  void ClearLastXfbId() { m_last_xfb_id = std::numeric_limits<u64>::max(); }

  bool Initialize();

  void ConfigChanged(u32 changed_bits);

  // Window resolution (display resolution if fullscreen)
  int GetBackbufferWidth() const { return m_backbuffer_width; }
  int GetBackbufferHeight() const { return m_backbuffer_height; }
  float GetBackbufferScale() const { return m_backbuffer_scale; }
  u32 AutoIntegralScale() const;
  AbstractTextureFormat GetBackbufferFormat() const { return m_backbuffer_format; }
  void SetSuggestedWindowSize(int width, int height);
  void SetBackbuffer(int backbuffer_width, int backbuffer_height);
  void SetBackbuffer(SurfaceInfo info);
  void OnBackbufferSet(bool size_changed, bool is_first_set);

  void UpdateDrawRectangle();

  // Get the amount of pixels the given rect should be cropped on all sides from custom cropping.
  MathUtil::Rectangle<int> GetCustomCrop(const MathUtil::Rectangle<int>& rect) const;

  // Crop the given rectangle by the custom cropping.
  MathUtil::Rectangle<int> AdjustForCustomCrop(const MathUtil::Rectangle<int>& rect) const;

  // Modify an aspect ratio by the aspect ratio change that custom cropping will apply.
  float AdjustAspectRatioForCustomCrop(float input_aspect_ratio) const;

  // Returns the target aspect ratio the XFB output should be drawn with.
  float CalculateDrawAspectRatio(bool allow_stretch = true) const;
  // The same for another aspect mode than the configured one
  float CalculateDrawAspectRatio(AspectMode aspect_mode, bool allow_stretch) const;

  // Crops the target rectangle to the framebuffer dimensions, reducing the size of the source
  // rectangle if it is greater. Works even if the source and target rectangles don't have a
  // 1:1 pixel mapping, scaling as appropriate.
  void AdjustRectanglesToFitBounds(MathUtil::Rectangle<int>* target_rect,
                                   MathUtil::Rectangle<int>* source_rect, int fb_width,
                                   int fb_height);

  void ReleaseXFBContentLock();

  /* Hands the frontend the XFB texture itself when drawing it would be a
   * plain copy of all of it onto all of the backbuffer; false when that
   * takes a draw, or the backend only hands on its own targets. */
  bool PresentXFBInPlace();

  // Draws the specified XFB buffer to the screen, performing any post-processing.
  // Assumes that the backbuffer has already been bound and cleared.
  void RenderXFBToScreen(const MathUtil::Rectangle<int>& target_rc,
                         const AbstractTexture* source_texture,
                         const MathUtil::Rectangle<int>& source_rc);

  VideoCommon::PostProcessing* GetPostProcessor() const { return m_post_processor; }

  int FrameCount() const { return m_frame_count; }

  void DoState(struct pointer_wrap* p);

  const MathUtil::Rectangle<int>& GetTargetRectangle() const { return m_target_rectangle; }

private:
  // Fetches the XFB texture from the texture cache.
  // Returns true the contents have changed since last time
  bool FetchXFB(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);


  void OnBackBufferSizeChanged();

  // Scales a raw XFB resolution to the target (display) aspect ratio,
  // also accounting for crop and other minor adjustments
  void CalculateOutputDimensions(int width, int height, int* out_width, int* out_height,
                                 bool allow_stretch = true) const;
  // Crops width and height in place to the forced aspect ratio, if any
  void ApplyStandardAspectCrop(float* width, float* height, bool allow_stretch = true) const;
  // Scales a raw XFB resolution to the target (display) aspect ratio
  void ScaleToDisplayAspectRatio(int width, int height, float* out_width, float* out_height,
                                 bool allow_stretch = true) const;

  // Use this to convert a single target rectangle to two stereo rectangles
  void ConvertStereoRectangle(const MathUtil::Rectangle<int>& rc,
                              MathUtil::Rectangle<int>* out_left,
                              MathUtil::Rectangle<int>* out_right) const;

  // Backbuffer (window) size and render area
  int m_backbuffer_width = 0;
  int m_backbuffer_height = 0;
  float m_backbuffer_scale = 1.0f;
  AbstractTextureFormat m_backbuffer_format = AbstractTextureFormat::Undefined;


  // The presentation rectangle.
  // Width and height correspond to the final output resolution.
  // Offsets imply black borders (if the window aspect ratio doesn't match the game's one).
  MathUtil::Rectangle<int> m_target_rectangle = {};

  u32 m_auto_resolution_scale = 1;

  RcTcacheEntry m_xfb_entry;
  // Internal resolution multiplier scaled XFB size
  MathUtil::Rectangle<int> m_xfb_rect{0, 0, MAX_XFB_WIDTH, MAX_XFB_HEIGHT};

  /* The XFB copy last handed on in place, while the frontend shows it.
   * Fields that repeat it keep it as m_xfb_entry, locked; fields that
   * blank the screen present nothing, so it is locked here until a
   * picture replaces it. */
  RcTcacheEntry m_handed_entry;
  bool m_handed_locked = false;

  void ReleaseHandedEntry();

  /* The XFB copies handed on in place that whoever shows the pictures may
   * still read, from another thread with a threaded output: kept alive,
   * so their textures go to nothing else, until the output lets them go. */
  enum
  {
    HELD_ENTRIES = 4
  };
  RcTcacheEntry m_held_entries[HELD_ENTRIES];

  /* Lets go of those the output no longer holds; the index of a free
   * place, or -1. */
  int PruneHeldEntries();

public:
  /* The places of the EFB's ring whose depth and motion vectors were lent
   * with a picture still shown, or that may yet be (a bit each) */
  u32 GetLentBusy() const;

private:
  // Tracking of XFB textures so we don't render duplicate frames.
  u64 m_last_xfb_id = std::numeric_limits<u64>::max();

  // These will be set on the first call to SetSuggestedWindowSize.
  int m_last_window_request_width = 0;
  int m_last_window_request_height = 0;

  // made by Initialize, kept until the presenter goes
  VideoCommon::PostProcessing* m_post_processor = nullptr;

  u64 m_frame_count = 0;
  u64 m_present_count = 0;

  // XFB tracking
  u64 m_last_xfb_ticks = 0;
  u32 m_last_xfb_addr = 0;
  // Native XFB width
  u32 m_last_xfb_width = MAX_XFB_WIDTH;
  u32 m_last_xfb_stride = 0;
  // Native XFB height
  u32 m_last_xfb_height = MAX_XFB_HEIGHT;

  Common::EventHook m_config_changed;
  Common::EventHook m_end_field_hook;

  // Calculated from the previous swap time and current refresh rate.
  // Can be used for presentation of ImmediateXFB swaps which don't have timing information.
  u64 m_next_swap_estimated_ticks = 0;

  retro_atomic_int_t m_immediate_swap_happened_this_field{};
};

}  // namespace VideoCommon

extern VideoCommon::Presenter* g_presenter;
