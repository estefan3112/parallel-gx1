// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <cstring>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "Common/DiskCache.h"
#include "Common/RFile.h"

#include "VideoCommon/AsyncShaderCompiler.h"
#include "VideoCommon/GXPipelineTypes.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/TextureConversionShader.h"
#include "VideoCommon/TextureConverterShaderGen.h"
#include "VideoCommon/UidTable.h"
#include "VideoCommon/VideoEvents.h"

struct gfx_vertex_format;
#include "VideoCommon/VideoConfigC.h"

namespace VideoCommon
{
/* The state draws with a GX pipeline are in, where the backend sets some of it per draw
 * (BackendInfo::uDrawState*Bits). */
struct GXDrawState
{
  RasterizationState rasterization;
  DepthState depth;
  BlendingState blending;
};

class ShaderCache final
{
public:
  /* Whether pipelines can build on threads of their own: without, asking
   * for one in the background builds it on the spot all the same. */
  bool CanCompileInBackground() const;

  ShaderCache();
  ~ShaderCache();

  // Perform at startup, create descriptor layouts, compiles all static shaders.
  bool Initialize();
  void Shutdown();

  // Compiles/loads cached shaders.
  void InitializeShaderCache();

  // Changes the shader host config. Shaders should be reloaded afterwards.
  void SetHostConfig(const ShaderHostConfig& host_config) { m_host_config.bits = host_config.bits; }

  // Reloads/recreates all shaders and pipelines.
  void Reload();
  // Until the compiler workers have finished what they have in hand
  void WaitForAsyncCompiler();

  // Retrieves all pending shaders/pipelines from the async compiler.
  void RetrieveAsyncShaders();

  // Accesses ShaderGen shader caches
  const struct gfx_pipeline* GetPipelineForUid(const struct gx_pipeline_uid& uid,
                                               GXDrawState* draw_state = nullptr);
  /* draw_state, if not null, gets the state its draws are in, for gfx_set_draw_state */
  const struct gfx_pipeline* GetUberPipelineForUid(const struct gx_uber_pipeline_uid& uid,
                                                   GXDrawState* draw_state = nullptr);

  // Accesses ShaderGen shader caches asynchronously: false, the pipeline is now background
  // compiling; true, *pipeline is it, nullptr when it failed.
  bool GetPipelineForUidAsync(const struct gx_pipeline_uid& uid, GXDrawState* draw_state,
                              const struct gfx_pipeline** pipeline);

  // Shared shaders
  const struct gfx_shader* GetScreenQuadVertexShader() const { return m_screen_quad_vertex_shader; }
  const struct gfx_shader* GetTextureCopyVertexShader() const
  {
    return m_texture_copy_vertex_shader;
  }
  const struct gfx_shader* GetEFBCopyVertexShader() const { return m_efb_copy_vertex_shader; }
  const struct gfx_shader* GetTexcoordGeometryShader() const { return m_texcoord_geometry_shader; }
  const struct gfx_shader* GetTextureCopyPixelShader() const { return m_texture_copy_pixel_shader; }
  const struct gfx_shader* GetColorGeometryShader() const { return m_color_geometry_shader; }
  const struct gfx_shader* GetColorPixelShader() const { return m_color_pixel_shader; }

  // EFB copy to RAM/VRAM pipelines
  /* The pipeline for an EFB copy to VRAM drawn in format (efb_copy_drawn_format), its uniforms
   * saying the rest (efb_copy_flags): the one built for the format, or, until it is, queued to be,
   * the one for every format. */
  const struct gfx_pipeline* GetEFBCopyToVRAMPipeline(EFBCopyFormat format);
  /* null where its encoder failed to build */
  const struct gfx_pipeline* GetEFBCopyToRAMPipeline(EFBCopyFormat format);

  // RGBA8 framebuffer copy pipelines
  const struct gfx_pipeline* GetRGBA8CopyPipeline() const { return m_copy_rgba8_pipeline; }
  const struct gfx_pipeline* GetRGBA8StereoCopyPipeline() const
  {
    return m_rgba8_stereo_copy_pipeline;
  }

  // Palette texture conversion pipelines
  const struct gfx_pipeline* GetPaletteConversionPipeline(TLUTFormat format);

  // Texture reinterpret pipelines
  const struct gfx_pipeline* GetTextureReinterpretPipeline(TextureFormat from_format,
                                                           TextureFormat to_format);

  // Texture decoding compute shaders
  // palette_format nullptr for a format without a palette
  const struct gfx_shader* GetTextureDecodingShader(TextureFormat format,
                                                    const TLUTFormat* palette_format);

private:
  static constexpr size_t NUM_PALETTE_CONVERSION_SHADERS = 3;

