// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"

#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/TextureConfig.h"
#include "VideoCommon/VideoEvents.h"

class NativeVertexFormat;
struct pointer_wrap;

enum class EFBReinterpretType
{
  RGB8ToRGB565 = 0,
  RGB8ToRGBA6 = 1,
  RGBA6ToRGB8 = 2,
  RGBA6ToRGB565 = 3,
  RGB565ToRGB8 = 4,
  RGB565ToRGBA6 = 5
};
constexpr u32 NUM_EFB_REINTERPRET_TYPES = 6;

class FramebufferManager final
{
public:
  FramebufferManager();
  ~FramebufferManager();

  // Does not require the framebuffer to be created. Slower than direct queries.
  static AbstractTextureFormat GetEFBColorFormat();
  static AbstractTextureFormat GetEFBDepthFormat();
  static AbstractTextureFormat GetEFBDepthCopyFormat();
  static TextureConfig GetEFBColorTextureConfig(u32 width, u32 height);
  static TextureConfig GetEFBDepthTextureConfig(u32 width, u32 height);

  // Accessors.
  AbstractTexture* GetEFBColorTexture() const { return m_efb_color_texture; }
  AbstractTexture* GetEFBDepthTexture() const { return m_efb_depth_texture; }
  // The temporal upscaler's motion vectors, beside the colour; nullptr when not drawn
  AbstractTexture* GetEFBMotionVectorTexture() const { return m_efb_mv_texture; }
  AbstractFramebuffer* GetEFBFramebuffer() const { return m_efb_framebuffer; }
  u32 GetEFBWidth() const { return m_efb_color_texture->GetWidth(); }
  u32 GetEFBHeight() const { return m_efb_color_texture->GetHeight(); }
  u32 GetEFBLayers() const { return m_efb_color_texture->GetLayers(); }
  u32 GetEFBSamples() const { return m_efb_color_texture->GetSamples(); }
  bool IsEFBMultisampled() const { return m_efb_color_texture->IsMultisampled(); }
  bool IsEFBStereo() const { return m_efb_color_texture->GetLayers() > 1; }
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
  bool LendEFB(const MathUtil::Rectangle<int>& srcRect, bool depth_cleared, u32 busy, s8* slot,
               u32* generation);
  // What was lent in the slot of that generation; false when it is drawn over again since
  bool GetLent(s8 slot, u32 generation, AbstractTexture** depth,
               AbstractTexture** motion_vectors) const;

  // EFB coordinate conversion functions
  // Use this to convert a whole native EFB rect to backbuffer coordinates
  MathUtil::Rectangle<int> ConvertEFBRectangle(const MathUtil::Rectangle<int>& rc) const;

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
  AbstractTexture* ResolveEFBColorTexture(const MathUtil::Rectangle<int>& region);
  AbstractTexture* ResolveEFBDepthTexture(const MathUtil::Rectangle<int>& region,
                                          bool force_r32f = false);

  // Reinterpret pixel format of EFB color texture.
  // Assumes no render pass is currently in progress.
  // Swaps EFB framebuffers, so re-bind afterwards.
  bool ReinterpretPixelData(EFBReinterpretType convtype);
  PixelFormat GetPrevPixelFormat() const { return m_prev_efb_format; }
  void StorePixelFormat(PixelFormat new_format) { m_prev_efb_format = new_format; }

  // Clears the EFB using shaders.
  void ClearEFB(const MathUtil::Rectangle<int>& rc, bool clear_color, bool clear_alpha,
                bool clear_z, u32 color, u32 z, PixelFormat pixel_format);

  AbstractPipeline* GetClearPipeline(bool clear_color, bool clear_alpha, bool clear_z) const;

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
    AbstractTexture* texture;
    AbstractFramebuffer* framebuffer;
    AbstractStagingTexture* readback_texture;
    AbstractPipeline* copy_pipeline;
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
  MathUtil::Rectangle<int> GetEFBCacheTileRect(u32 tile_index) const;
  void PopulateEFBCache(bool depth, u32 tile_index, bool async = false);

  void CreatePokeVertices(EFBPokeVertex** list, size_t* count, u32 x, u32 y, float z,
                          u32 color);

  void DrawPokeVertices(const EFBPokeVertex* vertices, u32 vertex_count,
                        const AbstractPipeline* pipeline);

  void CalculateTargetSize(int efb_scale, u32* width, u32* height);

  void DoLoadState(struct pointer_wrap* p);
  void DoSaveState(struct pointer_wrap* p);

  float m_efb_scale = 1.0f;
  PixelFormat m_prev_efb_format;

  AbstractTexture* m_efb_color_texture = nullptr;
  AbstractTexture* m_efb_convert_color_texture = nullptr;
  AbstractTexture* m_efb_depth_texture = nullptr;
  AbstractTexture* m_efb_mv_texture = nullptr;
  AbstractTexture* m_efb_resolve_color_texture = nullptr;
  AbstractTexture* m_efb_depth_resolve_texture = nullptr;

  AbstractFramebuffer* m_efb_framebuffer = nullptr;
  AbstractFramebuffer* m_efb_convert_framebuffer = nullptr;

  // The ring of lent depth and motion vectors; slot 0 is the EFB's first. framebuffers[0] draws
  // to the colour texture the EFB was made with, [1] to the one it swaps with to convert.
  struct LendSlot
  {
    AbstractTexture* depth;
    AbstractTexture* motion_vectors;
    AbstractFramebuffer* framebuffers[2];
    u32 generation;
  };
  LendSlot m_lend[LEND_SLOTS] = {};
  u32 m_lend_slots = 0;
  u32 m_lend_current = 0;
  // the EFB's colour is the one it swapped to (framebuffers[1])
  bool m_efb_color_swapped = false;
  AbstractFramebuffer* m_efb_color_resolve_framebuffer = nullptr;
  AbstractFramebuffer* m_efb_depth_resolve_framebuffer = nullptr;
  AbstractPipeline* m_efb_color_resolve_pipeline = nullptr;
  AbstractPipeline* m_efb_depth_resolve_pipeline = nullptr;

  // Pipeline for restoring the contents of the EFB from a save state
  AbstractPipeline* m_efb_restore_pipeline = nullptr;

  // Format conversion shaders
  AbstractPipeline* m_format_conversion_pipelines[6] = {};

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
  AbstractPipeline* m_clear_pipelines[2][2][2] = {};

  // EFB poke drawing setup
  NativeVertexFormat* m_poke_vertex_format = nullptr;
  AbstractPipeline* m_color_poke_pipeline = nullptr;
  AbstractPipeline* m_depth_poke_pipeline = nullptr;
  // the pokes batched to draw, room for MAX_POKE_VERTICES once the game pokes
  EFBPokeVertex* m_color_poke_vertices = nullptr;
  EFBPokeVertex* m_depth_poke_vertices = nullptr;
  size_t m_num_color_poke_vertices = 0;
  size_t m_num_depth_poke_vertices = 0;

  Common::EventHook m_end_of_frame_event;
};

extern FramebufferManager* g_framebuffer_manager;
