// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/ShaderCache.h"

#include <cinttypes>
#include <cstring>
#include <stdlib.h>
#include <string.h>
#include <type_traits>
#include <utility>


#include "Common/Assert.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Core/ConfigManager.h"

#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/PipelineUtils.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"


VideoCommon::ShaderCache* g_shader_cache = nullptr;

namespace VideoCommon
{
/* The compiler's work items. Each holds the uid of what it compiles, in
 * storage as large as the largest uid, and what it compiled; they are
 * taken from chunks kept for the cache's life, so a shader compiled
 * while the game runs allocates no item. */
enum : u8
{
  WORK_VERTEX_SHADER,
  WORK_VERTEX_UBER_SHADER,
  WORK_PIXEL_SHADER,
  WORK_PIXEL_UBER_SHADER,
  WORK_PIPELINE,
  WORK_UBER_PIPELINE,
  WORK_EFB_COPY_TO_VRAM_PIPELINE, /* uid: the EFBCopyFormat */
  WORK_EFB_COPY_TO_RAM_PIPELINE   /* uid: the EFBCopyFormat */
};

static constexpr size_t WorkUidSize()
{
  size_t size = sizeof(VertexShaderUid);
  size = sizeof(UberShader::VertexShaderUid) > size ? sizeof(UberShader::VertexShaderUid) : size;
  size = sizeof(PixelShaderUid) > size ? sizeof(PixelShaderUid) : size;
  size = sizeof(UberShader::PixelShaderUid) > size ? sizeof(UberShader::PixelShaderUid) : size;
  size = sizeof(GXPipelineUid) > size ? sizeof(GXPipelineUid) : size;
  size = sizeof(GXUberPipelineUid) > size ? sizeof(GXUberPipelineUid) : size;
  return size;
}

struct ShaderCache::WorkItem
{
  AsyncShaderWork base;  // first
  ShaderCache* cache;
  void* result;  // AbstractShader* or AbstractPipeline*, owned until retrieved
  u8 kind;
  bool stages_ready;
  bool has_config;
  AbstractPipelineConfig config;
  alignas(8) unsigned char uid[WorkUidSize()];

