// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <type_traits>

#include "Common/CommonTypes.h"

#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VideoEvents.h"

struct gfx_vertex_format;
struct pointer_wrap;

constexpr u32 NUM_EFB_REINTERPRET_TYPES = 6;

class FramebufferManager final
{
public:
  FramebufferManager();
  ~FramebufferManager();

  // Does not require the framebuffer to be created. Slower than direct queries.
  static u32 GetEFBColorFormat();
  static u32 GetEFBDepthFormat();
  static u32 GetEFBDepthCopyFormat();
  static struct gfx_texture_config GetEFBColorTextureConfig(u32 width, u32 height);
  static struct gfx_texture_config GetEFBDepthTextureConfig(u32 width, u32 height);

  // Accessors.
  struct gfx_texture* GetEFBColorTexture() const { return m_efb_color_texture; }
  struct gfx_texture* GetEFBDepthTexture() const { return m_efb_depth_texture; }
  // The temporal upscaler's motion vectors, beside the colour; nullptr when not drawn
  struct gfx_texture* GetEFBMotionVectorTexture() const { return m_efb_mv_texture; }
  struct gfx_framebuffer* GetEFBFramebuffer() const { return m_efb_framebuffer; }
  u32 GetEFBWidth() const { return m_efb_color_texture->config.width; }
  u32 GetEFBHeight() const { return m_efb_color_texture->config.height; }
  u32 GetEFBLayers() const { return m_efb_color_texture->config.layers; }
  u32 GetEFBSamples() const { return m_efb_color_texture->config.samples; }
  bool IsEFBMultisampled() const { return (m_efb_color_texture->config.samples > 1); }
  bool IsEFBStereo() const { return m_efb_color_texture->config.layers > 1; }
  FramebufferState GetEFBFramebufferState() const;

  // The temporal upscaler's depth and motion vectors are lent with the picture drawn over them,
  // not copied: the EFB draws the next one over another of a ring of them. None while the
  // motion vectors are not drawn.
  enum
  {
    LEND_SLOTS = 6
  };
  // At a copy from the EFB's top-left corner whose clear after clears the motion vectors (with
  // the colour or the depth): lends the depth and motion vectors drawn so far (their slot and
  // generation), and the EFB goes on over a slot not in busy (a bit for each slot a picture
  // still shown or handed on was lent). Its depth is kept where the copy (srcRect, native)
  // leaves it out, or everywhere when the clear does not clear it (depth_cleared). False:
  // nothing lent.
  bool LendEFB(const struct gfx_rect& srcRect, bool depth_cleared, u32 busy, s8* slot,
               u32* generation);
  // What was lent in the slot of that generation; false when it is drawn over again since
  bool GetLent(s8 slot, u32 generation, struct gfx_texture** depth,
               struct gfx_texture** motion_vectors) const;

  // EFB coordinate conversion functions
  // Use this to convert a whole native EFB rect to backbuffer coordinates
  struct gfx_rect ConvertEFBRectangle(const struct gfx_rect& rc) const;

  unsigned int GetEFBScale() const;

  // Use this to upscale native EFB coordinates to IDEAL internal resolution
  int EFBToScaledX(int x) const;
  int EFBToScaledY(int y) const;

  // Floating point versions of the above - only use them if really necessary
  float EFBToScaledXf(float x) const;
  float EFBToScaledYf(float y) const;

  // First-time setup.
  bool Initialize(int efb_scale);

  // Recreate EFB framebuffers, call when the EFB size (IR) changes.
  void RecreateEFBFramebuffer(int efb_scale);

  // Recompile shaders, use when MSAA mode changes.
  void RecompileShaders();

  void BindEFBFramebuffer();

  // Resolve color/depth textures to a non-msaa texture, and return it.
  struct gfx_texture* ResolveEFBColorTexture(const struct gfx_rect& region);
  struct gfx_texture* ResolveEFBDepthTexture(const struct gfx_rect& region,
                                             bool force_r32f = false);

  // Reinterpret pixel format of EFB color texture.
  // Assumes no render pass is currently in progress.
  // Swaps EFB framebuffers, so re-bind afterwards.
  bool ReinterpretPixelData(EFBReinterpretType convtype);
  PixelFormat GetPrevPixelFormat() const { return m_prev_efb_format; }
  void StorePixelFormat(PixelFormat new_format) { m_prev_efb_format = new_format; }

  // Clears the EFB using shaders.
  void ClearEFB(const struct gfx_rect& rc, bool clear_color, bool clear_alpha, bool clear_z,
                u32 color, u32 z, PixelFormat pixel_format);

  struct gfx_pipeline* GetClearPipeline(bool clear_color, bool clear_alpha, bool clear_z) const;

  // Reads a framebuffer value back from the GPU. This may block if the cache is not current.
  u32 PeekEFBColor(u32 x, u32 y);
  float PeekEFBDepth(u32 x, u32 y);
  void SetEFBCacheTileSize(u32 size);
  void InvalidatePeekCache(bool forced = true);
  void RefreshPeekCache();
  void FlagPeekCacheAsOutOfDate();
  void EndOfFrame();

  // Writes a value to the framebuffer. This will never block, and writes will be batched.
  void PokeEFBColor(u32 x, u32 y, u32 color);
  void PokeEFBDepth(u32 x, u32 y, float depth);
  void FlushEFBPokes();

  // Save state load/save.
  void DoState(struct pointer_wrap* p);

protected:
  struct EFBPokeVertex
  {
    float position[4];
    u32 color;
  };
  static_assert(std::is_standard_layout<EFBPokeVertex>::value, "EFBPokeVertex is standard-layout");

