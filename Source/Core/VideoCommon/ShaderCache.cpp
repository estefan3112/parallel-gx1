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

#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/TextureFormats.h"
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
  size_t size = sizeof(struct vertex_shader_uid_data);
  size = sizeof(struct vertex_ubershader_uid_data) > size ?
             sizeof(struct vertex_ubershader_uid_data) :
             size;
  size = sizeof(struct pixel_shader_uid_data) > size ? sizeof(struct pixel_shader_uid_data) : size;
  size = sizeof(struct pixel_ubershader_uid_data) > size ?
             sizeof(struct pixel_ubershader_uid_data) :
             size;
  size = sizeof(struct gx_pipeline_uid) > size ? sizeof(struct gx_pipeline_uid) : size;
  size = sizeof(struct gx_uber_pipeline_uid) > size ? sizeof(struct gx_uber_pipeline_uid) : size;
  return size;
}

struct ShaderCache::WorkItem
{
  AsyncShaderWork base;  // first
  ShaderCache* cache;
  void* result;  // struct gfx_shader* or struct gfx_pipeline*, owned until retrieved
  u8 kind;
  bool stages_ready;
  bool has_config;
  struct gfx_pipeline_config config;
  alignas(8) unsigned char uid[WorkUidSize()];

  template <typename T>
  T& Uid()
  {
    return *reinterpret_cast<T*>(uid);
  }
};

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
  disk_cache_init(&m_gx_pipeline_disk_cache, sizeof(struct gx_pipeline_uid_serialized));
  disk_cache_init(&m_gx_uber_pipeline_disk_cache, sizeof(struct gx_uber_pipeline_uid_serialized));
  uid_table_init(&m_gx_pipeline_cache, sizeof(struct gx_pipeline_uid));
  uid_table_init(&m_gx_uber_pipeline_cache, sizeof(struct gx_uber_pipeline_uid));
  uid_table_init(&m_recorded_uber_pipeline_uids, sizeof(struct gx_uber_pipeline_uid));
  uid_table_init(&m_texture_reinterpret_pipelines, sizeof(u32) * 2);
  uid_table_init(&m_texture_decoding_shaders, sizeof(u32) * 2);
  /* Room from the start for the pipelines and shaders the heaviest games reach: growing
   * moves every entry, megabytes for pipelines, in the frame that adds one */
  uid_table_reserve(&m_gx_pipeline_cache, 1024);
  uid_table_reserve(&m_vs_cache.shader_map, 512);
  uid_table_reserve(&m_ps_cache.shader_map, 512);
  uid_array_init(&m_pending_gx_pipeline_uids, sizeof(struct gx_pipeline_uid_serialized));
  uid_array_init(&m_pending_gx_uber_pipeline_uids, sizeof(struct gx_uber_pipeline_uid_serialized));
  uid_array_init(&m_unwritten_gx_pipelines, sizeof(struct gx_pipeline_uid));
}

static struct gfx_shader* ShaderOf(const uid_table_value* value)
{
  return static_cast<struct gfx_shader*>(value->object);
}

static struct gfx_pipeline* PipelineOf(const uid_table_value* value)
{
  return static_cast<struct gfx_pipeline*>(value->object);
}