  template <typename T>
  T& Uid()
  {
    return *reinterpret_cast<T*>(uid);
  }
};

static_assert(std::is_trivially_destructible_v<VertexShaderUid> &&
                  std::is_trivially_destructible_v<UberShader::VertexShaderUid> &&
                  std::is_trivially_destructible_v<PixelShaderUid> &&
                  std::is_trivially_destructible_v<UberShader::PixelShaderUid> &&
                  std::is_trivially_destructible_v<GXPipelineUid> &&
                  std::is_trivially_destructible_v<GXUberPipelineUid> &&
                  std::is_trivially_destructible_v<AbstractPipelineConfig>,
              "work items are copied in byte for byte and never destroyed");

struct ShaderCache::WorkChunk
{
  WorkChunk* next;
  WorkItem items[64];
};

/* The work items made when the cache is: what a draw's compiles take in play, which never grows
 * the pool (AllocWork). */
enum
{
  WORK_CHUNKS_AT_BOOT = 4
};

ShaderCache::ShaderCache() : m_api_type{API_TYPE_NOTHING}
{
  disk_cache_init(&m_gx_pipeline_disk_cache, sizeof(SerializedGXPipelineUid));
  disk_cache_init(&m_gx_uber_pipeline_disk_cache, sizeof(SerializedGXUberPipelineUid));
  uid_table_init(&m_gx_pipeline_cache, sizeof(GXPipelineUid));
  uid_table_init(&m_gx_uber_pipeline_cache, sizeof(GXUberPipelineUid));
  uid_table_init(&m_recorded_uber_pipeline_uids, sizeof(GXUberPipelineUid));
  uid_table_init(&m_texture_reinterpret_pipelines, sizeof(u32) * 2);
  uid_table_init(&m_texture_decoding_shaders, sizeof(u32) * 2);
  /* Room from the start for the pipelines and shaders the heaviest games reach: growing
   * moves every entry, megabytes for pipelines, in the frame that adds one */
  uid_table_reserve(&m_gx_pipeline_cache, 1024);
  uid_table_reserve(&m_vs_cache.shader_map, 512);
  uid_table_reserve(&m_ps_cache.shader_map, 512);
  uid_array_init(&m_pending_gx_pipeline_uids, sizeof(SerializedGXPipelineUid));
  uid_array_init(&m_pending_gx_uber_pipeline_uids, sizeof(SerializedGXUberPipelineUid));
  uid_array_init(&m_unwritten_gx_pipelines, sizeof(GXPipelineUid));
}

static AbstractShader* ShaderOf(const uid_table_value* value)
{
  return static_cast<AbstractShader*>(value->object);
}

static AbstractPipeline* PipelineOf(const uid_table_value* value)
{
  return static_cast<AbstractPipeline*>(value->object);
}

/* Deletes every pipeline a table holds, keeping their uids as not compiling. */
static void DropPipelines(uid_table* cache)
{
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  while ((value = uid_table_next(cache, &cursor, &key)))
  {
    AbstractPipelineDelete(PipelineOf(value));
    value->object = nullptr;
    value->pending = 0;
  }
}

/* Deletes every shader a table holds, and forgets their uids. */
static void DropShaders(uid_table* cache)
{
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  while ((value = uid_table_next(cache, &cursor, &key)))
    AbstractShaderDelete(ShaderOf(value));
  uid_table_clear(cache);
}

/* A pipeline built with a shader of its own, which goes once it is built. */
static AbstractPipeline* PipelineOnce(const AbstractPipelineConfig& config, AbstractShader* shader)
{
  AbstractPipeline* const pipeline = g_gfx->CreatePipeline(config);
  AbstractShaderDelete(shader);
  return pipeline;
}

/* Keeps a pipeline, or that it failed, under key; the table holds it from then on. */
static const AbstractPipeline* KeepPipeline(uid_table* cache, const void* key,
                                            AbstractPipeline* pipeline)
{
  uid_table_value* value = uid_table_get(cache, key);
  if (!value)
  {
    AbstractPipelineDelete(pipeline);
    return nullptr;
  }
  value->object = pipeline;
  return PipelineOf(value);
}

ShaderCache::~ShaderCache()
{
  event_hook_remove(&m_frame_end_handler);
  // The compiler hands back what it still holds before the items go.
  m_async_shader_compiler.StopWorkerThreads();
  m_async_shader_compiler.ClearAllWork();
  ClearCaches();
  disk_cache_free(&m_gx_pipeline_disk_cache);
  disk_cache_free(&m_gx_uber_pipeline_disk_cache);
  uid_table_free(&m_gx_pipeline_cache);
  uid_table_free(&m_gx_uber_pipeline_cache);
  uid_table_free(&m_recorded_uber_pipeline_uids);
  uid_table_free(&m_texture_reinterpret_pipelines);
  uid_table_free(&m_texture_decoding_shaders);
  uid_array_free(&m_pending_gx_pipeline_uids);
  uid_array_free(&m_pending_gx_uber_pipeline_uids);
  uid_array_free(&m_unwritten_gx_pipelines);
  rfile_close(m_gx_pipeline_uid_cache_file);
  rfile_close(m_gx_uber_pipeline_uid_cache_file);
  while (m_work_chunks)
  {
    WorkChunk* next = m_work_chunks->next;
    free(m_work_chunks);
    m_work_chunks = next;
  }
}

bool ShaderCache::Initialize()
{
  m_api_type = g_backend_info.api_type;
  m_host_config.bits = ShaderHostConfig::GetCurrent().bits;

  if (!CompileSharedPipelines())
    return false;

  {
    int i;
    for (i = 0; i < WORK_CHUNKS_AT_BOOT; i++)
    {
      if (!GrowWork())
        return false;
    }
  }

  /* where the driver compiles on threads of its own, programs are started a few a frame
   * and drawn with once linked */
  m_async_shader_compiler.SetDeferred(g_gfx->CompilesShadersOnItsOwnThreads());
  event_hook_register(
      &m_frame_end_handler, &GetVideoEvents().after_frame_event,
      [](void* user, void*) { static_cast<ShaderCache*>(user)->RetrieveAsyncShaders(); }, this);
  return true;
}

void ShaderCache::InitializeShaderCache()
{
  m_async_shader_compiler.ResizeWorkerThreads(
      video_config_shader_precompiler_threads(&g_ActiveConfig));

  // Load shader and UID caches.
  if (g_ActiveConfig.bShaderCache && m_api_type != API_TYPE_NOTHING)
  {
    LoadCaches();
    LoadPipelineUIDCache();
    if (video_config_using_uber_shaders(&g_ActiveConfig))
      LoadUberPipelineUIDCache();
  }

  /* With ubershaders, every draw without its specialized pipeline yet is
   * drawn with an ubershader one, which a draw would otherwise build on
   * the spot: every one there can be is built before the game starts, the
   * ones this game drew with before first. Most share what the driver
   * compiles, which is set per draw. The specialized ones known go on
   * building in the background while it runs. Without threads to build
   * on, the asynchronous modes draw as Synchronous does
   * (VertexManagerBase::UpdatePipelineObject), and nothing more is built
   * before the game starts than that would. Where the driver compiles on
   * threads of its own instead, a few a frame (AsyncShaderCompiler
   * deferred), every ubershader pipeline there can be is not built: each
   * still costs the frontend's thread the start of its compile. */
  const bool ram_copy_encoders = QueueEFBCopyToRAMPipelines();
  if (video_config_using_uber_shaders(&g_ActiveConfig) && CanCompileInBackground())
  {
    CompileMissingUberPipelines();
    if (m_async_shader_compiler.HasWorkerThreads())
    {
      QueueUberShaderPipelines();
      CompileMissingUberPipelines();
    }
    WaitForAsyncCompiler();
  }
  else if (ram_copy_encoders)
    WaitForAsyncCompiler();

  // Compile all known UIDs.
  CompileMissingPipelines();
  if (g_ActiveConfig.bWaitForShadersBeforeStarting)
    WaitForAsyncCompiler();

  // Switch to the runtime shader compiler thread configuration.
  m_async_shader_compiler.ResizeWorkerThreads(
      video_config_shader_compiler_threads(&g_ActiveConfig));
}

bool ShaderCache::CanCompileInBackground() const
{
  return (m_async_shader_compiler.HasWorkerThreads() || m_async_shader_compiler.IsDeferred());
}

void ShaderCache::Reload()
{
  WaitForAsyncCompiler();
  ClosePipelineUIDCache();
  ClearCaches();

  if (!CompileSharedPipelines())
    PanicAlert("Failed to compile shared pipelines after reload.");

  if (g_ActiveConfig.bShaderCache)
    LoadCaches();

  // Switch to the precompiling shader configuration while we rebuild.
  m_async_shader_compiler.ResizeWorkerThreads(
      video_config_shader_precompiler_threads(&g_ActiveConfig));

  // We don't need to explicitly recompile the individual ubershaders here, as the pipelines
  // UIDs are still be in the map. Therefore, when these are rebuilt, the shaders will also
  // be recompiled.
  /* copies' to RAM encoders, and the ubershader pipelines, ready again before a draw needs one */
  if (QueueEFBCopyToRAMPipelines() && !video_config_using_uber_shaders(&g_ActiveConfig))
    WaitForAsyncCompiler();
  CompileMissingPipelines();
  if (g_ActiveConfig.bWaitForShadersBeforeStarting ||
      video_config_using_uber_shaders(&g_ActiveConfig))
    WaitForAsyncCompiler();
  m_async_shader_compiler.ResizeWorkerThreads(
      video_config_shader_compiler_threads(&g_ActiveConfig));
}

void ShaderCache::RetrieveAsyncShaders()
{
  m_async_shader_compiler.RetrieveWorkItems();

  /* the cache data of those the driver has finished */
  size_t i = 0;
  while (i < m_unwritten_gx_pipelines.count)
  {
    const GXPipelineUid* const uid =
        static_cast<const GXPipelineUid*>(uid_array_at(&m_unwritten_gx_pipelines, i));
    const uid_table_value* const it = uid_table_find(&m_gx_pipeline_cache, uid);
    if (it && it->object && PipelineOf(it)->IsBuilding())
    {
      i++;
      continue;
    }
    if (it && it->object && PipelineOf(it)->IsReady())
      WriteGXPipelineCacheData(*uid, PipelineOf(it));
    uid_array_swap_remove(&m_unwritten_gx_pipelines, i);
  }
}

void ShaderCache::Shutdown()
{
  // This may leave shaders uncommitted to the cache, but it's better than blocking shutdown
  // until everything has finished compiling.
  m_async_shader_compiler.StopWorkerThreads();
  m_async_shader_compiler.ClearAllWork();

  ClosePipelineUIDCache();
}

static void UberPipelineKey(api_type_t api_type, const ShaderHostConfig& host_config,
                            const GXUberPipelineUid& uid, GXUberPipelineUid* key,
                            GXDrawState* draw_state);
static void GXPipelineKey(api_type_t api_type, const ShaderHostConfig& host_config,
                          const GXPipelineUid& uid, GXPipelineUid* key, GXDrawState* draw_state);
static void GXPipelineBuildUid(const GXPipelineUid& key, GXPipelineUid* uid);

const AbstractPipeline* ShaderCache::GetPipelineForUid(const GXPipelineUid& uid,
                                                       GXDrawState* draw_state)
{
  GXPipelineUid key;
  GXPipelineKey(m_api_type, m_host_config, uid, &key, draw_state);
  const uid_table_value* const it = uid_table_find(&m_gx_pipeline_cache, &key);
  if (it && !it->pending)
    return PipelineOf(it);

  STUTTER_DRAW_MARK(t);
  const bool exists_in_cache = it != nullptr;
  AbstractPipeline* pipeline = nullptr;
  AbstractPipelineConfig pipeline_config;
  if (GetGXPipelineConfig(key, &pipeline_config))
    pipeline = g_gfx->CreatePipeline(pipeline_config);
  if (g_ActiveConfig.bShaderCache && !exists_in_cache)
    AppendGXPipelineUID(uid);
  const AbstractPipeline* const kept = InsertGXPipeline(key, pipeline);
  STUTTER_DRAW_SINCE(STUTTER_DRAW_GX_PIPELINE, t);
  return kept;
}

bool ShaderCache::GetPipelineForUidAsync(const GXPipelineUid& uid, GXDrawState* draw_state,
                                         const AbstractPipeline** pipeline)
{
  GXPipelineUid key;
  GXPipelineKey(m_api_type, m_host_config, uid, &key, draw_state);
  const uid_table_value* const it = uid_table_find(&m_gx_pipeline_cache, &key);
  if (it)
  {
    // compiling in the background, or not
    if (it->pending)
      return false;
    *pipeline = PipelineOf(it);
    return true;
  }

  /* recorded once, when it is queued: one refused is asked for again on a later draw */
  if (QueuePipelineCompile(key, COMPILE_PRIORITY_ONDEMAND_PIPELINE))
    AppendGXPipelineUID(uid);
  return false;
}

const AbstractPipeline* ShaderCache::GetUberPipelineForUid(const GXUberPipelineUid& uid,
                                                           GXDrawState* draw_state)
{
  GXUberPipelineUid key;
  /* every one a draw uses is recorded, to be built before the game
   * starts next time */
  if (m_gx_uber_pipeline_uid_cache_file && !uid_table_find(&m_recorded_uber_pipeline_uids, &uid))
    AppendGXUberPipelineUID(uid);
  UberPipelineKey(m_api_type, m_host_config, uid, &key, draw_state);
  const uid_table_value* const it = uid_table_find(&m_gx_uber_pipeline_cache, &key);
  if (it && !it->pending)
    return PipelineOf(it);

  STUTTER_DRAW_MARK(t);
  AbstractPipeline* pipeline = nullptr;
  AbstractPipelineConfig pipeline_config;
  if (GetGXPipelineConfig(key, &pipeline_config))
    pipeline = g_gfx->CreatePipeline(pipeline_config);
  const AbstractPipeline* const kept = InsertGXUberPipeline(key, pipeline);
  STUTTER_DRAW_SINCE(STUTTER_DRAW_UBER_PIPELINE, t);
  return kept;
}

void ShaderCache::WaitForAsyncCompiler()
{
  bool running = true;

  STUTTER_MARK(t);
  // Compiled while the frontend waits; nothing is drawn meanwhile.
  while (running &&
         (m_async_shader_compiler.HasPendingWork() || m_async_shader_compiler.HasCompletedWork()))
  {
    running = m_async_shader_compiler.WaitUntilCompletion();

    m_async_shader_compiler.RetrieveWorkItems();
  }
  STUTTER_SINCE(STUTTER_DRAW_WAIT, t);
}

template <typename SerializedUidType, typename UidType>
static void SerializePipelineUid(const UidType& uid, SerializedUidType& serialized_uid)
{
  // Convert to disk format. Ensure all padding bytes are zero.
  std::memset(reinterpret_cast<u8*>(&serialized_uid), 0, sizeof(serialized_uid));
  // an ubershader pipeline may have none: its shader reads the vertices itself
  if (uid.vertex_format)
    serialized_uid.vertex_decl = uid.vertex_format->GetVertexDeclaration();
  serialized_uid.vs_uid = uid.vs_uid;
  serialized_uid.gs_uid = uid.gs_uid;
  serialized_uid.ps_uid = uid.ps_uid;
  serialized_uid.rasterization_state_bits = uid.rasterization_state.hex;
  serialized_uid.depth_state_bits = uid.depth_state.hex;
  serialized_uid.blending_state_bits = uid.blending_state.hex;
}

template <typename UidType, typename SerializedUidType>
static void UnserializePipelineUid(const SerializedUidType& uid, UidType& real_uid)
{
  real_uid.vertex_format = uid.vertex_decl.stride ?
                               VertexLoaderManager::GetOrCreateMatchingFormat(uid.vertex_decl) :
                               nullptr;
  real_uid.vs_uid = uid.vs_uid;
  real_uid.gs_uid = uid.gs_uid;
  real_uid.ps_uid = uid.ps_uid;
  real_uid.rasterization_state.hex = uid.rasterization_state_bits;
  real_uid.depth_state.hex = uid.depth_state_bits;
  real_uid.blending_state.hex = uid.blending_state_bits;
}

template <ShaderStage stage, typename K, typename T>
void ShaderCache::LoadShaderCache(T& cache, api_type_t api_type, const char* type,
                                  bool include_gameid)
{
  class CacheReader
  {
  public:
    CacheReader(T& cache_) : cache(cache_) {}
    static void Read(void* user, const void* key_bytes, const u8* value, u32 value_size)
    {
      T& cache = static_cast<CacheReader*>(user)->cache;
      K key;
      memcpy(static_cast<void*>(&key), key_bytes, sizeof(key));
      AbstractShader* const shader = g_gfx->CreateShaderFromBinary(stage, value, value_size);
      if (shader)
      {
        uid_table_value* const entry = uid_table_get(&cache.shader_map, &key);
        if (!entry)
        {
          AbstractShaderDelete(shader);
          return;
        }
        AbstractShaderDelete(ShaderOf(entry));
        entry->object = shader;
        entry->pending = 0;

        switch (stage)
        {
        case ShaderStage::Vertex:
          break;
        case ShaderStage::Pixel:
          break;
        default:
          break;
        }
      }
    }

  private:
    T& cache;
  };

  std::string filename = GetDiskShaderCacheFileName(api_type, type, include_gameid, true);
  CacheReader reader(cache);
  const u32 count =
      disk_cache_open(&cache.disk_cache, filename.c_str(), CacheReader::Read, &reader);
  INFO_LOG(VIDEO, "Loaded %u cached shaders from %s", count, filename.c_str());
}

template <typename T>
void ShaderCache::ClearShaderCache(T& cache)
{
  disk_cache_close(&cache.disk_cache);
  DropShaders(&cache.shader_map);
}

template <typename KeyType, typename DiskKeyType, typename T>
void ShaderCache::LoadPipelineCache(T& cache, disk_cache_t* disk_cache, api_type_t api_type,
                                    const char* type, bool include_gameid)
{
  class CacheReader
  {
  public:
    CacheReader(ShaderCache* this_ptr_, T& cache_) : this_ptr(this_ptr_), cache(cache_) {}
    bool AnyFailed() const { return failed; }
    static void Read(void* user, const void* key, const u8* value, u32 value_size)
    {
      DiskKeyType disk_uid;
      memcpy(static_cast<void*>(&disk_uid), key, sizeof(disk_uid));
      static_cast<CacheReader*>(user)->Load(disk_uid, value, value_size);
    }
    void Load(const DiskKeyType& key, const u8* value, u32 value_size)
    {
      KeyType real_uid;
      UnserializePipelineUid(key, real_uid);

      // Skip those which are already compiled.
      if (failed || uid_table_find(&cache, &real_uid))
        return;

      AbstractPipelineConfig config;
      if (!this_ptr->GetGXPipelineConfig(real_uid, &config))
        return;

      AbstractPipeline* const pipeline = g_gfx->CreatePipeline(config, value, value_size);
      if (!pipeline)
      {
        // If any of the pipelines fail to create, consider the cache stale.
        failed = true;
        return;
      }

      uid_table_value* const entry = uid_table_get(&cache, &real_uid);
      if (!entry)
      {
        AbstractPipelineDelete(pipeline);
        return;
      }
      entry->object = pipeline;
      entry->pending = 0;
    }

  private:
    ShaderCache* this_ptr;
    T& cache;
    bool failed = false;
  };

  std::string filename = GetDiskShaderCacheFileName(api_type, type, include_gameid, true);
  CacheReader reader(this, cache);
  const u32 count = disk_cache_open(disk_cache, filename.c_str(), CacheReader::Read, &reader);
  INFO_LOG(VIDEO, "Loaded %u cached pipelines from %s", count, filename.c_str());

  // If any of the pipelines in the cache failed to create, it's likely because of a change of
  // driver version, or system configuration. In this case, when the UID cache picks up the pipeline
  // later on, we'll write a duplicate entry to the pipeline cache. There's also no point in keeping
  // the old cache data around, so discard and recreate the disk cache.
  if (reader.AnyFailed())
  {
    WARN_LOG(VIDEO, "Failed to load one or more pipelines from cache '%s'. Discarding.",
             filename.c_str());
    disk_cache_close(disk_cache);
    common_file_delete(filename.c_str());
    disk_cache_open(disk_cache, filename.c_str(), CacheReader::Read, &reader);
  }
}

void ShaderCache::ClearPipelineCache(uid_table* cache, disk_cache_t* disk_cache)
{
  disk_cache_close(disk_cache);

  // Set the pending flag to false, and destroy the pipeline.
  DropPipelines(cache);
}

void ShaderCache::LoadCaches()
{
  // Ubershader caches, if present.
  if (g_backend_info.bSupportsShaderBinaries)
  {
    LoadShaderCache<ShaderStage::Vertex, UberShader::VertexShaderUid>(m_uber_vs_cache, m_api_type,
                                                                      "uber-vs", false);
    LoadShaderCache<ShaderStage::Pixel, UberShader::PixelShaderUid>(m_uber_ps_cache, m_api_type,
                                                                    "uber-ps", false);

    // We also share geometry shaders, as there aren't many variants.
    if (m_host_config.backend_geometry_shaders)
      LoadShaderCache<ShaderStage::Geometry, GeometryShaderUid>(m_gs_cache, m_api_type, "gs",
                                                                false);

    // Specialized shaders, gameid-specific.
    LoadShaderCache<ShaderStage::Vertex, VertexShaderUid>(m_vs_cache, m_api_type, "specialized-vs",
                                                          true);
    LoadShaderCache<ShaderStage::Pixel, PixelShaderUid>(m_ps_cache, m_api_type, "specialized-ps",
                                                        true);
  }

  if (g_backend_info.bSupportsPipelineCacheData)
  {
    LoadPipelineCache<GXPipelineUid, SerializedGXPipelineUid>(
        m_gx_pipeline_cache, &m_gx_pipeline_disk_cache, m_api_type, "specialized-pipeline", true);
    LoadPipelineCache<GXUberPipelineUid, SerializedGXUberPipelineUid>(
        m_gx_uber_pipeline_cache, &m_gx_uber_pipeline_disk_cache, m_api_type, "uber-pipeline",
        false);
  }
}

void ShaderCache::ClearCaches()
{
  uid_array_clear(&m_unwritten_gx_pipelines);
  ClearPipelineCache(&m_gx_pipeline_cache, &m_gx_pipeline_disk_cache);
  ClearShaderCache(m_vs_cache);
  ClearShaderCache(m_gs_cache);
  ClearShaderCache(m_ps_cache);

  ClearPipelineCache(&m_gx_uber_pipeline_cache, &m_gx_uber_pipeline_disk_cache);
  ClearShaderCache(m_uber_vs_cache);
  ClearShaderCache(m_uber_ps_cache);

  AbstractShaderDelete(m_screen_quad_vertex_shader);
  m_screen_quad_vertex_shader = nullptr;
  AbstractShaderDelete(m_texture_copy_vertex_shader);
  m_texture_copy_vertex_shader = nullptr;
  AbstractShaderDelete(m_efb_copy_vertex_shader);
  m_efb_copy_vertex_shader = nullptr;
  AbstractShaderDelete(m_texcoord_geometry_shader);
  m_texcoord_geometry_shader = nullptr;
  AbstractShaderDelete(m_color_geometry_shader);
  m_color_geometry_shader = nullptr;
  AbstractShaderDelete(m_texture_copy_pixel_shader);
  m_texture_copy_pixel_shader = nullptr;
  AbstractShaderDelete(m_color_pixel_shader);
  m_color_pixel_shader = nullptr;

  AbstractPipelineDelete(m_efb_copy_to_vram_pipeline);
  m_efb_copy_to_vram_pipeline = nullptr;
  for (size_t i = 0; i < 16; i++)
  {
    AbstractPipelineDelete(m_efb_copy_format_pipelines[i]);
    m_efb_copy_format_pipelines[i] = nullptr;
    m_efb_copy_format_asked[i] = false;
  }
  for (size_t i = 0; i < 16; i++)
  {
    AbstractPipelineDelete(m_efb_copy_to_ram_pipelines[i]);
    m_efb_copy_to_ram_pipelines[i] = nullptr;
  }
  AbstractPipelineDelete(m_copy_rgba8_pipeline);
  m_copy_rgba8_pipeline = nullptr;
  AbstractPipelineDelete(m_rgba8_stereo_copy_pipeline);
  m_rgba8_stereo_copy_pipeline = nullptr;
  for (AbstractPipeline*& pipeline : m_palette_conversion_pipelines)
  {
    AbstractPipelineDelete(pipeline);
    pipeline = nullptr;
  }
  DropPipelines(&m_texture_reinterpret_pipelines);
  uid_table_clear(&m_texture_reinterpret_pipelines);
  DropShaders(&m_texture_decoding_shaders);
}

void ShaderCache::CompileMissingPipelines()
{
  // Queue all uids with a null pipeline for compilation.
  /* queuing one marks it compiling: no uid is added meanwhile */
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  while ((value = uid_table_next(&m_gx_pipeline_cache, &cursor, &key)))
  {
    if (!value->object)
      QueuePipelineCompile(*static_cast<const GXPipelineUid*>(key),
                           COMPILE_PRIORITY_SHADERCACHE_PIPELINE);
  }
  cursor = 0;
  while ((value = uid_table_next(&m_gx_uber_pipeline_cache, &cursor, &key)))
  {
    if (!value->object)
      QueueUberPipelineCompile(*static_cast<const GXUberPipelineUid*>(key),
                               COMPILE_PRIORITY_UBERSHADER_PIPELINE);
  }
}

AbstractShader* ShaderCache::CompileVertexShader(const VertexShaderUid& uid) const
{
  const VertexShaderBuildArgs args = {&m_host_config, uid.GetUidData(), m_api_type};
  return g_gfx->CreateShaderFromBuild(ShaderStage::Vertex, BuildVertexShader, &args,
                                      "Vertex shader");
}

AbstractShader*
ShaderCache::CompileVertexUberShader(const UberShader::VertexShaderUid& uid) const
{
  const UberShader::VertexShaderBuildArgs args = {&m_host_config, uid.GetUidData(), m_api_type};
  return g_gfx->CreateShaderFromBuild(ShaderStage::Vertex, UberShader::BuildVertexShader, &args,
                                      "Vertex ubershader");
}

AbstractShader* ShaderCache::CompilePixelShader(const PixelShaderUid& uid) const
{
  const PixelShaderBuildArgs args = {&m_host_config, uid.GetUidData(), m_api_type};
  return g_gfx->CreateShaderFromBuild(ShaderStage::Pixel, BuildPixelShader, &args,
                                      "Pixel shader");
}

AbstractShader*
ShaderCache::CompilePixelUberShader(const UberShader::PixelShaderUid& uid) const
{
  const UberShader::PixelShaderBuildArgs args = {&m_host_config, uid.GetUidData(), m_api_type};
  return g_gfx->CreateShaderFromBuild(ShaderStage::Pixel, UberShader::BuildPixelShader, &args,
                                      "Pixel ubershader");
}

const AbstractShader* ShaderCache::InsertVertexShader(const VertexShaderUid& uid,
                                                      AbstractShader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_vs_cache.shader_map, &uid);
  if (!entry)
  {
    AbstractShaderDelete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    AbstractShaderDelete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = shader->GetBinary(&binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_vs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const AbstractShader* ShaderCache::InsertVertexUberShader(const UberShader::VertexShaderUid& uid,
                                                          AbstractShader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_uber_vs_cache.shader_map, &uid);
  if (!entry)
  {
    AbstractShaderDelete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    AbstractShaderDelete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = shader->GetBinary(&binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_uber_vs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const AbstractShader* ShaderCache::InsertPixelShader(const PixelShaderUid& uid,
                                                     AbstractShader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_ps_cache.shader_map, &uid);
  if (!entry)
  {
    AbstractShaderDelete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    AbstractShaderDelete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = shader->GetBinary(&binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_ps_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const AbstractShader* ShaderCache::InsertPixelUberShader(const UberShader::PixelShaderUid& uid,
                                                         AbstractShader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_uber_ps_cache.shader_map, &uid);
  if (!entry)
  {
    AbstractShaderDelete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    AbstractShaderDelete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = shader->GetBinary(&binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_uber_ps_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const AbstractShader* ShaderCache::CreateGeometryShader(const GeometryShaderUid& uid)
{
  const GeometryShaderBuildArgs args = {&m_host_config, uid.GetUidData(), m_api_type};
  AbstractShader* shader = g_gfx->CreateShaderFromBuild(ShaderStage::Geometry, BuildGeometryShader,
                                                        &args, "Geometry shader");

  uid_table_value* const entry = uid_table_get(&m_gs_cache.shader_map, &uid);
  if (!entry)
  {
    AbstractShaderDelete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    AbstractShaderDelete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = shader->GetBinary(&binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_gs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

bool ShaderCache::NeedsGeometryShader(const GeometryShaderUid& uid) const
{
  return m_host_config.backend_geometry_shaders && !uid.GetUidData()->IsPassthrough();
}

bool ShaderCache::UseGeometryShaderForEFBCopies() const
{
  return m_host_config.backend_geometry_shaders && m_host_config.stereo;
}

AbstractPipelineConfig ShaderCache::GetGXPipelineConfig(
    const NativeVertexFormat* vertex_format, const AbstractShader* vertex_shader,
    const AbstractShader* geometry_shader, const AbstractShader* pixel_shader,
    const RasterizationState& rasterization_state, const DepthState& depth_state,
    const BlendingState& blending_state, AbstractPipelineUsage usage)
{
  AbstractPipelineConfig config = {};
  config.usage = usage;
  config.vertex_format = vertex_format;
  config.vertex_shader = vertex_shader;
  config.geometry_shader = geometry_shader;
  config.pixel_shader = pixel_shader;
  config.rasterization_state = rasterization_state;
  config.depth_state = depth_state;
  config.blending_state = blending_state;
  config.framebuffer_state = g_framebuffer_manager->GetEFBFramebufferState();
  return config;
}

bool ShaderCache::GetGXPipelineConfig(const GXPipelineUid& config_in, AbstractPipelineConfig* out)
{
  GXPipelineUid config;
  GXPipelineBuildUid(config_in, &config);
  const AbstractShader* vs;
  const uid_table_value* const vs_iter = uid_table_find(&m_vs_cache.shader_map, &config.vs_uid);
  if (vs_iter && !vs_iter->pending)
    vs = ShaderOf(vs_iter);
  else
    vs = InsertVertexShader(config.vs_uid, CompileVertexShader(config.vs_uid));

  PixelShaderUid ps_uid = config.ps_uid;
  ClearUnusedPixelShaderUidBits(m_api_type, m_host_config, &ps_uid);

  const AbstractShader* ps;
  const uid_table_value* const ps_iter = uid_table_find(&m_ps_cache.shader_map, &ps_uid);
  if (ps_iter && !ps_iter->pending)
    ps = ShaderOf(ps_iter);
  else
    ps = InsertPixelShader(ps_uid, CompilePixelShader(ps_uid));

  if (!vs || !ps)
    return false;

  const AbstractShader* gs = nullptr;
  if (NeedsGeometryShader(config.gs_uid))
  {
    const uid_table_value* const gs_iter = uid_table_find(&m_gs_cache.shader_map, &config.gs_uid);
    if (gs_iter && !gs_iter->pending)
      gs = ShaderOf(gs_iter);
    else
      gs = CreateGeometryShader(config.gs_uid);
    if (!gs)
      return false;
  }

  *out = GetGXPipelineConfig(config.vertex_format, vs, gs, ps, config.rasterization_state,
                             config.depth_state, config.blending_state, AbstractPipelineUsage::GX);
  return true;
}

/* Edits the uid in place, based on driver bugs and other special configurations. */
static void ApplyUberDriverBugs(GXUberPipelineUid* out)
{
  static bool s_warned_logic_op;
  if (g_backend_info.bSupportsDynamicVertexLoader)
    out->vertex_format = nullptr;

  // If framebuffer fetch is available, we can emulate logic ops in the fragment shader
  // and don't need the below blend approximation
  if (out->blending_state.logic_op_enable && !g_backend_info.bSupportsLogicOp &&
      !g_backend_info.bSupportsFramebufferFetch)
  {
    if (!s_warned_logic_op && !out->blending_state.LogicOpApproximationIsExact())
    {
      s_warned_logic_op = true;
      WARN_LOG(VIDEO,
               "Approximating logic op with blending, this will produce incorrect rendering.");
    }
    out->blending_state.ApproximateLogicOpWithBlending();
  }

  if (g_backend_info.bSupportsFramebufferFetch)
  {
    // Always blend in shader
    const u32 color_update = out->blending_state.color_update;
    const u32 alpha_update = out->blending_state.alpha_update;
    out->blending_state.hex = 0;
    out->blending_state.color_update = color_update;
    out->blending_state.alpha_update = alpha_update;
    out->ps_uid.GetUidData()->no_dual_src = true;
  }
  else if (!g_backend_info.bSupportsDualSourceBlend ||
           (driver_has_bug(DRIVER_BUG_BROKEN_DUAL_SOURCE_BLENDING) &&
            !out->blending_state.RequiresDualSrc()))
  {
    out->blending_state.use_dual_src = false;
    out->ps_uid.GetUidData()->no_dual_src = true;
  }

  if (video_config_vs_line_point_expand(&g_ActiveConfig))
  {
    // All primitives are expanded to triangles in the vertex shader
    PrimitiveType prim = g_backend_info.bSupportsPrimitiveRestart ? PRIMITIVE_TYPE_TRIANGLE_STRIP :
                                                                    PRIMITIVE_TYPE_TRIANGLES;
    out->rasterization_state.primitive = prim;
    out->gs_uid.GetUidData()->primitive_type = static_cast<u32>(prim);
  }
}

/* Whether the backend sets some of a GX pipeline's state per draw: its pipelines are then kept
 * under the uid as the driver bugs leave it, without that state. */
static bool DrawStateSet()
{
  return (g_backend_info.uDrawStateRasterizationBits | g_backend_info.uDrawStateDepthBits |
          g_backend_info.uDrawStateBlendingBits) != 0;
}

/* The key an ubershader pipeline for uid is kept under and built from, padding and all: the uid as
 * the driver bugs leave it, without the pixel shader bits the shader does not read, so those built
 * alike are one. Where the backend sets some of its state per draw, the key is without that state
 * too, and draw_state gets the state the draws are in. */
static void UberPipelineKey(api_type_t api_type, const ShaderHostConfig& host_config,
                            const GXUberPipelineUid& uid, GXUberPipelineUid* key,
                            GXDrawState* draw_state)
{
  // GXUberPipelineUid is not trivially copyable, as RasterizationState and BlendingState aren't:
  // copied byte for byte, padding and all, as the key compares.
  memcpy(static_cast<void*>(key), static_cast<const void*>(&uid), sizeof(*key));
  ApplyUberDriverBugs(key);
  UberShader::ClearUnusedPixelShaderUidBits(api_type, host_config, &key->ps_uid);
  /* Where ubershaders draw only until the specialized pipeline is built, one sized for every
   * texgen (8) draws them all: the pixel shader reads the draw's count from its uniforms. */
  if (g_ActiveConfig.iShaderCompilationMode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS)
  {
    key->vs_uid.GetUidData()->num_texgens = 8;
    key->ps_uid.GetUidData()->num_texgens = 8;
    key->gs_uid.GetUidData()->numTexGens = 8;
  }
  if (draw_state)
  {
    draw_state->rasterization = key->rasterization_state;
    draw_state->depth = key->depth_state;
    draw_state->blending = key->blending_state;
  }
  key->rasterization_state.hex &= ~g_backend_info.uDrawStateRasterizationBits;
  key->depth_state.hex &= ~g_backend_info.uDrawStateDepthBits;
  key->blending_state.hex &= ~g_backend_info.uDrawStateBlendingBits;
}

/* The key a specialized pipeline for uid is kept under, as UberPipelineKey: where the backend
 * sets some of its state per draw, the uid as the driver bugs leave it, without that state and
 * the pixel shader bits the shader does not read, and the state the draws are in. */
static void GXPipelineKey(api_type_t api_type, const ShaderHostConfig& host_config,
                          const GXPipelineUid& uid, GXPipelineUid* key, GXDrawState* draw_state)
{
  if (!DrawStateSet())
  {
    memcpy(static_cast<void*>(key), static_cast<const void*>(&uid), sizeof(*key));
    return;
  }
  *key = VideoCommon::ApplyDriverBugs(uid);
  ClearUnusedPixelShaderUidBits(api_type, host_config, &key->ps_uid);
  if (draw_state)
  {
    draw_state->rasterization = key->rasterization_state;
    draw_state->depth = key->depth_state;
    draw_state->blending = key->blending_state;
  }
  key->rasterization_state.hex &= ~g_backend_info.uDrawStateRasterizationBits;
  key->depth_state.hex &= ~g_backend_info.uDrawStateDepthBits;
  key->blending_state.hex &= ~g_backend_info.uDrawStateBlendingBits;
}

/* The uid a specialized pipeline kept under key is built from. */
static void GXPipelineBuildUid(const GXPipelineUid& key, GXPipelineUid* uid)
{
  if (DrawStateSet())
    memcpy(static_cast<void*>(uid), static_cast<const void*>(&key), sizeof(*uid));
  else
    *uid = VideoCommon::ApplyDriverBugs(key);
}

bool ShaderCache::GetGXPipelineConfig(const GXUberPipelineUid& config, AbstractPipelineConfig* out)
{
  const AbstractShader* vs;
  const uid_table_value* const vs_iter = uid_table_find(&m_uber_vs_cache.shader_map, &config.vs_uid);
  if (vs_iter && !vs_iter->pending)
    vs = ShaderOf(vs_iter);
  else
    vs = InsertVertexUberShader(config.vs_uid, CompileVertexUberShader(config.vs_uid));

  const AbstractShader* ps;
  const uid_table_value* const ps_iter =
      uid_table_find(&m_uber_ps_cache.shader_map, &config.ps_uid);
  if (ps_iter && !ps_iter->pending)
    ps = ShaderOf(ps_iter);
  else
    ps = InsertPixelUberShader(config.ps_uid, CompilePixelUberShader(config.ps_uid));

  if (!vs || !ps)
    return false;

  const AbstractShader* gs = nullptr;
  if (NeedsGeometryShader(config.gs_uid))
  {
    const uid_table_value* const gs_iter = uid_table_find(&m_gs_cache.shader_map, &config.gs_uid);
    if (gs_iter && !gs_iter->pending)
      gs = ShaderOf(gs_iter);
    else
      gs = CreateGeometryShader(config.gs_uid);
    if (!gs)
      return false;
  }

  *out =
      GetGXPipelineConfig(config.vertex_format, vs, gs, ps, config.rasterization_state,
                          config.depth_state, config.blending_state, AbstractPipelineUsage::GXUber);
  return true;
}

const AbstractPipeline* ShaderCache::InsertGXPipeline(const GXPipelineUid& config,
                                                      AbstractPipeline* pipeline)
{
  uid_table_value* const entry = uid_table_get(&m_gx_pipeline_cache, &config);
  if (!entry)
  {
    AbstractPipelineDelete(pipeline);
    return nullptr;
  }
  entry->pending = 0;
  if (pipeline && entry->object)
  {
    AbstractPipelineDelete(pipeline);
    pipeline = nullptr;
  }
  if (pipeline)
  {
    entry->object = pipeline;

    if (g_ActiveConfig.bShaderCache)
    {
      /* its data is there to read once the driver is done with it */
      if (PipelineOf(entry)->IsBuilding())
        uid_array_push(&m_unwritten_gx_pipelines, &config);
      else
        WriteGXPipelineCacheData(config, PipelineOf(entry));
    }
  }

  return PipelineOf(entry);
}

/* Room in a pipeline disk cache for a backend to write its cache data into. */
static u8* ReserveCacheData(void* ctx, size_t size)
{
  return disk_cache_append_begin(static_cast<disk_cache_t*>(ctx), size);
}

void ShaderCache::WriteGXPipelineCacheData(const GXPipelineUid& config,
                                           const AbstractPipeline* pipeline)
{
  const size_t size = pipeline->WriteCacheData(ReserveCacheData, &m_gx_pipeline_disk_cache);
  if (size)
  {
    SerializedGXPipelineUid disk_uid;
    SerializePipelineUid(config, disk_uid);
    disk_cache_append_end(&m_gx_pipeline_disk_cache, &disk_uid, static_cast<u32>(size));
  }
}

const AbstractPipeline*
ShaderCache::InsertGXUberPipeline(const GXUberPipelineUid& config,
                                  AbstractPipeline* pipeline)
{
  uid_table_value* const entry = uid_table_get(&m_gx_uber_pipeline_cache, &config);
  if (!entry)
  {
    AbstractPipelineDelete(pipeline);
    return nullptr;
  }
  entry->pending = 0;
  if (pipeline && entry->object)
  {
    AbstractPipelineDelete(pipeline);
    pipeline = nullptr;
  }
  if (pipeline)
  {
    entry->object = pipeline;

    if (g_ActiveConfig.bShaderCache)
    {
      const size_t size =
          PipelineOf(entry)->WriteCacheData(ReserveCacheData, &m_gx_uber_pipeline_disk_cache);
      if (size)
      {
        SerializedGXUberPipelineUid disk_uid;
        SerializePipelineUid(config, disk_uid);
        disk_cache_append_end(&m_gx_uber_pipeline_disk_cache, &disk_uid, static_cast<u32>(size));
      }
    }
  }

  return PipelineOf(entry);
}

void ShaderCache::LoadPipelineUIDCache()
{
  constexpr u32 CACHE_FILE_MAGIC = 0x44495550;  // PUID
  constexpr size_t CACHE_HEADER_SIZE = sizeof(u32) + sizeof(u32);
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  std::string filename = std::string(common_file_user_path(D_CACHE_IDX)) + game_id + ".uidcache";
  rfile_close(m_gx_pipeline_uid_cache_file);
  m_gx_pipeline_uid_cache_file = rfile_open(filename.c_str(), "rb+");
  if (m_gx_pipeline_uid_cache_file)
  {
    // If an existing case exists, validate the version before reading entries.
    u32 existing_magic;
    u32 existing_version;
    bool uid_file_valid = false;
    if (rfile_read(m_gx_pipeline_uid_cache_file, &existing_magic, sizeof(existing_magic)) &&
        rfile_read(m_gx_pipeline_uid_cache_file, &existing_version, sizeof(existing_version)) &&
        existing_magic == CACHE_FILE_MAGIC && existing_version == GX_PIPELINE_UID_VERSION)
    {
      // Ensure the expected size matches the actual size of the file. If it doesn't, it means
      // the cache file may be corrupted, and we should not proceed with loading potentially
      // garbage or invalid UIDs.
      const u64 file_size = rfile_size(m_gx_pipeline_uid_cache_file);
      const size_t uid_count =
          static_cast<size_t>(file_size - CACHE_HEADER_SIZE) / sizeof(SerializedGXPipelineUid);
      const size_t expected_size = uid_count * sizeof(SerializedGXPipelineUid) + CACHE_HEADER_SIZE;
      uid_file_valid = file_size == expected_size;
      if (uid_file_valid)
      {
        for (size_t i = 0; i < uid_count; i++)
        {
          SerializedGXPipelineUid serialized_uid;
          if (rfile_read(m_gx_pipeline_uid_cache_file, &serialized_uid, sizeof(serialized_uid)))
          {
            // This just adds the pipeline to the map, it is compiled later.
            AddSerializedGXPipelineUID(serialized_uid);
          }
          else
          {
            uid_file_valid = false;
            break;
          }
        }
      }

      // We open the file for reading and writing, so we must seek to the end before writing.
      if (uid_file_valid)
        uid_file_valid = rfile_seek(m_gx_pipeline_uid_cache_file, s64(expected_size),
                                    RETRO_VFS_SEEK_POSITION_START);
    }

    // If the file is invalid, close it. We re-open and truncate it below.
    if (!uid_file_valid)
    {
      rfile_close(m_gx_pipeline_uid_cache_file);
      m_gx_pipeline_uid_cache_file = nullptr;
    }
  }

  // If the file is not open, it means it was either corrupted or didn't exist.
  if (!m_gx_pipeline_uid_cache_file)
  {
    m_gx_pipeline_uid_cache_file = rfile_open(filename.c_str(), "wb");
    if (m_gx_pipeline_uid_cache_file)
    {
      // Write the version identifier.
      rfile_write(m_gx_pipeline_uid_cache_file, &CACHE_FILE_MAGIC, sizeof(GX_PIPELINE_UID_VERSION));
      rfile_write(m_gx_pipeline_uid_cache_file, &GX_PIPELINE_UID_VERSION,
                  sizeof(GX_PIPELINE_UID_VERSION));

      // Write any current UIDs out to the file.
      // This way, if we load a UID cache where the data was incomplete (e.g. Dolphin crashed),
      // we don't lose the existing UIDs which were previously at the beginning.
      /* keys without the state set per draw are no uids to write */
      size_t cursor = 0;
      const void* key;
      while (!DrawStateSet() && uid_table_next(&m_gx_pipeline_cache, &cursor, &key))
        AppendGXPipelineUID(*static_cast<const GXPipelineUid*>(key));
    }
  }

  INFO_LOG(VIDEO, "Read %" PRIu64 " pipeline UIDs from %s", (u64)m_gx_pipeline_cache.count,
           filename.c_str());
}

void ShaderCache::ClosePipelineUIDCache()
{
  // This is left as a method in case we need to append extra data to the file in the future.
  if (m_gx_pipeline_uid_cache_file && m_pending_gx_pipeline_uids.count &&
      !rfile_write(m_gx_pipeline_uid_cache_file, uid_array_at(&m_pending_gx_pipeline_uids, 0),
                   m_pending_gx_pipeline_uids.count * sizeof(SerializedGXPipelineUid)))
  {
    WARN_LOG(VIDEO, "Writing pipeline UIDs to cache failed.");
  }
  uid_array_clear(&m_pending_gx_pipeline_uids);
  if (m_gx_uber_pipeline_uid_cache_file && m_pending_gx_uber_pipeline_uids.count &&
      !rfile_write(m_gx_uber_pipeline_uid_cache_file,
                   uid_array_at(&m_pending_gx_uber_pipeline_uids, 0),
                   m_pending_gx_uber_pipeline_uids.count * sizeof(SerializedGXUberPipelineUid)))
  {
    WARN_LOG(VIDEO, "Writing ubershader pipeline UIDs to cache failed.");
  }
  uid_array_clear(&m_pending_gx_uber_pipeline_uids);
  uid_table_clear(&m_recorded_uber_pipeline_uids);
  rfile_close(m_gx_uber_pipeline_uid_cache_file);
  m_gx_uber_pipeline_uid_cache_file = nullptr;
  rfile_close(m_gx_pipeline_uid_cache_file);
  m_gx_pipeline_uid_cache_file = nullptr;
}

void ShaderCache::LoadUberPipelineUIDCache()
{
  const u32 magic = 0x44495555;  // UUID
  const u32 header_size = sizeof(u32) + sizeof(u32);
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string filename =
      std::string(common_file_user_path(D_CACHE_IDX)) + game_id + ".uberuidcache";
  rfile_close(m_gx_uber_pipeline_uid_cache_file);
  RFILE* file = rfile_open(filename.c_str(), "rb+");
  bool valid = false;

  if (file)
  {
    u32 existing_magic;
    u32 existing_version;
    if (rfile_read(file, &existing_magic, sizeof(existing_magic)) &&
        rfile_read(file, &existing_version, sizeof(existing_version)) && existing_magic == magic &&
        existing_version == GX_PIPELINE_UID_VERSION)
    {
      const u64 file_size = rfile_size(file);
      const u64 count = (file_size - header_size) / sizeof(SerializedGXUberPipelineUid);
      u64 i;

      valid = file_size == count * sizeof(SerializedGXUberPipelineUid) + header_size;
      for (i = 0; valid && i < count; i++)
      {
        SerializedGXUberPipelineUid serialized_uid;
        GXUberPipelineUid real_uid;
        if (!rfile_read(file, &serialized_uid, sizeof(serialized_uid)))
        {
          valid = false;
          break;
        }
        UnserializePipelineUid(serialized_uid, real_uid);
        /* known, not built: built with the ubershaders before the game
         * starts */
        {
          GXUberPipelineUid key;
          UberPipelineKey(m_api_type, m_host_config, real_uid, &key, nullptr);
          uid_table_get(&m_gx_uber_pipeline_cache, &key);
        }
        uid_table_get(&m_recorded_uber_pipeline_uids, &real_uid);
      }
      if (valid)
        valid = rfile_seek(file, s64(file_size), RETRO_VFS_SEEK_POSITION_START);
    }
    if (!valid)
    {
      rfile_close(file);
      file = nullptr;
    }
  }
  if (!file && (file = rfile_open(filename.c_str(), "wb")) != nullptr)
  {
    rfile_write(file, &magic, sizeof(magic));
    rfile_write(file, &GX_PIPELINE_UID_VERSION, sizeof(GX_PIPELINE_UID_VERSION));
  }
  m_gx_uber_pipeline_uid_cache_file = file;
  /* what a session adds is written when the cache closes: room enough
   * that adding is no allocation in the middle of a game */
  uid_array_reserve(&m_pending_gx_uber_pipeline_uids, 1024);
  uid_array_reserve(&m_pending_gx_pipeline_uids, 1024);
  uid_array_reserve(&m_unwritten_gx_pipelines, 256);
}

void ShaderCache::AppendGXUberPipelineUID(const GXUberPipelineUid& config)
{
  SerializedGXUberPipelineUid disk_uid;

  if (!m_gx_uber_pipeline_uid_cache_file)
    return;
  SerializePipelineUid(config, disk_uid);
  uid_array_push(&m_pending_gx_uber_pipeline_uids, &disk_uid);
  uid_table_get(&m_recorded_uber_pipeline_uids, &config);
}

void ShaderCache::CompileMissingUberPipelines()
{
  /* queuing one marks it compiling: no uid is added meanwhile */
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  while ((value = uid_table_next(&m_gx_uber_pipeline_cache, &cursor, &key)))
  {
    if (!value->object && !value->pending)
      QueueUberPipelineCompile(*static_cast<const GXUberPipelineUid*>(key),
                               COMPILE_PRIORITY_UBERSHADER_PIPELINE);
  }
}

void ShaderCache::AddSerializedGXPipelineUID(const SerializedGXPipelineUid& uid)
{
  GXPipelineUid real_uid;
  GXPipelineUid key;
  UnserializePipelineUid(uid, real_uid);
  GXPipelineKey(m_api_type, m_host_config, real_uid, &key, nullptr);

  // Flagged as empty with a null pipeline object, for later compilation, if it is new.
  uid_table_get(&m_gx_pipeline_cache, &key);
}

void ShaderCache::AppendGXPipelineUID(const GXPipelineUid& config)
{
  if (!m_gx_pipeline_uid_cache_file)
    return;

  SerializedGXPipelineUid disk_uid;
  SerializePipelineUid(config, disk_uid);
  // Keep filesystem writes off the draw path. Save on reload or shutdown.
  uid_array_push(&m_pending_gx_pipeline_uids, &disk_uid);
}

/* Another chunk of free work items; false out of memory */
bool ShaderCache::GrowWork()
{
  WorkChunk* chunk = static_cast<WorkChunk*>(calloc(1, sizeof(WorkChunk)));
  size_t i;
  if (!chunk)
    return false;
  chunk->next = m_work_chunks;
  m_work_chunks = chunk;
  for (i = 0; i < sizeof(chunk->items) / sizeof(chunk->items[0]); i++)
    ReleaseWork(&chunk->items[i]);
  return true;
}

/* A free work item; null when there is none to give. A draw's compiles (on-demand ones, and the
 * stages their pipelines need) never grow the pool: with every item in flight, the draw goes on
 * with the pipeline it has and asks again on a later one. Precompiling grows it. */
ShaderCache::WorkItem* ShaderCache::AllocWork(u8 kind, u32 priority)
{
  WorkItem* item;
  if (!m_free_work && (priority == COMPILE_PRIORITY_ONDEMAND_PIPELINE || !GrowWork()))
    return nullptr;
  item = m_free_work;
  m_free_work = reinterpret_cast<WorkItem*>(item->base.link.next);
  item->base.compile = WorkCompile;
  item->base.retrieve = WorkRetrieve;
  item->base.discard = WorkDiscard;
  item->base.priority = priority;
  item->cache = this;
  item->result = nullptr;
  item->kind = kind;
  item->stages_ready = true;
  item->has_config = false;
  return item;
}

void ShaderCache::ReleaseWork(WorkItem* item)
{
  item->base.link.next = reinterpret_cast<mpsc_stack_node_t*>(m_free_work);
  m_free_work = item;
}

/* Whether the stages a pipeline needs are compiled, queuing those not yet
 * asked for; when they are, the configuration to build it with. */
void ShaderCache::QueueWork(WorkItem* item)
{
  const u32 priority = item->base.priority;

  if (item->kind == WORK_PIPELINE)
  {
    const GXPipelineUid& uid = item->Uid<GXPipelineUid>();
    GXPipelineUid actual_uid;
    GXPipelineBuildUid(uid, &actual_uid);
    bool ready = true;

    const uid_table_value* const vs_it = uid_table_find(&m_vs_cache.shader_map, &actual_uid.vs_uid);
    ready &= vs_it && !vs_it->pending;
    if (!vs_it)
      QueueVertexShaderCompile(actual_uid.vs_uid, priority);

    PixelShaderUid ps_uid = actual_uid.ps_uid;
    ClearUnusedPixelShaderUidBits(m_api_type, m_host_config, &ps_uid);
    const uid_table_value* const ps_it = uid_table_find(&m_ps_cache.shader_map, &ps_uid);
    ready &= ps_it && !ps_it->pending;
    if (!ps_it)
      QueuePixelShaderCompile(ps_uid, priority);

    // If a stage is missing, this item does nothing but come back next frame.
    item->stages_ready = ready;
    item->has_config = false;
    if (ready)
    {
      item->has_config = GetGXPipelineConfig(uid, &item->config);
    }
  }
  else if (item->kind == WORK_UBER_PIPELINE)
  {
    const GXUberPipelineUid& uid = item->Uid<GXUberPipelineUid>();
    bool ready = true;

    const uid_table_value* const vs_it = uid_table_find(&m_uber_vs_cache.shader_map, &uid.vs_uid);
    ready &= vs_it && !vs_it->pending;
    if (!vs_it)
      QueueVertexUberShaderCompile(uid.vs_uid, priority);

    const uid_table_value* const ps_it = uid_table_find(&m_uber_ps_cache.shader_map, &uid.ps_uid);
    ready &= ps_it && !ps_it->pending;
    if (!ps_it)
      QueuePixelUberShaderCompile(uid.ps_uid, priority);

    item->stages_ready = ready;
    item->has_config = false;
    if (ready)
    {
      item->has_config = GetGXPipelineConfig(uid, &item->config);
    }
  }

  m_async_shader_compiler.QueueWorkItem(&item->base, priority);
}

void ShaderCache::WorkCompile(AsyncShaderWork* work)
{
  WorkItem* item = reinterpret_cast<WorkItem*>(work);
  const ShaderCache* cache = item->cache;
  switch (item->kind)
  {
  case WORK_VERTEX_SHADER:
    item->result = cache->CompileVertexShader(item->Uid<VertexShaderUid>());
    break;
  case WORK_VERTEX_UBER_SHADER:
    item->result =
        cache->CompileVertexUberShader(item->Uid<UberShader::VertexShaderUid>());
    break;
  case WORK_PIXEL_SHADER:
    item->result = cache->CompilePixelShader(item->Uid<PixelShaderUid>());
    break;
  case WORK_PIXEL_UBER_SHADER:
    item->result =
        cache->CompilePixelUberShader(item->Uid<UberShader::PixelShaderUid>());
    break;
  case WORK_EFB_COPY_TO_VRAM_PIPELINE:
    item->result = cache->CompileEFBCopyToVRAMPipeline(&item->Uid<EFBCopyFormat>());
    break;
  case WORK_EFB_COPY_TO_RAM_PIPELINE:
    item->result = cache->CompileEFBCopyToRAMPipeline(item->Uid<EFBCopyFormat>());
    break;
  default:
    if (item->has_config)
      item->result = g_gfx->CreatePipeline(item->config);
    break;
  }
}

void ShaderCache::WorkRetrieve(AsyncShaderWork* work)
{
  WorkItem* item = reinterpret_cast<WorkItem*>(work);
  ShaderCache* cache = item->cache;
  void* result = item->result;
  item->result = nullptr;
  switch (item->kind)
  {
  case WORK_VERTEX_SHADER:
    cache->InsertVertexShader(item->Uid<VertexShaderUid>(),
                              static_cast<AbstractShader*>(result));
    break;
  case WORK_VERTEX_UBER_SHADER:
    cache->InsertVertexUberShader(
        item->Uid<UberShader::VertexShaderUid>(),
        static_cast<AbstractShader*>(result));
    break;
  case WORK_PIXEL_SHADER:
    cache->InsertPixelShader(item->Uid<PixelShaderUid>(),
                             static_cast<AbstractShader*>(result));
    break;
  case WORK_PIXEL_UBER_SHADER:
    cache->InsertPixelUberShader(
        item->Uid<UberShader::PixelShaderUid>(),
        static_cast<AbstractShader*>(result));
    break;
  case WORK_PIPELINE:
    if (!item->stages_ready)
    {
      // Queued again for next frame.
      cache->QueueWork(item);
      return;
    }
    cache->InsertGXPipeline(item->Uid<GXPipelineUid>(), static_cast<AbstractPipeline*>(result));
    break;
  case WORK_UBER_PIPELINE:
    if (!item->stages_ready)
    {
      cache->QueueWork(item);
      return;
    }
    cache->InsertGXUberPipeline(
        item->Uid<GXUberPipelineUid>(),
        static_cast<AbstractPipeline*>(result));
    break;
  case WORK_EFB_COPY_TO_VRAM_PIPELINE:
    /* one that failed leaves the one for every format drawing */
    cache->m_efb_copy_format_pipelines[static_cast<u32>(item->Uid<EFBCopyFormat>()) & 15] =
        static_cast<AbstractPipeline*>(result);
    break;
  case WORK_EFB_COPY_TO_RAM_PIPELINE:
  {
    /* a copy may have built it first, on the spot */
    AbstractPipeline** const slot =
        &cache->m_efb_copy_to_ram_pipelines[static_cast<u32>(item->Uid<EFBCopyFormat>()) & 15];
    if (*slot)
      AbstractPipelineDelete(static_cast<AbstractPipeline*>(result));
    else
      *slot = static_cast<AbstractPipeline*>(result);
    break;
  }
  }
  cache->ReleaseWork(item);
}

void ShaderCache::WorkDiscard(AsyncShaderWork* work)
{
  WorkItem* item = reinterpret_cast<WorkItem*>(work);
  if (item->result)
  {
    if (item->kind == WORK_PIPELINE || item->kind == WORK_UBER_PIPELINE ||
        item->kind == WORK_EFB_COPY_TO_VRAM_PIPELINE ||
        item->kind == WORK_EFB_COPY_TO_RAM_PIPELINE)
      AbstractPipelineDelete(static_cast<AbstractPipeline*>(item->result));
    else
      AbstractShaderDelete(static_cast<AbstractShader*>(item->result));
    item->result = nullptr;
  }
  item->cache->ReleaseWork(item);
}

void ShaderCache::QueueVertexShaderCompile(const VertexShaderUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_VERTEX_SHADER, priority);
  if (!item)
    return;
  memcpy(item->uid, &uid, sizeof(uid));
  {
    uid_table_value* const entry = uid_table_get(&m_vs_cache.shader_map, &uid);
    if (entry)
      entry->pending = 1;
  }
  QueueWork(item);
}

void ShaderCache::QueueVertexUberShaderCompile(const UberShader::VertexShaderUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_VERTEX_UBER_SHADER, priority);
  if (!item)
    return;
  memcpy(item->uid, &uid, sizeof(uid));
  {
    uid_table_value* const entry = uid_table_get(&m_uber_vs_cache.shader_map, &uid);
    if (entry)
      entry->pending = 1;
  }
  QueueWork(item);
}

void ShaderCache::QueuePixelShaderCompile(const PixelShaderUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_PIXEL_SHADER, priority);
  if (!item)
    return;
  memcpy(item->uid, &uid, sizeof(uid));
  {
    uid_table_value* const entry = uid_table_get(&m_ps_cache.shader_map, &uid);
    if (entry)
      entry->pending = 1;
  }
  QueueWork(item);
}

void ShaderCache::QueuePixelUberShaderCompile(const UberShader::PixelShaderUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_PIXEL_UBER_SHADER, priority);
  if (!item)
    return;
  memcpy(item->uid, &uid, sizeof(uid));
  {
    uid_table_value* const entry = uid_table_get(&m_uber_ps_cache.shader_map, &uid);
    if (entry)
      entry->pending = 1;
  }
  QueueWork(item);
}

/* false when no work item was free to queue it with */
bool ShaderCache::QueuePipelineCompile(const GXPipelineUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_PIPELINE, priority);
  if (!item)
    return false;
  memcpy(item->uid, &uid, sizeof(uid));
  QueueWork(item);
  {
    uid_table_value* const entry = uid_table_get(&m_gx_pipeline_cache, &uid);
    if (entry)
      entry->pending = 1;
  }
  return true;
}

void ShaderCache::QueueUberPipelineCompile(const GXUberPipelineUid& uid, u32 priority)
{
  WorkItem* item = AllocWork(WORK_UBER_PIPELINE, priority);
  if (!item)
    return;
  memcpy(item->uid, &uid, sizeof(uid));
  QueueWork(item);
  {
    uid_table_value* const entry = uid_table_get(&m_gx_uber_pipeline_cache, &uid);
    if (entry)
      entry->pending = 1;
  }
}

void ShaderCache::QueueUberShaderPipelines()
{
  // Create a dummy vertex format with no attributes.
  // All attributes will be enabled in GetUberVertexFormat.
  PortableVertexDeclaration dummy_vertex_decl = {};
  dummy_vertex_decl.position.components = 4;
  dummy_vertex_decl.position.type = COMPONENT_FORMAT_FLOAT;
  dummy_vertex_decl.position.enable = true;
  dummy_vertex_decl.stride = sizeof(float) * 4;
  NativeVertexFormat* dummy_vertex_format =
      VertexLoaderManager::GetUberVertexFormat(dummy_vertex_decl);
  auto QueueDummyPipeline =
      [&](const UberShader::VertexShaderUid& vs_uid, const GeometryShaderUid& gs_uid,
          const UberShader::PixelShaderUid& ps_uid, const BlendingState& blend) {
        GXUberPipelineUid config;
        config.vertex_format = dummy_vertex_format;
        config.vs_uid = vs_uid;
        config.gs_uid = gs_uid;
        config.ps_uid = ps_uid;
        config.rasterization_state = RenderState::GetCullBackFaceRasterizationState(
            static_cast<PrimitiveType>(gs_uid.GetUidData()->primitive_type));
        config.depth_state = RenderState::GetNoDepthTestingDepthState();
        config.blending_state = blend;
        if (ps_uid.GetUidData()->uint_output)
        {
          // uint_output is only ever enabled when logic ops are enabled.
          config.blending_state.logic_op_enable = true;
          config.blending_state.logic_mode = LOGIC_OP_AND;
        }

        // an empty entry, compiled afterwards, if it is new
        GXUberPipelineUid key;
        UberPipelineKey(m_api_type, m_host_config, config, &key, nullptr);
        uid_table_get(&m_gx_uber_pipeline_cache, &key);
      };

  // Populate the pipeline configs with empty entries, these will be compiled afterwards.
  UberShader::VertexShaderUid vuids[UberShader::VERTEX_UBERSHADER_UIDS];
  UberShader::PixelShaderUid puids[UberShader::PIXEL_UBERSHADER_UIDS];
  GeometryShaderUid guids[GEOMETRY_SHADER_UIDS];
  const u32 num_vuids = UberShader::EnumerateVertexShaderUids(vuids);
  const u32 num_puids = UberShader::EnumeratePixelShaderUids(puids);
  const u32 num_guids = EnumerateGeometryShaderUids(guids);
  for (u32 v = 0; v < num_vuids; v++)
  {
    const UberShader::VertexShaderUid& vuid = vuids[v];
    for (u32 p = 0; p < num_puids; p++)
    {
      // UIDs must have compatible texgens, a mismatching combination will never be queried.
      if (vuid.GetUidData()->num_texgens != puids[p].GetUidData()->num_texgens)
        continue;

      UberShader::PixelShaderUid cleared_puid = puids[p];
      UberShader::ClearUnusedPixelShaderUidBits(m_api_type, m_host_config, &cleared_puid);
      for (u32 g = 0; g < num_guids; g++)
      {
        const GeometryShaderUid& guid = guids[g];
        if (guid.GetUidData()->numTexGens != vuid.GetUidData()->num_texgens ||
            (!guid.GetUidData()->IsPassthrough() && !m_host_config.backend_geometry_shaders))
        {
          continue;
        }
        BlendingState blend = RenderState::GetNoBlendingBlendState();
        QueueDummyPipeline(vuid, guid, cleared_puid, blend);
        /* a logic op draws with dual-source output still asked for, as
         * BlendingState::Generate leaves it */
        if (cleared_puid.GetUidData()->uint_output && !cleared_puid.GetUidData()->no_dual_src)
        {
          blend.use_dual_src = true;
          QueueDummyPipeline(vuid, guid, cleared_puid, blend);
          blend.use_dual_src = false;
        }
        if (g_backend_info.bSupportsDynamicVertexLoader)
        {
          // Not all GPUs need all the pipeline state compiled into shaders, so they tend to key
          // compiled shaders based on some subset of the pipeline state.
          // Some test results:
          //   (GPUs tested: AMD Radeon Pro 5600M, Nvidia GT 750M, Intel UHD 630,
          //    Intel Iris Pro 5200, Apple M1)
          // MacOS Metal:
          //  - AMD, Nvidia, Intel GPUs: Shaders are keyed on vertex layout and whether or not
          //    dual source blend is enabled.  That's it.
          //  - Apple GPUs: Shaders are keyed on vertex layout and all blending settings.  We use
          //    framebuffer fetch here, so the only blending settings used by ubershaders are the
          //    alpha_update and color_update ones.  Also keyed on primitive type, but Metal
          //    supports setting it to "unknown" and we do for ubershaders (but MoltenVK won't).
          // Windows Vulkan:
          //  - AMD, Nvidia: Definitely keyed on dual source blend, but the others seem more random
          //    Changing a setting on one shader will require a recompile, but changing the same
          //    setting on another won't.  Compiling a copy with alpha_update off, color_update off,
          //    and one with DSB on seems to get pretty good coverage though.
          // Windows D3D12:
          //  - AMD: Keyed on dual source blend and vertex layout
          //  - Nvidia Kepler: No recompiles for changes to vertex layout or blend
          // So the write masks are not worth a pipeline each there.
          if (m_api_type != API_TYPE_D3D)
          {
            blend.alpha_update = false;
            QueueDummyPipeline(vuid, guid, cleared_puid, blend);
            blend.alpha_update = true;
            blend.color_update = false;
            QueueDummyPipeline(vuid, guid, cleared_puid, blend);
            blend.color_update = true;
          }
          if (!cleared_puid.GetUidData()->no_dual_src && !cleared_puid.GetUidData()->uint_output)
          {
            blend.blend_enable = true;
            blend.use_dual_src = true;
            blend.src_factor = SRC_BLEND_FACTOR_SRC_ALPHA;
            blend.dst_factor = DST_BLEND_FACTOR_INV_SRC_ALPHA;
            QueueDummyPipeline(vuid, guid, cleared_puid, blend);
          }
        }
      }
    }
  }
}

AbstractPipeline* ShaderCache::CompileEFBCopyToVRAMPipeline(const EFBCopyFormat* format) const
{
  AbstractShader* const shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Pixel, TextureConversionShaderGen::BuildPixelShader, format,
      "EFB copy to VRAM pixel shader");
  AbstractPipelineConfig config = {};
  if (!shader)
    return nullptr;
  config.vertex_format = nullptr;
  config.vertex_shader = m_efb_copy_vertex_shader;
  config.geometry_shader =
      UseGeometryShaderForEFBCopies() ? m_texcoord_geometry_shader : nullptr;
  config.pixel_shader = shader;
  config.rasterization_state = RenderState::GetNoCullRasterizationState(PRIMITIVE_TYPE_TRIANGLES);
  config.depth_state = RenderState::GetNoDepthTestingDepthState();
  config.blending_state = RenderState::GetNoBlendingBlendState();
  config.framebuffer_state = RenderState::GetRGBA8FramebufferState();
  config.usage = AbstractPipelineUsage::Utility;
  return PipelineOnce(config, shader);
}

const AbstractPipeline* ShaderCache::GetEFBCopyToVRAMPipeline(EFBCopyFormat format)
{
  const u32 i = static_cast<u32>(format) & 15;
  if (m_efb_copy_format_pipelines[i])
    return m_efb_copy_format_pipelines[i];
  /* built on a worker, while the one for every format draws */
  if (!m_efb_copy_format_asked[i] && m_async_shader_compiler.HasWorkerThreads())
  {
    WorkItem* const item = AllocWork(WORK_EFB_COPY_TO_VRAM_PIPELINE, COMPILE_PRIORITY_ONDEMAND_PIPELINE);
    if (item)
    {
      memcpy(item->uid, &format, sizeof(format));
      m_efb_copy_format_asked[i] = true;
      m_async_shader_compiler.QueueWorkItem(&item->base, item->base.priority);
    }
  }
  return m_efb_copy_to_vram_pipeline;
}

AbstractPipeline* ShaderCache::CompileEFBCopyToRAMPipeline(EFBCopyFormat format) const
{
  const TextureConversionShaderTiled::EncodingShaderBuildArgs args = {format, m_api_type};
  AbstractShader* const shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Pixel, TextureConversionShaderTiled::BuildEncodingShader, &args,
      "EFB copy to RAM pixel shader");
  AbstractPipelineConfig config = {};
  if (!shader)
    return nullptr;
  config.vertex_shader = m_screen_quad_vertex_shader;
  config.pixel_shader = shader;
  config.rasterization_state = RenderState::GetNoCullRasterizationState(PRIMITIVE_TYPE_TRIANGLES);
  config.depth_state = RenderState::GetNoDepthTestingDepthState();
  config.blending_state = RenderState::GetNoBlendingBlendState();
  config.framebuffer_state = RenderState::GetColorFramebufferState(AbstractTextureFormat::BGRA8);
  config.usage = AbstractPipelineUsage::Utility;
  return PipelineOnce(config, shader);
}

/* Where copies to RAM may be made, every format's encoder is built on the workers before the
 * game starts: a copy to RAM has no other pipeline to draw with while one builds. Returns whether
 * any was queued, to wait for. */
bool ShaderCache::QueueEFBCopyToRAMPipelines()
{
  bool queued = false;
  static const EFBCopyFormat formats[] = {
      EFB_COPY_FORMAT_R4,     EFB_COPY_FORMAT_R8_0X1, EFB_COPY_FORMAT_RA4,   EFB_COPY_FORMAT_RA8,
      EFB_COPY_FORMAT_RGB565, EFB_COPY_FORMAT_RGB5A3, EFB_COPY_FORMAT_RGBA8, EFB_COPY_FORMAT_A8,
      EFB_COPY_FORMAT_R8,     EFB_COPY_FORMAT_G8,     EFB_COPY_FORMAT_B8,    EFB_COPY_FORMAT_RG8,
      EFB_COPY_FORMAT_GB8,    EFB_COPY_FORMAT_XFB};
  size_t i;

  if ((g_ActiveConfig.bSkipEFBCopyToRam && g_ActiveConfig.bSkipXFBCopyToRam) ||
      !m_async_shader_compiler.HasWorkerThreads())
    return false;
  for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
  {
    WorkItem* item;
    if (m_efb_copy_to_ram_pipelines[static_cast<u32>(formats[i]) & 15])
      continue;
    item = AllocWork(WORK_EFB_COPY_TO_RAM_PIPELINE, COMPILE_PRIORITY_SHADERCACHE_PIPELINE);
    if (!item)
      break;
    memcpy(item->uid, &formats[i], sizeof(formats[i]));
    m_async_shader_compiler.QueueWorkItem(&item->base, item->base.priority);
    queued = true;
  }
  return queued;
}

const AbstractPipeline* ShaderCache::GetEFBCopyToRAMPipeline(EFBCopyFormat format)
{
  AbstractPipeline** const slot = &m_efb_copy_to_ram_pipelines[static_cast<u32>(format) & 15];
  if (*slot)
    return *slot;
  STUTTER_MARK(t);
  *slot = CompileEFBCopyToRAMPipeline(format);
  STUTTER_SINCE(STUTTER_DRAW_EFB_COPY_TO_RAM, t);
  return *slot;
}


bool ShaderCache::CompileSharedPipelines()
{
  static const u32 texcoord_varyings[2] = {1, 0};
  static const u32 color_varyings[2] = {0, 1};
  m_screen_quad_vertex_shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Vertex, FramebufferShaderGen::BuildScreenQuadVertexShader, nullptr,
      "Screen quad vertex shader");
  m_texture_copy_vertex_shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Vertex, FramebufferShaderGen::BuildTextureCopyVertexShader, nullptr,
      "Texture copy vertex shader");
  m_efb_copy_vertex_shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Vertex, TextureConversionShaderGen::BuildVertexShader, nullptr,
      "EFB copy vertex shader");
  if (!m_screen_quad_vertex_shader || !m_texture_copy_vertex_shader || !m_efb_copy_vertex_shader)
    return false;

  if (UseGeometryShaderForEFBCopies())
  {
    m_texcoord_geometry_shader = g_gfx->CreateShaderFromBuild(
        ShaderStage::Geometry, FramebufferShaderGen::BuildPassthroughGeometryShader,
        texcoord_varyings, "Texcoord passthrough geometry shader");
    m_color_geometry_shader = g_gfx->CreateShaderFromBuild(
        ShaderStage::Geometry, FramebufferShaderGen::BuildPassthroughGeometryShader,
        color_varyings, "Color passthrough geometry shader");
    if (!m_texcoord_geometry_shader || !m_color_geometry_shader)
      return false;
  }

  m_texture_copy_pixel_shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Pixel, FramebufferShaderGen::BuildTextureCopyPixelShader, nullptr,
      "Texture copy pixel shader");
  m_color_pixel_shader = g_gfx->CreateShaderFromBuild(
      ShaderStage::Pixel, FramebufferShaderGen::BuildColorPixelShader, nullptr,
      "Color pixel shader");
  if (!m_texture_copy_pixel_shader || !m_color_pixel_shader)
    return false;

  AbstractPipelineConfig config;
  config.vertex_format = nullptr;
  config.vertex_shader = m_texture_copy_vertex_shader;
  config.geometry_shader = nullptr;
  config.pixel_shader = m_texture_copy_pixel_shader;
  config.rasterization_state = RenderState::GetNoCullRasterizationState(PRIMITIVE_TYPE_TRIANGLES);
  config.depth_state = RenderState::GetNoDepthTestingDepthState();
  config.blending_state = RenderState::GetNoBlendingBlendState();
  config.framebuffer_state = RenderState::GetRGBA8FramebufferState();
  config.usage = AbstractPipelineUsage::Utility;
  m_copy_rgba8_pipeline = g_gfx->CreatePipeline(config);
  if (!m_copy_rgba8_pipeline)
    return false;

  m_efb_copy_to_vram_pipeline = CompileEFBCopyToVRAMPipeline(nullptr);
  if (!m_efb_copy_to_vram_pipeline)
    return false;

  if (UseGeometryShaderForEFBCopies())
  {
    config.geometry_shader = m_texcoord_geometry_shader;
    m_rgba8_stereo_copy_pipeline = g_gfx->CreatePipeline(config);
    if (!m_rgba8_stereo_copy_pipeline)
      return false;
  }

  if (m_host_config.backend_palette_conversion)
  {
    config.vertex_shader = m_screen_quad_vertex_shader;
    config.geometry_shader = nullptr;

    for (size_t i = 0; i < NUM_PALETTE_CONVERSION_SHADERS; i++)
    {
      TLUTFormat format = static_cast<TLUTFormat>(i);
      AbstractShader* const shader = g_gfx->CreateShaderFromSource(
          ShaderStage::Pixel,
          TextureConversionShaderTiled::GeneratePaletteConversionShader(format, m_api_type),
          "Palette conversion pixel shader");
      if (!shader)
        return false;

      config.pixel_shader = shader;
      m_palette_conversion_pipelines[i] = PipelineOnce(config, shader);
      if (!m_palette_conversion_pipelines[i])
        return false;
    }
  }

  CompileTextureConversionPipelines();
  return true;
}

const AbstractPipeline* ShaderCache::GetPaletteConversionPipeline(TLUTFormat format)
{
  ASSERT(static_cast<size_t>(format) < NUM_PALETTE_CONVERSION_SHADERS);
  return m_palette_conversion_pipelines[static_cast<size_t>(format)];
}

/* Builds and keeps the pipeline reinterpreting from_format as to_format, or that there is none. */
const AbstractPipeline* ShaderCache::BuildTextureReinterpretPipeline(TextureFormat from_format,
                                                                     TextureFormat to_format)
{
  const u32 key[2] = {static_cast<u32>(from_format), static_cast<u32>(to_format)};
  const TextureFormat formats[2] = {from_format, to_format};
  AbstractShader* const shader =
      g_gfx->CreateShaderFromBuild(ShaderStage::Pixel, FramebufferShaderGen::BuildTextureReinterpretShader,
                                   formats, "Texture reinterpret pixel shader");
  AbstractPipelineConfig config;

  if (!shader)
    return KeepPipeline(&m_texture_reinterpret_pipelines, key, nullptr);

  config.vertex_format = nullptr;
  config.vertex_shader = m_screen_quad_vertex_shader;
  config.geometry_shader = nullptr;
  config.pixel_shader = shader;
  config.rasterization_state = RenderState::GetNoCullRasterizationState(PRIMITIVE_TYPE_TRIANGLES);
  config.depth_state = RenderState::GetNoDepthTestingDepthState();
  config.blending_state = RenderState::GetNoBlendingBlendState();
  config.framebuffer_state = RenderState::GetRGBA8FramebufferState();
  config.usage = AbstractPipelineUsage::Utility;
  return KeepPipeline(&m_texture_reinterpret_pipelines, key, PipelineOnce(config, shader));
}

const AbstractPipeline* ShaderCache::GetTextureReinterpretPipeline(TextureFormat from_format,
                                                                   TextureFormat to_format)
{
  const u32 key[2] = {static_cast<u32>(from_format), static_cast<u32>(to_format)};
  const uid_table_value* found = uid_table_find(&m_texture_reinterpret_pipelines, key);
  if (found)
    return PipelineOf(found);
  /* every pair there is was built with the shared pipelines: this one is not one */
  STUTTER_MARK(t);
  const AbstractPipeline* const kept = BuildTextureReinterpretPipeline(from_format, to_format);
  STUTTER_SINCE(STUTTER_DRAW_REINTERPRET, t);
  return kept;
}

/* Builds and keeps the shader decoding format, with its palette's format, or that there is none. */
const AbstractShader* ShaderCache::BuildTextureDecodingShader(TextureFormat format,
                                                              const TLUTFormat* palette_format)
{
  const u32 key[2] = {static_cast<u32>(format),
                      static_cast<u32>(palette_format ? *palette_format : TLUT_FORMAT_IA8)};
  uid_table_value* const value = uid_table_get(&m_texture_decoding_shaders, key);
  if (!value)
    return nullptr;

  ShaderCode shader_source =
      TextureConversionShaderTiled::GenerateDecodingShader(format, palette_format, API_TYPE_OPENGL);
  if (shader_source.GetBuffer().empty())
    return nullptr;

  value->object = g_gfx->CreateShaderFromSource(ShaderStage::Compute, shader_source,
                                                "Texture decoding compute shader");
  return ShaderOf(value);
}

const AbstractShader* ShaderCache::GetTextureDecodingShader(TextureFormat format,
                                                            const TLUTFormat* palette_format)
{
  const u32 key[2] = {static_cast<u32>(format),
                      static_cast<u32>(palette_format ? *palette_format : TLUT_FORMAT_IA8)};
  const uid_table_value* found = uid_table_find(&m_texture_decoding_shaders, key);
  if (found)
    return ShaderOf(found);
  /* with GPU texture decoding, every one there is was built with the shared pipelines */
  STUTTER_MARK(t);
  const AbstractShader* const kept = BuildTextureDecodingShader(format, palette_format);
  STUTTER_SINCE(STUTTER_DRAW_DECODE, t);
  return kept;
}

/* Every texture reinterpretation there is (CanReinterpretTextureOnGPU), and with GPU texture
 * decoding every decoding shader, built with the shared pipelines. */
void ShaderCache::CompileTextureConversionPipelines()
{
  static const TextureFormat reinterpretable[] = {TEXTURE_FORMAT_I8, TEXTURE_FORMAT_IA4,
                                                  TEXTURE_FORMAT_IA8, TEXTURE_FORMAT_RGB565,
                                                  TEXTURE_FORMAT_RGB5A3};
  static const TextureFormat decodable[] = {
      TEXTURE_FORMAT_I4,     TEXTURE_FORMAT_I8,     TEXTURE_FORMAT_IA4,   TEXTURE_FORMAT_IA8,
      TEXTURE_FORMAT_RGB565, TEXTURE_FORMAT_RGB5A3, TEXTURE_FORMAT_RGBA8, TEXTURE_FORMAT_C4,
      TEXTURE_FORMAT_C8,     TEXTURE_FORMAT_C14X2,  TEXTURE_FORMAT_CMPR,  TEXTURE_FORMAT_XFB};
  static const TLUTFormat palettes[] = {TLUT_FORMAT_IA8, TLUT_FORMAT_RGB565, TLUT_FORMAT_RGB5A3};
  size_t i, j;

  for (i = 0; i < sizeof(reinterpretable) / sizeof(reinterpretable[0]); i++)
  {
    for (j = 0; j < sizeof(reinterpretable) / sizeof(reinterpretable[0]); j++)
    {
      /* one that fails to build is kept as failed, as it would be on a draw */
      if (i != j && CanReinterpretTextureOnGPU(reinterpretable[i], reinterpretable[j]))
        BuildTextureReinterpretPipeline(reinterpretable[i], reinterpretable[j]);
    }
  }

  if (!video_config_gpu_texture_decoding(&g_ActiveConfig))
    return;
  for (i = 0; i < sizeof(decodable) / sizeof(decodable[0]); i++)
  {
    const TextureConversionShaderTiled::DecodingShaderInfo* const info =
        TextureConversionShaderTiled::GetDecodingShaderInfo(decodable[i]);
    if (!info)
      continue;
    if (!info->palette_size)
    {
      BuildTextureDecodingShader(decodable[i], nullptr);
      continue;
    }
    for (j = 0; j < sizeof(palettes) / sizeof(palettes[0]); j++)
      BuildTextureDecodingShader(decodable[i], &palettes[j]);
  }
}
}  // namespace VideoCommon