  void LoadCaches();
  void ClearCaches();
  void LoadPipelineUIDCache();
  void ClosePipelineUIDCache();
  void CompileMissingPipelines();
  void QueueUberShaderPipelines();
  /* format null: the pipeline for every format */
  struct gfx_pipeline* CompileEFBCopyToVRAMPipeline(const EFBCopyFormat* format) const;
  struct gfx_pipeline* CompileEFBCopyToRAMPipeline(EFBCopyFormat format) const;
  bool QueueEFBCopyToRAMPipelines();
  bool CompileSharedPipelines();
  void CompileTextureConversionPipelines();
  const struct gfx_pipeline* BuildTextureReinterpretPipeline(TextureFormat from_format,
                                                             TextureFormat to_format);
  const struct gfx_shader* BuildTextureDecodingShader(TextureFormat format,
                                                      const TLUTFormat* palette_format);

  // GX shader compiler methods
  struct gfx_shader* CompileVertexShader(const struct vertex_shader_uid_data& uid) const;
  struct gfx_shader* CompileVertexUberShader(const struct vertex_ubershader_uid_data& uid) const;
  struct gfx_shader* CompilePixelShader(const struct pixel_shader_uid_data& uid) const;
  struct gfx_shader* CompilePixelUberShader(const struct pixel_ubershader_uid_data& uid) const;
  const struct gfx_shader* InsertVertexShader(const struct vertex_shader_uid_data& uid,
                                              struct gfx_shader* shader);
  const struct gfx_shader* InsertVertexUberShader(const struct vertex_ubershader_uid_data& uid,
                                                  struct gfx_shader* shader);
  const struct gfx_shader* InsertPixelShader(const struct pixel_shader_uid_data& uid,
                                             struct gfx_shader* shader);
  const struct gfx_shader* InsertPixelUberShader(const struct pixel_ubershader_uid_data& uid,
                                                 struct gfx_shader* shader);
  const struct gfx_shader* CreateGeometryShader(const struct geometry_shader_uid_data& uid);
  bool NeedsGeometryShader(const struct geometry_shader_uid_data& uid) const;

  // Should we use geometry shaders for EFB copies?
  bool UseGeometryShaderForEFBCopies() const;

  // GX pipeline compiler methods
  struct gfx_pipeline_config GetGXPipelineConfig(const struct gfx_vertex_format* vertex_format,
                                                 const struct gfx_shader* vertex_shader,
                                                 const struct gfx_shader* geometry_shader,
                                                 const struct gfx_shader* pixel_shader,
                                                 const RasterizationState& rasterization_state,
                                                 const DepthState& depth_state,
                                                 const BlendingState& blending_state, u32 usage);
  // false when a shader of it fails
  bool GetGXPipelineConfig(const struct gx_pipeline_uid& uid, struct gfx_pipeline_config* config);
  bool GetGXPipelineConfig(const struct gx_uber_pipeline_uid& uid,
                           struct gfx_pipeline_config* config);
  void WriteGXPipelineCacheData(const struct gx_pipeline_uid& config,
                                const struct gfx_pipeline* pipeline);
  const struct gfx_pipeline* InsertGXPipeline(const struct gx_pipeline_uid& config,
                                              struct gfx_pipeline* pipeline);
  const struct gfx_pipeline* InsertGXUberPipeline(const struct gx_uber_pipeline_uid& config,
                                                  struct gfx_pipeline* pipeline);
  void AddSerializedGXPipelineUID(const struct gx_pipeline_uid_serialized& uid);
  void AppendGXPipelineUID(const struct gx_pipeline_uid& config);
  void LoadUberPipelineUIDCache();
  void AppendGXUberPipelineUID(const struct gx_uber_pipeline_uid& config);
  /* queues the ubershader pipelines known and not built yet */
  void CompileMissingUberPipelines();

  // ASync Compiler Methods
  void QueueVertexShaderCompile(const struct vertex_shader_uid_data& uid, u32 priority);
  void QueueVertexUberShaderCompile(const struct vertex_ubershader_uid_data& uid, u32 priority);
  void QueuePixelShaderCompile(const struct pixel_shader_uid_data& uid, u32 priority);
  void QueuePixelUberShaderCompile(const struct pixel_ubershader_uid_data& uid, u32 priority);
  bool QueuePipelineCompile(const struct gx_pipeline_uid& uid, u32 priority);
  void QueueUberPipelineCompile(const struct gx_uber_pipeline_uid& uid, u32 priority);

  // The compiler's work items, kept here and reused (ShaderCache.cpp). Video thread only.
  struct WorkItem;
  struct WorkChunk;
  bool GrowWork();
  WorkItem* AllocWork(u8 kind, u32 priority);
  void ReleaseWork(WorkItem* item);
  void QueueWork(WorkItem* item);
  static void WorkCompile(AsyncShaderWork* work);
  static void WorkRetrieve(AsyncShaderWork* work);
  static void WorkDiscard(AsyncShaderWork* work);
  WorkItem* m_free_work = nullptr;
  WorkChunk* m_work_chunks = nullptr;

  // Populating various caches.
  template <u32 stage, typename K, typename T>
  void LoadShaderCache(T& cache, api_type_t api_type, const char* type, bool include_gameid);
  template <typename T>
  void ClearShaderCache(T& cache);
  template <typename KeyType, typename DiskKeyType, typename T>
  void LoadPipelineCache(T& cache, disk_cache_t* disk_cache, api_type_t api_type, const char* type,
                         bool include_gameid);
  void ClearPipelineCache(uid_table* cache, disk_cache_t* disk_cache);