  struct EFBCacheTile
  {
    bool present;
    u8 frame_access_mask;
  };

  // EFB cache - for CPU EFB access
  // Tiles are ordered left-to-right, then top-to-bottom
  struct EFBCacheData
  {
    struct gfx_texture* texture;
    struct gfx_framebuffer* framebuffer;
    struct gfx_staging_texture* readback_texture;
    struct gfx_pipeline* copy_pipeline;
    // num_tiles of them, kept as they grow
    EFBCacheTile* tiles;
    u32 num_tiles;
    u32 tiles_capacity;
    bool out_of_date;
    bool has_active_tiles;
    bool needs_refresh;
    bool needs_flush;
  };

  bool CreateEFBFramebuffer(int efb_scale);
  void DestroyEFBFramebuffer();

  bool CompileConversionPipelines();
  void DestroyConversionPipelines();

  bool CompileReadbackPipelines();
  void DestroyReadbackPipelines();

  bool CreateReadbackFramebuffer();
  void DestroyReadbackFramebuffer();

  bool CompileClearPipelines();
  void DestroyClearPipelines();

  bool CompilePokePipelines();
  void DestroyPokePipelines();

  bool IsUsingTiledEFBCache() const;
  bool IsEFBCacheTilePresent(bool depth, u32 x, u32 y, u32* tile_index) const;
  struct gfx_rect GetEFBCacheTileRect(u32 tile_index) const;
  void PopulateEFBCache(bool depth, u32 tile_index, bool async = false);

  void CreatePokeVertices(EFBPokeVertex** list, size_t* count, u32 x, u32 y, float z,
                          u32 color);

  void DrawPokeVertices(const EFBPokeVertex* vertices, u32 vertex_count,
                        const struct gfx_pipeline* pipeline);

  void CalculateTargetSize(int efb_scale, u32* width, u32* height);

  void DoLoadState(struct pointer_wrap* p);
  void DoSaveState(struct pointer_wrap* p);

  float m_efb_scale = 1.0f;
  PixelFormat m_prev_efb_format;

  struct gfx_texture* m_efb_color_texture = nullptr;
  struct gfx_texture* m_efb_convert_color_texture = nullptr;
  struct gfx_texture* m_efb_depth_texture = nullptr;
  struct gfx_texture* m_efb_mv_texture = nullptr;
  struct gfx_texture* m_efb_resolve_color_texture = nullptr;
  struct gfx_texture* m_efb_depth_resolve_texture = nullptr;

  struct gfx_framebuffer* m_efb_framebuffer = nullptr;
  struct gfx_framebuffer* m_efb_convert_framebuffer = nullptr;

  // The ring of lent depth and motion vectors; slot 0 is the EFB's first. framebuffers[0] draws
  // to the colour texture the EFB was made with, [1] to the one it swaps with to convert.
  struct LendSlot
  {
    struct gfx_texture* depth;
    struct gfx_texture* motion_vectors;
    struct gfx_framebuffer* framebuffers[2];
    u32 generation;
  };
  LendSlot m_lend[LEND_SLOTS] = {};
  u32 m_lend_slots = 0;
  u32 m_lend_current = 0;
  // the EFB's colour is the one it swapped to (framebuffers[1])
  bool m_efb_color_swapped = false;
  struct gfx_framebuffer* m_efb_color_resolve_framebuffer = nullptr;
  struct gfx_framebuffer* m_efb_depth_resolve_framebuffer = nullptr;
  struct gfx_pipeline* m_efb_color_resolve_pipeline = nullptr;
  struct gfx_pipeline* m_efb_depth_resolve_pipeline = nullptr;

  // Pipeline for restoring the contents of the EFB from a save state
  struct gfx_pipeline* m_efb_restore_pipeline = nullptr;

  // Format conversion shaders
  struct gfx_pipeline* m_format_conversion_pipelines[6] = {};

  // EFB cache - for CPU EFB access (EFB peeks/pokes), not for EFB copies

  // Width and height of a tile in pixels at 1x IR. 0 indicates non-tiled, in which case a single
  // tile is used for the entire EFB.
  // Note that as EFB peeks and pokes are a CPU feature, they always operate at 1x IR.
  u32 m_efb_cache_tile_size = 0;
  // Number of tiles that make up a row in m_efb_color_cache.tiles / m_efb_depth_cache.tiles.
  u32 m_efb_cache_tile_row_stride = 1;
  EFBCacheData m_efb_color_cache = {};
  EFBCacheData m_efb_depth_cache = {};

  // EFB clear pipelines
  // Indexed by [color_write_enabled][alpha_write_enabled][depth_write_enabled]
  struct gfx_pipeline* m_clear_pipelines[2][2][2] = {};

  // EFB poke drawing setup
  struct gfx_vertex_format* m_poke_vertex_format = nullptr;
  struct gfx_pipeline* m_color_poke_pipeline = nullptr;
  struct gfx_pipeline* m_depth_poke_pipeline = nullptr;
  // the pokes batched to draw, room for MAX_POKE_VERTICES once the game pokes
  EFBPokeVertex* m_color_poke_vertices = nullptr;
  EFBPokeVertex* m_depth_poke_vertices = nullptr;
  size_t m_num_color_poke_vertices = 0;
  size_t m_num_depth_poke_vertices = 0;

  event_hook_t m_end_of_frame_event = {};
};

extern FramebufferManager* g_framebuffer_manager;