/* Deletes every pipeline a table holds, keeping their uids as not compiling. */
static void DropPipelines(uid_table* cache)
{
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  while ((value = uid_table_next(cache, &cursor, &key)))
  {
    gfx_pipeline_delete(PipelineOf(value));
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
    gfx_shader_delete(ShaderOf(value));
  uid_table_clear(cache);
}

/* A pipeline built with a shader of its own, which goes once it is built. */
static struct gfx_pipeline* PipelineOnce(const struct gfx_pipeline_config& config,
                                         struct gfx_shader* shader)
{
  struct gfx_pipeline* const pipeline = gfx_create_pipeline(&config, nullptr, 0);
  gfx_shader_delete(shader);
  return pipeline;
}

/* Keeps a pipeline, or that it failed, under key; the table holds it from then on. */
static const struct gfx_pipeline* KeepPipeline(uid_table* cache, const void* key,
                                               struct gfx_pipeline* pipeline)
{
  uid_table_value* value = uid_table_get(cache, key);
  if (!value)
  {
    gfx_pipeline_delete(pipeline);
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
  m_host_config.bits = shader_host_config_current().bits;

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
  m_async_shader_compiler.SetDeferred(gfx_compiles_shaders_on_its_own_threads());
  event_hook_register(
      &m_frame_end_handler, &video_events_get()->after_frame_event,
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
    const struct gx_pipeline_uid* const uid =
        static_cast<const struct gx_pipeline_uid*>(uid_array_at(&m_unwritten_gx_pipelines, i));
    const uid_table_value* const it = uid_table_find(&m_gx_pipeline_cache, uid);
    if (it && it->object && gfx_pipeline_is_building(PipelineOf(it)))
    {
      i++;
      continue;
    }
    if (it && it->object && gfx_pipeline_is_ready(PipelineOf(it)))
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
                            const struct gx_uber_pipeline_uid& uid,
                            struct gx_uber_pipeline_uid* key, GXDrawState* draw_state);
static void GXPipelineKey(api_type_t api_type, const ShaderHostConfig& host_config,
                          const struct gx_pipeline_uid& uid, struct gx_pipeline_uid* key,
                          GXDrawState* draw_state);
static void GXPipelineBuildUid(const struct gx_pipeline_uid& key, struct gx_pipeline_uid* uid);

const struct gfx_pipeline* ShaderCache::GetPipelineForUid(const struct gx_pipeline_uid& uid,
                                                          GXDrawState* draw_state)
{
  struct gx_pipeline_uid key;
  GXPipelineKey(m_api_type, m_host_config, uid, &key, draw_state);
  const uid_table_value* const it = uid_table_find(&m_gx_pipeline_cache, &key);
  if (it && !it->pending)
    return PipelineOf(it);

  STUTTER_DRAW_MARK(t);
  const bool exists_in_cache = it != nullptr;
  struct gfx_pipeline* pipeline = nullptr;
  struct gfx_pipeline_config pipeline_config;
  if (GetGXPipelineConfig(key, &pipeline_config))
    pipeline = gfx_create_pipeline(&pipeline_config, nullptr, 0);
  if (g_ActiveConfig.bShaderCache && !exists_in_cache)
    AppendGXPipelineUID(uid);
  const struct gfx_pipeline* const kept = InsertGXPipeline(key, pipeline);
  STUTTER_DRAW_SINCE(STUTTER_DRAW_GX_PIPELINE, t);
  return kept;
}

bool ShaderCache::GetPipelineForUidAsync(const struct gx_pipeline_uid& uid, GXDrawState* draw_state,
                                         const struct gfx_pipeline** pipeline)
{
  struct gx_pipeline_uid key;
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

const struct gfx_pipeline*
ShaderCache::GetUberPipelineForUid(const struct gx_uber_pipeline_uid& uid, GXDrawState* draw_state)
{
  struct gx_uber_pipeline_uid key;
  /* every one a draw uses is recorded, to be built before the game
   * starts next time */
  if (m_gx_uber_pipeline_uid_cache_file && !uid_table_find(&m_recorded_uber_pipeline_uids, &uid))
    AppendGXUberPipelineUID(uid);
  UberPipelineKey(m_api_type, m_host_config, uid, &key, draw_state);
  const uid_table_value* const it = uid_table_find(&m_gx_uber_pipeline_cache, &key);
  if (it && !it->pending)
    return PipelineOf(it);

  STUTTER_DRAW_MARK(t);
  struct gfx_pipeline* pipeline = nullptr;
  struct gfx_pipeline_config pipeline_config;
  if (GetGXPipelineConfig(key, &pipeline_config))
    pipeline = gfx_create_pipeline(&pipeline_config, nullptr, 0);
  const struct gfx_pipeline* const kept = InsertGXUberPipeline(key, pipeline);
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
    serialized_uid.vertex_decl = uid.vertex_format->decl;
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
  std::memset(&real_uid, 0, sizeof(real_uid));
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

template <u32 stage, typename K, typename T>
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
      struct gfx_shader* const shader =
          gfx_create_shader_from_binary(stage, value, value_size, nullptr);
      if (shader)
      {
        uid_table_value* const entry = uid_table_get(&cache.shader_map, &key);
        if (!entry)
        {
          gfx_shader_delete(shader);
          return;
        }
        gfx_shader_delete(ShaderOf(entry));
        entry->object = shader;
        entry->pending = 0;

        switch (stage)
        {
        case GFX_STAGE_VERTEX:
          break;
        case GFX_STAGE_PIXEL:
          break;
        default:
          break;
        }
      }
    }

  private:
    T& cache;
  };

  char filename[PATH_MAX_LENGTH];
  shader_cache_file_name(filename, sizeof(filename), api_type, type, include_gameid, true);
  CacheReader reader(cache);
  const u32 count = disk_cache_open(&cache.disk_cache, filename, CacheReader::Read, &reader);
  INFO_LOG(VIDEO, "Loaded %u cached shaders from %s", count, filename);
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

      struct gfx_pipeline_config config;
      if (!this_ptr->GetGXPipelineConfig(real_uid, &config))
        return;

      struct gfx_pipeline* const pipeline = gfx_create_pipeline(&config, value, value_size);
      if (!pipeline)
      {
        // If any of the pipelines fail to create, consider the cache stale.
        failed = true;
        return;
      }

      uid_table_value* const entry = uid_table_get(&cache, &real_uid);
      if (!entry)
      {
        gfx_pipeline_delete(pipeline);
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

  char filename[PATH_MAX_LENGTH];
  shader_cache_file_name(filename, sizeof(filename), api_type, type, include_gameid, true);
  CacheReader reader(this, cache);
  const u32 count = disk_cache_open(disk_cache, filename, CacheReader::Read, &reader);
  INFO_LOG(VIDEO, "Loaded %u cached pipelines from %s", count, filename);

  // If any of the pipelines in the cache failed to create, it's likely because of a change of
  // driver version, or system configuration. In this case, when the UID cache picks up the pipeline
  // later on, we'll write a duplicate entry to the pipeline cache. There's also no point in keeping
  // the old cache data around, so discard and recreate the disk cache.
  if (reader.AnyFailed())
  {
    WARN_LOG(VIDEO, "Failed to load one or more pipelines from cache '%s'. Discarding.", filename);
    disk_cache_close(disk_cache);
    common_file_delete(filename);
    disk_cache_open(disk_cache, filename, CacheReader::Read, &reader);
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
    LoadShaderCache<GFX_STAGE_VERTEX, struct vertex_ubershader_uid_data>(
        m_uber_vs_cache, m_api_type, "uber-vs", false);
    LoadShaderCache<GFX_STAGE_PIXEL, struct pixel_ubershader_uid_data>(m_uber_ps_cache, m_api_type,
                                                                       "uber-ps", false);

    // We also share geometry shaders, as there aren't many variants.
    if (m_host_config.backend_geometry_shaders)
      LoadShaderCache<GFX_STAGE_GEOMETRY, struct geometry_shader_uid_data>(m_gs_cache, m_api_type,
                                                                           "gs", false);

    // Specialized shaders, gameid-specific.
    LoadShaderCache<GFX_STAGE_VERTEX, struct vertex_shader_uid_data>(m_vs_cache, m_api_type,
                                                                     "specialized-vs", true);
    LoadShaderCache<GFX_STAGE_PIXEL, struct pixel_shader_uid_data>(m_ps_cache, m_api_type,
                                                                   "specialized-ps", true);
  }

  if (g_backend_info.bSupportsPipelineCacheData)
  {
    LoadPipelineCache<struct gx_pipeline_uid, struct gx_pipeline_uid_serialized>(
        m_gx_pipeline_cache, &m_gx_pipeline_disk_cache, m_api_type, "specialized-pipeline", true);
    LoadPipelineCache<struct gx_uber_pipeline_uid, struct gx_uber_pipeline_uid_serialized>(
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

  gfx_shader_delete(m_screen_quad_vertex_shader);
  m_screen_quad_vertex_shader = nullptr;
  gfx_shader_delete(m_texture_copy_vertex_shader);
  m_texture_copy_vertex_shader = nullptr;
  gfx_shader_delete(m_efb_copy_vertex_shader);
  m_efb_copy_vertex_shader = nullptr;
  gfx_shader_delete(m_texcoord_geometry_shader);
  m_texcoord_geometry_shader = nullptr;
  gfx_shader_delete(m_color_geometry_shader);
  m_color_geometry_shader = nullptr;
  gfx_shader_delete(m_texture_copy_pixel_shader);
  m_texture_copy_pixel_shader = nullptr;
  gfx_shader_delete(m_color_pixel_shader);
  m_color_pixel_shader = nullptr;

  gfx_pipeline_delete(m_efb_copy_to_vram_pipeline);
  m_efb_copy_to_vram_pipeline = nullptr;
  for (size_t i = 0; i < 16; i++)
  {
    gfx_pipeline_delete(m_efb_copy_format_pipelines[i]);
    m_efb_copy_format_pipelines[i] = nullptr;
    m_efb_copy_format_asked[i] = false;
  }
  for (size_t i = 0; i < 16; i++)
  {
    gfx_pipeline_delete(m_efb_copy_to_ram_pipelines[i]);
    m_efb_copy_to_ram_pipelines[i] = nullptr;
  }
  gfx_pipeline_delete(m_copy_rgba8_pipeline);
  m_copy_rgba8_pipeline = nullptr;
  gfx_pipeline_delete(m_rgba8_stereo_copy_pipeline);
  m_rgba8_stereo_copy_pipeline = nullptr;
  for (struct gfx_pipeline*& pipeline : m_palette_conversion_pipelines)
  {
    gfx_pipeline_delete(pipeline);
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
      QueuePipelineCompile(*static_cast<const struct gx_pipeline_uid*>(key),
                           COMPILE_PRIORITY_SHADERCACHE_PIPELINE);
  }
  cursor = 0;
  while ((value = uid_table_next(&m_gx_uber_pipeline_cache, &cursor, &key)))
  {
    if (!value->object)
      QueueUberPipelineCompile(*static_cast<const struct gx_uber_pipeline_uid*>(key),
                               COMPILE_PRIORITY_UBERSHADER_PIPELINE);
  }
}

struct gfx_shader* ShaderCache::CompileVertexShader(const struct vertex_shader_uid_data& uid) const
{
  const vertex_shader_args args = {&m_host_config, &uid, m_api_type};
  return gfx_create_shader_from_build(GFX_STAGE_VERTEX, vertex_shader_build, &args,
                                      "Vertex shader");
}

struct gfx_shader*
ShaderCache::CompileVertexUberShader(const struct vertex_ubershader_uid_data& uid) const
{
  const uber_vertex_shader_args args = {&m_host_config, &uid, m_api_type};
  return gfx_create_shader_from_build(GFX_STAGE_VERTEX, uber_vertex_shader_build, &args,
                                      "Vertex ubershader");
}

struct gfx_shader* ShaderCache::CompilePixelShader(const struct pixel_shader_uid_data& uid) const
{
  const pixel_shader_args args = {&m_host_config, &uid, m_api_type};
  return gfx_create_shader_from_build(GFX_STAGE_PIXEL, pixel_shader_build, &args, "Pixel shader");
}

struct gfx_shader*
ShaderCache::CompilePixelUberShader(const struct pixel_ubershader_uid_data& uid) const
{
  const uber_pixel_shader_args args = {&m_host_config, &uid, m_api_type};
  return gfx_create_shader_from_build(GFX_STAGE_PIXEL, uber_pixel_shader_build, &args,
                                      "Pixel ubershader");
}

const struct gfx_shader* ShaderCache::InsertVertexShader(const struct vertex_shader_uid_data& uid,
                                                         struct gfx_shader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_vs_cache.shader_map, &uid);
  if (!entry)
  {
    gfx_shader_delete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    gfx_shader_delete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = gfx_shader_get_binary(shader, &binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_vs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const struct gfx_shader*
ShaderCache::InsertVertexUberShader(const struct vertex_ubershader_uid_data& uid,
                                    struct gfx_shader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_uber_vs_cache.shader_map, &uid);
  if (!entry)
  {
    gfx_shader_delete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    gfx_shader_delete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = gfx_shader_get_binary(shader, &binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_uber_vs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const struct gfx_shader* ShaderCache::InsertPixelShader(const struct pixel_shader_uid_data& uid,
                                                        struct gfx_shader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_ps_cache.shader_map, &uid);
  if (!entry)
  {
    gfx_shader_delete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    gfx_shader_delete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = gfx_shader_get_binary(shader, &binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_ps_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const struct gfx_shader*
ShaderCache::InsertPixelUberShader(const struct pixel_ubershader_uid_data& uid,
                                   struct gfx_shader* shader)
{
  uid_table_value* const entry = uid_table_get(&m_uber_ps_cache.shader_map, &uid);
  if (!entry)
  {
    gfx_shader_delete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    gfx_shader_delete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = gfx_shader_get_binary(shader, &binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_uber_ps_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

const struct gfx_shader*
ShaderCache::CreateGeometryShader(const struct geometry_shader_uid_data& uid)
{
  const geometry_shader_args args = {&m_host_config, &uid, m_api_type};
  struct gfx_shader* shader = gfx_create_shader_from_build(
      GFX_STAGE_GEOMETRY, geometry_shader_build, &args, "Geometry shader");

  uid_table_value* const entry = uid_table_get(&m_gs_cache.shader_map, &uid);
  if (!entry)
  {
    gfx_shader_delete(shader);
    return nullptr;
  }
  entry->pending = 0;

  if (shader && entry->object)
  {
    gfx_shader_delete(shader);
    shader = nullptr;
  }
  if (shader)
  {
    if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
    {
      size_t binary_size;
      const u8* binary = gfx_shader_get_binary(shader, &binary_size);
      if (binary_size)
        disk_cache_append_borrowed(&m_gs_cache.disk_cache, &uid, binary,
                                   static_cast<u32>(binary_size));
    }
    entry->object = shader;
  }

  return ShaderOf(entry);
}

bool ShaderCache::NeedsGeometryShader(const struct geometry_shader_uid_data& uid) const
{
  return m_host_config.backend_geometry_shaders && !geometry_shader_is_passthrough(&uid);
}

bool ShaderCache::UseGeometryShaderForEFBCopies() const
{
  return m_host_config.backend_geometry_shaders && m_host_config.stereo;
}

struct gfx_pipeline_config ShaderCache::GetGXPipelineConfig(
    const struct gfx_vertex_format* vertex_format, const struct gfx_shader* vertex_shader,
    const struct gfx_shader* geometry_shader, const struct gfx_shader* pixel_shader,
    const RasterizationState& rasterization_state, const DepthState& depth_state,
    const BlendingState& blending_state, u32 usage)
{
  struct gfx_pipeline_config config = {};
  config.usage = usage;
  config.vertex_format = vertex_format;
  config.vertex_shader = vertex_shader;
  config.geometry_shader = geometry_shader;
  config.pixel_shader = pixel_shader;
  config.rasterization = rasterization_state.hex;
  config.depth = depth_state.hex;
  config.blending = blending_state.hex;
  config.framebuffer = fbm_framebuffer_state().hex;
  return config;
}

bool ShaderCache::GetGXPipelineConfig(const struct gx_pipeline_uid& config_in,
                                      struct gfx_pipeline_config* out)
{
  struct gx_pipeline_uid config;
  GXPipelineBuildUid(config_in, &config);
  const struct gfx_shader* vs;
  const uid_table_value* const vs_iter = uid_table_find(&m_vs_cache.shader_map, &config.vs_uid);
  if (vs_iter && !vs_iter->pending)
    vs = ShaderOf(vs_iter);
  else
    vs = InsertVertexShader(config.vs_uid, CompileVertexShader(config.vs_uid));

  struct pixel_shader_uid_data ps_uid = config.ps_uid;
  pixel_shader_uid_clear_unused(&ps_uid, m_api_type, &m_host_config);

  const struct gfx_shader* ps;
  const uid_table_value* const ps_iter = uid_table_find(&m_ps_cache.shader_map, &ps_uid);
  if (ps_iter && !ps_iter->pending)
    ps = ShaderOf(ps_iter);
  else
    ps = InsertPixelShader(ps_uid, CompilePixelShader(ps_uid));

  if (!vs || !ps)
    return false;

  const struct gfx_shader* gs = nullptr;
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
                             config.depth_state, config.blending_state, GFX_PIPELINE_GX);
  return true;
}

/* Edits the uid in place, based on driver bugs and other special configurations. */
static void ApplyUberDriverBugs(struct gx_uber_pipeline_uid* out)
{
  static bool s_warned_logic_op;
  if (g_backend_info.bSupportsDynamicVertexLoader)
    out->vertex_format = nullptr;

  // If framebuffer fetch is available, we can emulate logic ops in the fragment shader
  // and don't need the below blend approximation
  if (out->blending_state.logic_op_enable && !g_backend_info.bSupportsLogicOp &&
      !g_backend_info.bSupportsFramebufferFetch)
  {
    if (!s_warned_logic_op && !blending_state_approximation_is_exact(out->blending_state))
    {
      s_warned_logic_op = true;
      WARN_LOG(VIDEO,
               "Approximating logic op with blending, this will produce incorrect rendering.");
    }
    blending_state_approximate_logic_op(&out->blending_state);
  }

  if (g_backend_info.bSupportsFramebufferFetch)
  {
    // Always blend in shader
    const u32 color_update = out->blending_state.color_update;
    const u32 alpha_update = out->blending_state.alpha_update;
    out->blending_state.hex = 0;
    out->blending_state.color_update = color_update;
    out->blending_state.alpha_update = alpha_update;
    out->ps_uid.no_dual_src = true;
  }
  else if (!g_backend_info.bSupportsDualSourceBlend ||
           (driver_has_bug(DRIVER_BUG_BROKEN_DUAL_SOURCE_BLENDING) &&
            !blending_state_requires_dual_src(out->blending_state)))
  {
    out->blending_state.use_dual_src = false;
    out->ps_uid.no_dual_src = true;
  }

  if (video_config_vs_line_point_expand(&g_ActiveConfig))
  {
    // All primitives are expanded to triangles in the vertex shader
    PrimitiveType prim = g_backend_info.bSupportsPrimitiveRestart ? PRIMITIVE_TYPE_TRIANGLE_STRIP :
                                                                    PRIMITIVE_TYPE_TRIANGLES;
    out->rasterization_state.primitive = prim;
    out->gs_uid.primitive_type = static_cast<u32>(prim);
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
                            const struct gx_uber_pipeline_uid& uid,
                            struct gx_uber_pipeline_uid* key, GXDrawState* draw_state)
{
  // copied byte for byte, padding and all, as the key compares
  memcpy(key, &uid, sizeof(*key));
  ApplyUberDriverBugs(key);
  uber_pixel_shader_uid_clear_unused(&key->ps_uid, api_type, &host_config);
  /* Where ubershaders draw only until the specialized pipeline is built, one sized for every
   * texgen (8) draws them all: the pixel shader reads the draw's count from its uniforms. */
  if (g_ActiveConfig.iShaderCompilationMode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS)
  {
    key->vs_uid.num_texgens = 8;
    key->ps_uid.num_texgens = 8;
    key->gs_uid.numTexGens = 8;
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
                          const struct gx_pipeline_uid& uid, struct gx_pipeline_uid* key,
                          GXDrawState* draw_state)
{
  // copied byte for byte, padding and all, as the key compares
  memcpy(key, &uid, sizeof(*key));
  if (!DrawStateSet())
    return;
  gx_pipeline_uid_apply_driver_bugs(key);
  pixel_shader_uid_clear_unused(&key->ps_uid, api_type, &host_config);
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
static void GXPipelineBuildUid(const struct gx_pipeline_uid& key, struct gx_pipeline_uid* uid)
{
  memcpy(uid, &key, sizeof(*uid));
  if (!DrawStateSet())
    gx_pipeline_uid_apply_driver_bugs(uid);
}

bool ShaderCache::GetGXPipelineConfig(const struct gx_uber_pipeline_uid& config,
                                      struct gfx_pipeline_config* out)
{
  const struct gfx_shader* vs;
  const uid_table_value* const vs_iter = uid_table_find(&m_uber_vs_cache.shader_map, &config.vs_uid);
  if (vs_iter && !vs_iter->pending)
    vs = ShaderOf(vs_iter);
  else
    vs = InsertVertexUberShader(config.vs_uid, CompileVertexUberShader(config.vs_uid));

  const struct gfx_shader* ps;
  const uid_table_value* const ps_iter =
      uid_table_find(&m_uber_ps_cache.shader_map, &config.ps_uid);
  if (ps_iter && !ps_iter->pending)
    ps = ShaderOf(ps_iter);
  else
    ps = InsertPixelUberShader(config.ps_uid, CompilePixelUberShader(config.ps_uid));

  if (!vs || !ps)
    return false;

  const struct gfx_shader* gs = nullptr;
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
                             config.depth_state, config.blending_state, GFX_PIPELINE_GX_UBER);
  return true;
}

const struct gfx_pipeline* ShaderCache::InsertGXPipeline(const struct gx_pipeline_uid& config,
                                                         struct gfx_pipeline* pipeline)
{
  uid_table_value* const entry = uid_table_get(&m_gx_pipeline_cache, &config);
  if (!entry)
  {
    gfx_pipeline_delete(pipeline);
    return nullptr;
  }
  entry->pending = 0;
  if (pipeline && entry->object)
  {
    gfx_pipeline_delete(pipeline);
    pipeline = nullptr;
  }
  if (pipeline)
  {
    entry->object = pipeline;

    if (g_ActiveConfig.bShaderCache)
    {
      /* its data is there to read once the driver is done with it */
      if (gfx_pipeline_is_building(PipelineOf(entry)))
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

void ShaderCache::WriteGXPipelineCacheData(const struct gx_pipeline_uid& config,
                                           const struct gfx_pipeline* pipeline)
{
  const size_t size =
      gfx_pipeline_write_cache_data(pipeline, ReserveCacheData, &m_gx_pipeline_disk_cache);
  if (size)
  {
    struct gx_pipeline_uid_serialized disk_uid;
    SerializePipelineUid(config, disk_uid);
    disk_cache_append_end(&m_gx_pipeline_disk_cache, &disk_uid, static_cast<u32>(size));
  }
}

const struct gfx_pipeline*
ShaderCache::InsertGXUberPipeline(const struct gx_uber_pipeline_uid& config,
                                  struct gfx_pipeline* pipeline)
{
  uid_table_value* const entry = uid_table_get(&m_gx_uber_pipeline_cache, &config);
  if (!entry)
  {
    gfx_pipeline_delete(pipeline);
    return nullptr;
  }
  entry->pending = 0;
  if (pipeline && entry->object)
  {
    gfx_pipeline_delete(pipeline);
    pipeline = nullptr;
  }
  if (pipeline)
  {
    entry->object = pipeline;

    if (g_ActiveConfig.bShaderCache)
    {
      const size_t size = gfx_pipeline_write_cache_data(PipelineOf(entry), ReserveCacheData,
                                                        &m_gx_uber_pipeline_disk_cache);
      if (size)
      {
        struct gx_uber_pipeline_uid_serialized disk_uid;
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
      const size_t uid_count = static_cast<size_t>(file_size - CACHE_HEADER_SIZE) /
                               sizeof(struct gx_pipeline_uid_serialized);
      const size_t expected_size =
          uid_count * sizeof(struct gx_pipeline_uid_serialized) + CACHE_HEADER_SIZE;
      uid_file_valid = file_size == expected_size;
      if (uid_file_valid)
      {
        for (size_t i = 0; i < uid_count; i++)
        {
          struct gx_pipeline_uid_serialized serialized_uid;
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
      rfile_write(m_gx_pipeline_uid_cache_file, &CACHE_FILE_MAGIC, sizeof(CACHE_FILE_MAGIC));
      const u32 version = GX_PIPELINE_UID_VERSION;
      rfile_write(m_gx_pipeline_uid_cache_file, &version, sizeof(version));

      // Write any current UIDs out to the file.
      // This way, if we load a UID cache where the data was incomplete (e.g. Dolphin crashed),
      // we don't lose the existing UIDs which were previously at the beginning.
      /* keys without the state set per draw are no uids to write */
      size_t cursor = 0;
      const void* key;
      while (!DrawStateSet() && uid_table_next(&m_gx_pipeline_cache, &cursor, &key))
        AppendGXPipelineUID(*static_cast<const struct gx_pipeline_uid*>(key));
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
                   m_pending_gx_pipeline_uids.count * sizeof(struct gx_pipeline_uid_serialized)))
  {
    WARN_LOG(VIDEO, "Writing pipeline UIDs to cache failed.");
  }
  uid_array_clear(&m_pending_gx_pipeline_uids);
  if (m_gx_uber_pipeline_uid_cache_file && m_pending_gx_uber_pipeline_uids.count &&
      !rfile_write(
          m_gx_uber_pipeline_uid_cache_file, uid_array_at(&m_pending_gx_uber_pipeline_uids, 0),
          m_pending_gx_uber_pipeline_uids.count * sizeof(struct gx_uber_pipeline_uid_serialized)))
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
      const u64 count = (file_size - header_size) / sizeof(struct gx_uber_pipeline_uid_serialized);
      u64 i;

      valid = file_size == count * sizeof(struct gx_uber_pipeline_uid_serialized) + header_size;
      for (i = 0; valid && i < count; i++)
      {
        struct gx_uber_pipeline_uid_serialized serialized_uid;
        struct gx_uber_pipeline_uid real_uid;
        if (!rfile_read(file, &serialized_uid, sizeof(serialized_uid)))
        {
          valid = false;
          break;
        }
        UnserializePipelineUid(serialized_uid, real_uid);
        /* known, not built: built with the ubershaders before the game
         * starts */
        {
          struct gx_uber_pipeline_uid key;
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
    const u32 version = GX_PIPELINE_UID_VERSION;
    rfile_write(file, &version, sizeof(version));
  }
  m_gx_uber_pipeline_uid_cache_file = file;
  /* what a session adds is written when the cache closes: room enough
   * that adding is no allocation in the middle of a game */
  uid_array_reserve(&m_pending_gx_uber_pipeline_uids, 1024);
  uid_array_reserve(&m_pending_gx_pipeline_uids, 1024);
  uid_array_reserve(&m_unwritten_gx_pipelines, 256);
}

void ShaderCache::AppendGXUberPipelineUID(const struct gx_uber_pipeline_uid& config)
{
  struct gx_uber_pipeline_uid_serialized disk_uid;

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
      QueueUberPipelineCompile(*static_cast<const struct gx_uber_pipeline_uid*>(key),
                               COMPILE_PRIORITY_UBERSHADER_PIPELINE);
  }
}

void ShaderCache::AddSerializedGXPipelineUID(const struct gx_pipeline_uid_serialized& uid)
{
  struct gx_pipeline_uid real_uid;
  struct gx_pipeline_uid key;
  UnserializePipelineUid(uid, real_uid);
  GXPipelineKey(m_api_type, m_host_config, real_uid, &key, nullptr);

  // Flagged as empty with a null pipeline object, for later compilation, if it is new.
  uid_table_get(&m_gx_pipeline_cache, &key);
}

void ShaderCache::AppendGXPipelineUID(const struct gx_pipeline_uid& config)
{
  if (!m_gx_pipeline_uid_cache_file)
    return;

  struct gx_pipeline_uid_serialized disk_uid;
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
    const struct gx_pipeline_uid& uid = item->Uid<struct gx_pipeline_uid>();
    struct gx_pipeline_uid actual_uid;
    GXPipelineBuildUid(uid, &actual_uid);
    bool ready = true;

    const uid_table_value* const vs_it = uid_table_find(&m_vs_cache.shader_map, &actual_uid.vs_uid);
    ready &= vs_it && !vs_it->pending;
    if (!vs_it)
      QueueVertexShaderCompile(actual_uid.vs_uid, priority);

    struct pixel_shader_uid_data ps_uid = actual_uid.ps_uid;
    pixel_shader_uid_clear_unused(&ps_uid, m_api_type, &m_host_config);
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
    const struct gx_uber_pipeline_uid& uid = item->Uid<struct gx_uber_pipeline_uid>();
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
    item->result = cache->CompileVertexShader(item->Uid<struct vertex_shader_uid_data>());
    break;
  case WORK_VERTEX_UBER_SHADER:
    item->result = cache->CompileVertexUberShader(item->Uid<struct vertex_ubershader_uid_data>());
    break;
  case WORK_PIXEL_SHADER:
    item->result = cache->CompilePixelShader(item->Uid<struct pixel_shader_uid_data>());
    break;
  case WORK_PIXEL_UBER_SHADER:
    item->result = cache->CompilePixelUberShader(item->Uid<struct pixel_ubershader_uid_data>());
    break;
  case WORK_EFB_COPY_TO_VRAM_PIPELINE:
    item->result = cache->CompileEFBCopyToVRAMPipeline(&item->Uid<EFBCopyFormat>());
    break;
  case WORK_EFB_COPY_TO_RAM_PIPELINE:
    item->result = cache->CompileEFBCopyToRAMPipeline(item->Uid<EFBCopyFormat>());
    break;
  default:
    if (item->has_config)
      item->result = gfx_create_pipeline(&item->config, nullptr, 0);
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
    cache->InsertVertexShader(item->Uid<struct vertex_shader_uid_data>(),
                              static_cast<struct gfx_shader*>(result));
    break;
  case WORK_VERTEX_UBER_SHADER:
    cache->InsertVertexUberShader(item->Uid<struct vertex_ubershader_uid_data>(),
                                  static_cast<struct gfx_shader*>(result));
    break;
  case WORK_PIXEL_SHADER:
    cache->InsertPixelShader(item->Uid<struct pixel_shader_uid_data>(),
                             static_cast<struct gfx_shader*>(result));
    break;
  case WORK_PIXEL_UBER_SHADER:
    cache->InsertPixelUberShader(item->Uid<struct pixel_ubershader_uid_data>(),
                                 static_cast<struct gfx_shader*>(result));
    break;
  case WORK_PIPELINE:
    if (!item->stages_ready)
    {
      // Queued again for next frame.
      cache->QueueWork(item);
      return;
    }
    cache->InsertGXPipeline(item->Uid<struct gx_pipeline_uid>(),
                            static_cast<struct gfx_pipeline*>(result));
    break;
  case WORK_UBER_PIPELINE:
    if (!item->stages_ready)
    {
      cache->QueueWork(item);
      return;
    }
    cache->InsertGXUberPipeline(item->Uid<struct gx_uber_pipeline_uid>(),
                                static_cast<struct gfx_pipeline*>(result));
    break;
  case WORK_EFB_COPY_TO_VRAM_PIPELINE:
    /* one that failed leaves the one for every format drawing */
    cache->m_efb_copy_format_pipelines[static_cast<u32>(item->Uid<EFBCopyFormat>()) & 15] =
        static_cast<struct gfx_pipeline*>(result);
    break;
  case WORK_EFB_COPY_TO_RAM_PIPELINE:
  {
    /* a copy may have built it first, on the spot */
    struct gfx_pipeline** const slot =
        &cache->m_efb_copy_to_ram_pipelines[static_cast<u32>(item->Uid<EFBCopyFormat>()) & 15];
    if (*slot)
      gfx_pipeline_delete(static_cast<struct gfx_pipeline*>(result));
    else
      *slot = static_cast<struct gfx_pipeline*>(result);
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
      gfx_pipeline_delete(static_cast<struct gfx_pipeline*>(item->result));
    else
      gfx_shader_delete(static_cast<struct gfx_shader*>(item->result));
    item->result = nullptr;
  }
  item->cache->ReleaseWork(item);
}

void ShaderCache::QueueVertexShaderCompile(const struct vertex_shader_uid_data& uid, u32 priority)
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

void ShaderCache::QueueVertexUberShaderCompile(const struct vertex_ubershader_uid_data& uid,
                                               u32 priority)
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

void ShaderCache::QueuePixelShaderCompile(const struct pixel_shader_uid_data& uid, u32 priority)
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

void ShaderCache::QueuePixelUberShaderCompile(const struct pixel_ubershader_uid_data& uid,
                                              u32 priority)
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
bool ShaderCache::QueuePipelineCompile(const struct gx_pipeline_uid& uid, u32 priority)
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

void ShaderCache::QueueUberPipelineCompile(const struct gx_uber_pipeline_uid& uid, u32 priority)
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
  struct gfx_vertex_decl dummy_vertex_decl = {};
  dummy_vertex_decl.position.components = 4;
  dummy_vertex_decl.position.type = COMPONENT_FORMAT_FLOAT;
  dummy_vertex_decl.position.enable = true;
  dummy_vertex_decl.stride = sizeof(float) * 4;
  struct gfx_vertex_format* dummy_vertex_format =
      VertexLoaderManager::GetUberVertexFormat(dummy_vertex_decl);
  auto QueueDummyPipeline = [&](const struct vertex_ubershader_uid_data& vs_uid,
                                const struct geometry_shader_uid_data& gs_uid,
                                const struct pixel_ubershader_uid_data& ps_uid,
                                const BlendingState& blend) {
    struct gx_uber_pipeline_uid config;
    memset(&config, 0, sizeof(config));
    config.vertex_format = dummy_vertex_format;
    config.vs_uid = vs_uid;
    config.gs_uid = gs_uid;
    config.ps_uid = ps_uid;
    config.rasterization_state =
        rasterization_state_cull_back(static_cast<PrimitiveType>(gs_uid.primitive_type));
    config.depth_state = depth_state_no_test();
    config.blending_state = blend;
    if (ps_uid.uint_output)
    {
      // uint_output is only ever enabled when logic ops are enabled.
      config.blending_state.logic_op_enable = true;
      config.blending_state.logic_mode = LOGIC_OP_AND;
    }

    // an empty entry, compiled afterwards, if it is new
    struct gx_uber_pipeline_uid key;
    UberPipelineKey(m_api_type, m_host_config, config, &key, nullptr);
    uid_table_get(&m_gx_uber_pipeline_cache, &key);
  };

  // Populate the pipeline configs with empty entries, these will be compiled afterwards.
  struct vertex_ubershader_uid_data vuids[VERTEX_UBERSHADER_UIDS];
  struct pixel_ubershader_uid_data puids[PIXEL_UBERSHADER_UIDS];
  struct geometry_shader_uid_data guids[GEOMETRY_SHADER_UIDS];
  memset(vuids, 0, sizeof(vuids));
  memset(puids, 0, sizeof(puids));
  memset(guids, 0, sizeof(guids));
  const u32 num_vuids = uber_vertex_shader_uids(&vuids[0]);
  const u32 num_puids = uber_pixel_shader_uids(&puids[0]);
  const u32 num_guids = geometry_shader_uids(&guids[0]);
  for (u32 v = 0; v < num_vuids; v++)
  {
    const struct vertex_ubershader_uid_data& vuid = vuids[v];
    for (u32 p = 0; p < num_puids; p++)
    {
      // UIDs must have compatible texgens, a mismatching combination will never be queried.
      if (vuid.num_texgens != puids[p].num_texgens)
        continue;

      struct pixel_ubershader_uid_data cleared_puid = puids[p];
      uber_pixel_shader_uid_clear_unused(&cleared_puid, m_api_type, &m_host_config);
      for (u32 g = 0; g < num_guids; g++)
      {
        const struct geometry_shader_uid_data& guid = guids[g];
        if (guid.numTexGens != vuid.num_texgens ||
            (!geometry_shader_is_passthrough(&guid) && !m_host_config.backend_geometry_shaders))
        {
          continue;
        }
        BlendingState blend = blending_state_no_blend();
        QueueDummyPipeline(vuid, guid, cleared_puid, blend);
        /* a logic op draws with dual-source output still asked for, as
         * blending_state_from_bp leaves it */
        if (cleared_puid.uint_output && !cleared_puid.no_dual_src)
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
          if (!cleared_puid.no_dual_src && !cleared_puid.uint_output)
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

struct gfx_pipeline* ShaderCache::CompileEFBCopyToVRAMPipeline(const EFBCopyFormat* format) const
{
  struct gfx_shader* const shader = gfx_create_shader_from_build(
      GFX_STAGE_PIXEL, efb_copy_pixel_shader_build, format, "EFB copy to VRAM pixel shader");
  struct gfx_pipeline_config config = {};
  if (!shader)
    return nullptr;
  config.vertex_format = nullptr;
  config.vertex_shader = m_efb_copy_vertex_shader;
  config.geometry_shader =
      UseGeometryShaderForEFBCopies() ? m_texcoord_geometry_shader : nullptr;
  config.pixel_shader = shader;
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = framebuffer_state_rgba8().hex;
  config.usage = GFX_PIPELINE_UTILITY;
  return PipelineOnce(config, shader);
}

const struct gfx_pipeline* ShaderCache::GetEFBCopyToVRAMPipeline(EFBCopyFormat format)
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

struct gfx_pipeline* ShaderCache::CompileEFBCopyToRAMPipeline(EFBCopyFormat format) const
{
  const efb_encoding_args args = {format, m_api_type};
  struct gfx_shader* const shader = gfx_create_shader_from_build(
      GFX_STAGE_PIXEL, efb_encoding_shader_build, &args, "EFB copy to RAM pixel shader");
  struct gfx_pipeline_config config = {};
  if (!shader)
    return nullptr;
  config.vertex_shader = m_screen_quad_vertex_shader;
  config.pixel_shader = shader;
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = framebuffer_state_color(GFX_TEXFMT_BGRA8).hex;
  config.usage = GFX_PIPELINE_UTILITY;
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

const struct gfx_pipeline* ShaderCache::GetEFBCopyToRAMPipeline(EFBCopyFormat format)
{
  struct gfx_pipeline** const slot = &m_efb_copy_to_ram_pipelines[static_cast<u32>(format) & 15];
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
  m_screen_quad_vertex_shader = gfx_create_shader_from_build(
      GFX_STAGE_VERTEX, fb_screen_quad_vertex_build, nullptr, "Screen quad vertex shader");
  m_texture_copy_vertex_shader = gfx_create_shader_from_build(
      GFX_STAGE_VERTEX, fb_texture_copy_vertex_build, nullptr, "Texture copy vertex shader");
  m_efb_copy_vertex_shader = gfx_create_shader_from_build(
      GFX_STAGE_VERTEX, efb_copy_vertex_shader_build, nullptr, "EFB copy vertex shader");
  if (!m_screen_quad_vertex_shader || !m_texture_copy_vertex_shader || !m_efb_copy_vertex_shader)
    return false;

  if (UseGeometryShaderForEFBCopies())
  {
    m_texcoord_geometry_shader =
        gfx_create_shader_from_build(GFX_STAGE_GEOMETRY, fb_passthrough_geometry_build,
                                     texcoord_varyings, "Texcoord passthrough geometry shader");
    m_color_geometry_shader =
        gfx_create_shader_from_build(GFX_STAGE_GEOMETRY, fb_passthrough_geometry_build,
                                     color_varyings, "Color passthrough geometry shader");
    if (!m_texcoord_geometry_shader || !m_color_geometry_shader)
      return false;
  }

  m_texture_copy_pixel_shader = gfx_create_shader_from_build(
      GFX_STAGE_PIXEL, fb_texture_copy_pixel_build, nullptr, "Texture copy pixel shader");
  m_color_pixel_shader = gfx_create_shader_from_build(GFX_STAGE_PIXEL, fb_color_pixel_build,
                                                      nullptr, "Color pixel shader");
  if (!m_texture_copy_pixel_shader || !m_color_pixel_shader)
    return false;

  struct gfx_pipeline_config config;
  config.vertex_format = nullptr;
  config.vertex_shader = m_texture_copy_vertex_shader;
  config.geometry_shader = nullptr;
  config.pixel_shader = m_texture_copy_pixel_shader;
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = framebuffer_state_rgba8().hex;
  config.usage = GFX_PIPELINE_UTILITY;
  m_copy_rgba8_pipeline = gfx_create_pipeline(&config, nullptr, 0);
  if (!m_copy_rgba8_pipeline)
    return false;

  m_efb_copy_to_vram_pipeline = CompileEFBCopyToVRAMPipeline(nullptr);
  if (!m_efb_copy_to_vram_pipeline)
    return false;

  if (UseGeometryShaderForEFBCopies())
  {
    config.geometry_shader = m_texcoord_geometry_shader;
    m_rgba8_stereo_copy_pipeline = gfx_create_pipeline(&config, nullptr, 0);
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
      shader_text text;
      shader_text_init(&text, SHADER_TEXT_FIRST_CAP);
      palette_shader_text(&text, format, m_api_type);
      struct gfx_shader* const shader =
          gfx_create_shader_from_source(GFX_STAGE_PIXEL, &text, "Palette conversion pixel shader");
      shader_text_free(&text);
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

const struct gfx_pipeline* ShaderCache::GetPaletteConversionPipeline(TLUTFormat format)
{
  ASSERT(static_cast<size_t>(format) < NUM_PALETTE_CONVERSION_SHADERS);
  return m_palette_conversion_pipelines[static_cast<size_t>(format)];
}

/* Builds and keeps the pipeline reinterpreting from_format as to_format, or that there is none. */
const struct gfx_pipeline* ShaderCache::BuildTextureReinterpretPipeline(TextureFormat from_format,
                                                                        TextureFormat to_format)
{
  const u32 key[2] = {static_cast<u32>(from_format), static_cast<u32>(to_format)};
  const TextureFormat formats[2] = {from_format, to_format};
  struct gfx_shader* const shader = gfx_create_shader_from_build(
      GFX_STAGE_PIXEL, fb_texture_reinterpret_build, formats, "Texture reinterpret pixel shader");
  struct gfx_pipeline_config config;

  if (!shader)
    return KeepPipeline(&m_texture_reinterpret_pipelines, key, nullptr);

  config.vertex_format = nullptr;
  config.vertex_shader = m_screen_quad_vertex_shader;
  config.geometry_shader = nullptr;
  config.pixel_shader = shader;
  config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
  config.depth = depth_state_no_test().hex;
  config.blending = blending_state_no_blend().hex;
  config.framebuffer = framebuffer_state_rgba8().hex;
  config.usage = GFX_PIPELINE_UTILITY;
  return KeepPipeline(&m_texture_reinterpret_pipelines, key, PipelineOnce(config, shader));
}

const struct gfx_pipeline* ShaderCache::GetTextureReinterpretPipeline(TextureFormat from_format,
                                                                      TextureFormat to_format)
{
  const u32 key[2] = {static_cast<u32>(from_format), static_cast<u32>(to_format)};
  const uid_table_value* found = uid_table_find(&m_texture_reinterpret_pipelines, key);
  if (found)
    return PipelineOf(found);
  /* every pair there is was built with the shared pipelines: this one is not one */
  STUTTER_MARK(t);
  const struct gfx_pipeline* const kept = BuildTextureReinterpretPipeline(from_format, to_format);
  STUTTER_SINCE(STUTTER_DRAW_REINTERPRET, t);
  return kept;
}

/* Builds and keeps the shader decoding format, with its palette's format, or that there is none. */
const struct gfx_shader* ShaderCache::BuildTextureDecodingShader(TextureFormat format,
                                                                 const TLUTFormat* palette_format)
{
  const u32 key[2] = {static_cast<u32>(format),
                      static_cast<u32>(palette_format ? *palette_format : TLUT_FORMAT_IA8)};
  uid_table_value* const value = uid_table_get(&m_texture_decoding_shaders, key);
  if (!value)
    return nullptr;

  shader_text text;
  shader_text_init(&text, SHADER_TEXT_FIRST_CAP);
  if (decoding_shader_text(&text, format, palette_format))
    value->object =
        gfx_create_shader_from_source(GFX_STAGE_COMPUTE, &text, "Texture decoding compute shader");
  shader_text_free(&text);
  return ShaderOf(value);
}

const struct gfx_shader* ShaderCache::GetTextureDecodingShader(TextureFormat format,
                                                               const TLUTFormat* palette_format)
{
  const u32 key[2] = {static_cast<u32>(format),
                      static_cast<u32>(palette_format ? *palette_format : TLUT_FORMAT_IA8)};
  const uid_table_value* found = uid_table_find(&m_texture_decoding_shaders, key);
  if (found)
    return ShaderOf(found);
  /* with GPU texture decoding, every one there is was built with the shared pipelines */
  STUTTER_MARK(t);
  const struct gfx_shader* const kept = BuildTextureDecodingShader(format, palette_format);
  STUTTER_SINCE(STUTTER_DRAW_DECODE, t);
  return kept;
}

/* Every texture reinterpretation there is (texture_format_can_reinterpret), and with GPU texture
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
      if (i != j && texture_format_can_reinterpret(reinterpretable[i], reinterpretable[j]))
        BuildTextureReinterpretPipeline(reinterpretable[i], reinterpretable[j]);
    }
  }

  if (!video_config_gpu_texture_decoding(&g_ActiveConfig))
    return;
  for (i = 0; i < sizeof(decodable) / sizeof(decodable[0]); i++)
  {
    const decoding_shader_info* const info = decoding_shader_find(decodable[i]);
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

/* For C (VideoCommon/VideoC.h) */
const struct gfx_shader* shader_cache_screen_quad_vertex_shader(void)
{
  return g_shader_cache->GetScreenQuadVertexShader();
}

const struct gfx_shader* shader_cache_texture_copy_vertex_shader(void)
{
  return g_shader_cache->GetTextureCopyVertexShader();
}

const struct gfx_shader* shader_cache_texture_copy_pixel_shader(void)
{
  return g_shader_cache->GetTextureCopyPixelShader();
}

const struct gfx_shader* shader_cache_color_pixel_shader(void)
{
  return g_shader_cache->GetColorPixelShader();
}

const struct gfx_shader* shader_cache_texcoord_geometry_shader(void)
{
  return g_shader_cache->GetTexcoordGeometryShader();
}

const struct gfx_shader* shader_cache_color_geometry_shader(void)
{
  return g_shader_cache->GetColorGeometryShader();
}

const struct gfx_pipeline* shader_cache_copy_rgba8_pipeline(bool stereo)
{
  return stereo ? g_shader_cache->GetRGBA8StereoCopyPipeline() :
                  g_shader_cache->GetRGBA8CopyPipeline();
}

const struct gfx_pipeline* shader_cache_efb_copy_to_vram_pipeline(EFBCopyFormat format)
{
  return g_shader_cache->GetEFBCopyToVRAMPipeline(format);
}

const struct gfx_pipeline* shader_cache_efb_copy_to_ram_pipeline(EFBCopyFormat format)
{
  return g_shader_cache->GetEFBCopyToRAMPipeline(format);
}

const struct gfx_pipeline* shader_cache_palette_conversion_pipeline(TLUTFormat format)
{
  return g_shader_cache->GetPaletteConversionPipeline(format);
}

const struct gfx_pipeline* shader_cache_texture_reinterpret_pipeline(TextureFormat from,
                                                                     TextureFormat to)
{
  return g_shader_cache->GetTextureReinterpretPipeline(from, to);
}

const struct gfx_shader* shader_cache_texture_decoding_shader(TextureFormat format,
                                                              const TLUTFormat* palette_format)
{
  return g_shader_cache->GetTextureDecodingShader(format, palette_format);
}