  // Priorities for compiling. The lower the value, the sooner the pipeline is compiled.
  // The shader cache is compiled last, as it is the least likely to be required. On demand
  // shaders are always compiled before pending ubershaders, as we want to use the ubershader
  // for as few frames as possible, otherwise we risk framerate drops.
  enum : u32
  {
    COMPILE_PRIORITY_ONDEMAND_PIPELINE = 100,
    COMPILE_PRIORITY_UBERSHADER_PIPELINE = 200,
    COMPILE_PRIORITY_SHADERCACHE_PIPELINE = 300
  };

  // Configuration bits.
  api_type_t m_api_type;
  ShaderHostConfig m_host_config = {};
  AsyncShaderCompiler m_async_shader_compiler;

  // Shared shaders
  struct gfx_shader* m_screen_quad_vertex_shader = nullptr;
  struct gfx_shader* m_texture_copy_vertex_shader = nullptr;
  struct gfx_shader* m_efb_copy_vertex_shader = nullptr;
  struct gfx_shader* m_texcoord_geometry_shader = nullptr;
  struct gfx_shader* m_color_geometry_shader = nullptr;
  struct gfx_shader* m_texture_copy_pixel_shader = nullptr;
  struct gfx_shader* m_color_pixel_shader = nullptr;

  // GX Shader Caches: each uid's struct gfx_shader, owned here, and whether it is compiling
  template <typename Uid>
  struct ShaderModuleCache
  {
    ShaderModuleCache()
    {
      uid_table_init(&shader_map, sizeof(Uid));
      disk_cache_init(&disk_cache, sizeof(Uid));
    }
    ~ShaderModuleCache()
    {
      disk_cache_free(&disk_cache);
      uid_table_free(&shader_map);
    }
    ShaderModuleCache(const ShaderModuleCache&) = delete;
    ShaderModuleCache& operator=(const ShaderModuleCache&) = delete;
    uid_table shader_map;
    disk_cache_t disk_cache;  // by Uid
  };
  ShaderModuleCache<struct vertex_shader_uid_data> m_vs_cache;
  ShaderModuleCache<struct geometry_shader_uid_data> m_gs_cache;
  ShaderModuleCache<struct pixel_shader_uid_data> m_ps_cache;
  ShaderModuleCache<struct vertex_ubershader_uid_data> m_uber_vs_cache;
  ShaderModuleCache<struct pixel_ubershader_uid_data> m_uber_ps_cache;

  // GX Pipeline Caches: each uid's struct gfx_pipeline, owned here, and whether it is compiling
  uid_table m_gx_pipeline_cache;
  uid_table m_gx_uber_pipeline_cache;
  RFILE* m_gx_pipeline_uid_cache_file = nullptr;
  uid_array m_pending_gx_pipeline_uids; /* struct gx_pipeline_uid_serialized */
  /* The ubershader pipelines a game drew with, as for the specialized
   * ones: compiled while the game boots next time, so a hybrid draw
   * finds its ubershader ready instead of building it on the spot. */
  RFILE* m_gx_uber_pipeline_uid_cache_file = nullptr;
  uid_array m_pending_gx_uber_pipeline_uids; /* struct gx_uber_pipeline_uid_serialized */
  /* those already in the file or written to it this session */
  uid_table m_recorded_uber_pipeline_uids;
  // Pipelines whose cache data is written once their compile, on the driver's threads, is done.
  uid_array m_unwritten_gx_pipelines;         /* struct gx_pipeline_uid */
  disk_cache_t m_gx_pipeline_disk_cache;      /* by struct gx_pipeline_uid_serialized */
  disk_cache_t m_gx_uber_pipeline_disk_cache; /* by struct gx_uber_pipeline_uid_serialized */

  // EFB copy to VRAM/RAM pipelines
  struct gfx_pipeline* m_efb_copy_to_vram_pipeline = nullptr; /* every format */
  /* by EFBCopyFormat: built, and whether one is queued or built */
  struct gfx_pipeline* m_efb_copy_format_pipelines[16] = {};
  bool m_efb_copy_format_asked[16] = {};
  struct gfx_pipeline* m_efb_copy_to_ram_pipelines[16] = {}; /* by EFBCopyFormat */

  // Copy pipeline for RGBA8 textures
  struct gfx_pipeline* m_copy_rgba8_pipeline = nullptr;
  struct gfx_pipeline* m_rgba8_stereo_copy_pipeline = nullptr;

  // Palette conversion pipelines
  struct gfx_pipeline* m_palette_conversion_pipelines[NUM_PALETTE_CONVERSION_SHADERS] = {};

  // Texture reinterpreting pipeline
  uid_table m_texture_reinterpret_pipelines; /* by u32 from, to format */

  // Texture decoding shaders
  uid_table m_texture_decoding_shaders; /* by u32 format, palette format */

  event_hook_t m_frame_end_handler = {};
};

}  // namespace VideoCommon

extern VideoCommon::ShaderCache* g_shader_cache;
