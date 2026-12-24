// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "VideoCommon/CPUCull.h"
#include "VideoCommon/DataReader.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/VideoEvents.h"

class DataReader;
typedef struct geometry_shader_manager geometry_shader_manager_t;
class NativeVertexFormat;
typedef struct pixel_shader_manager pixel_shader_manager_t;
struct pointer_wrap;
struct PortableVertexDeclaration;

struct Slope
{
  float dfdx;
  float dfdy;
  float f0;
  bool dirty;
};

// View format of the input data to the texture decoding shader.
enum TexelBufferFormat : u32
{
  TEXEL_BUFFER_FORMAT_R8_UINT,
  TEXEL_BUFFER_FORMAT_R16_UINT,
  TEXEL_BUFFER_FORMAT_RGBA8_UINT,
  TEXEL_BUFFER_FORMAT_R32G32_UINT,
  NUM_TEXEL_BUFFER_FORMATS
};

namespace OpcodeDecoder
{
enum class Primitive : u8;
}

class VertexManagerBase
{
private:
  // 3 pos
  static constexpr u32 SMALLEST_POSSIBLE_VERTEX = sizeof(float) * 3;
  // 3 pos, 3*3 normal, 2*u32 color, 8*4 tex, 1 posMat
  static constexpr u32 LARGEST_POSSIBLE_VERTEX = sizeof(float) * 45 + sizeof(u32) * 2;

  static constexpr u32 MAX_PRIMITIVES_PER_COMMAND = 65535;

  // Used for 16:9 anamorphic widescreen heuristic.
  struct FlushStatistics
  {
    struct ProjectionCounts
    {
      size_t normal_vertex_count;
      size_t anamorphic_vertex_count;
    };

    ProjectionCounts perspective;
    ProjectionCounts orthographic;
  };

public:
  // Both sizes are the next power of two up from what they have to hold.
  static constexpr u32 MAXVBUFFERSIZE = 1u << 24;
  static_assert(MAX_PRIMITIVES_PER_COMMAND * LARGEST_POSSIBLE_VERTEX > MAXVBUFFERSIZE / 2 &&
                MAX_PRIMITIVES_PER_COMMAND * LARGEST_POSSIBLE_VERTEX <= MAXVBUFFERSIZE);

  // We may convert triangle-fans to triangle-lists, almost 3x as many indices.
  static constexpr u32 MAXIBUFFERSIZE = 1u << 18;
  static_assert(MAX_PRIMITIVES_PER_COMMAND * 3 > MAXIBUFFERSIZE / 2 &&
                MAX_PRIMITIVES_PER_COMMAND * 3 <= MAXIBUFFERSIZE);

  // Streaming buffer sizes.
  // Texel buffer will fit the maximum size of an encoded GX texture. 1024x1024, RGBA8 = 4MB.
  static constexpr u32 VERTEX_STREAM_BUFFER_SIZE = 48 * 1024 * 1024;
  static constexpr u32 INDEX_STREAM_BUFFER_SIZE = 8 * 1024 * 1024;
  static constexpr u32 UNIFORM_STREAM_BUFFER_SIZE = 64 * 1024 * 1024;
  static constexpr u32 TEXEL_STREAM_BUFFER_SIZE = 16 * 1024 * 1024;

  VertexManagerBase();
  ~VertexManagerBase();

  bool Initialize();

  PrimitiveType GetCurrentPrimitiveType() const { return m_current_primitive_type; }
  void AddIndices(OpcodeDecoder::Primitive primitive, u32 num_vertices);
  bool AreAllVerticesCulled(VertexLoaderBase* loader, OpcodeDecoder::Primitive primitive,
                            const u8* src, u32 count);
  DataReader PrepareForAdditionalData(OpcodeDecoder::Primitive primitive, u32 count, u32 stride,
                                      bool cullall);
  /// Switch cullall off after a call to PrepareForAdditionalData with cullall true
  /// Expects that you will add a nonzero number of primitives before the next flush
  /// Returns whether cullall was changed (false if cullall was already off)
  DataReader DisableCullAll(u32 stride);
  void FlushData(u32 count, u32 stride);

  void Flush();
  bool HasSendableVertices() const { return !m_is_flushed && !m_cull_all; }

  void DoState(struct pointer_wrap* p);

  FlushStatistics ResetFlushAspectRatioCount();

  // State setters, called from register update functions.
  void SetRasterizationStateChanged() { m_rasterization_state_changed = true; }
  void SetDepthStateChanged() { m_depth_state_changed = true; }
  void SetBlendingStateChanged() { m_blending_state_changed = true; }
  void InvalidatePipelineObject()
  {
    m_current_pipeline_object = nullptr;
    m_pipeline_config_changed = true;
  }

  // Utility pipeline drawing (e.g. EFB copies, post-processing, UI).
  void UploadUtilityUniforms(const void* uniforms, u32 uniforms_size);
  void UploadUtilityVertices(const void* vertices, u32 vertex_stride, u32 num_vertices,
                             const u16* indices, u32 num_indices, u32* out_base_vertex,
                             u32* out_base_index);

  // Determine how many bytes there are in each element of the texel buffer.
  // Needed for alignment and stride calculations.
  static u32 GetTexelBufferElementSize(TexelBufferFormat buffer_format);

  // Texel buffer, used for palette conversion.
  bool UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                         u32* out_offset);
  // Whether an upload with no room in the texel buffer waits for the GPU to make some, or
  // fails: off around the upload of a texture to decode, which the CPU decodes instead.
  void SetTexelUploadWaits(bool waits) { m_texel_upload_waits = waits; }
  bool TexelUploadWaits() const { return m_texel_upload_waits; }

  // The second set of parameters uploads a second blob in the same buffer, used for GPU texture
  // decoding for palette textures, as both the texture data and palette must be uploaded.
  bool UploadTexelBuffer(const void* data, u32 data_size, TexelBufferFormat format,
                         u32* out_offset, const void* palette_data, u32 palette_size,
                         TexelBufferFormat palette_format, u32* out_palette_offset);

  // Call if active config changes
  void OnConfigChange();

  // CPU access tracking - call after a draw call is made.
  void OnDraw();

  // Call after CPU access is requested.
  void OnCPUEFBAccess();

  // Call after an EFB copy to RAM. If true, the current command buffer should be executed.
  void OnEFBCopyToRAM();

  // Call at the end of a frame.
  void OnEndFrame();

protected:
  /* what a backend's own buffers set (VideoCommon/GfxBackend.h) */
  friend void ::gfx_vertex_manager_set_buffer(struct gfx_vertex_manager* self, uint8_t* base,
                                              uint8_t* cur, uint8_t* end, uint16_t* indices);
  friend void ::gfx_vertex_manager_invalidate_constants(void);
  bool m_texel_upload_waits = true;
  // When utility uniforms are used, the GX uniforms need to be re-written afterwards.
  static void InvalidateConstants();

  // Prepares the buffer for the next batch of vertices.
  void ResetBuffer(u32 vertex_stride);

  // Commits/uploads the current batch of vertices.
  void CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices, u32* out_base_vertex,
                    u32* out_base_index);

  // Uploads uniform buffers for GX draws.
  void UploadUniforms();

  // Issues the draw call for the current batch in the backend.
  void DrawCurrentBatch(u32 base_index, u32 num_indices, u32 base_vertex);

public:
  /* What a backend does not do itself (the backend interface's defaults),
   * and what it calls on to. */
  bool BaseInitialize();
  DataReader BasePrepareForAdditionalData(OpcodeDecoder::Primitive primitive, u32 count,
                                          u32 stride, bool cullall);
  void BaseResetBuffer(u32 vertex_stride);
  void BaseDrawCurrentBatch(u32 base_index, u32 num_indices, u32 base_vertex);

protected:
  u32 GetRemainingSize() const;
  u32 GetRemainingIndices(OpcodeDecoder::Primitive primitive) const;

  void CalculateZSlope(NativeVertexFormat* format);
  void CalculateNormals(NativeVertexFormat* format);

  u32 UsedTextures() const;

  u8* m_cur_buffer_pointer = nullptr;
  u8* m_base_buffer_pointer = nullptr;
  u8* m_end_buffer_pointer = nullptr;

  // Alternative buffers in CPU memory for primitives we are going to discard: pages the system
  // hands over zeroed, so only what culled batches write is ever touched.
  u8* m_cpu_vertex_buffer = nullptr;
  u16* m_cpu_index_buffer = nullptr;

  Slope m_zslope = {};

  VideoCommon::GXPipelineUid m_current_pipeline_config;
  VideoCommon::GXUberPipelineUid m_current_uber_pipeline_config;
  const AbstractPipeline* m_current_pipeline_object = nullptr;
  // the state of the draws with it, set per draw where the backend sets some of a GX pipeline's
  // state (BackendInfo::uDrawState*Bits)
  VideoCommon::GXDrawState m_current_draw_state = {};
  bool m_current_draw_state_set = false;
  PrimitiveType m_current_primitive_type = PrimitiveType::Points;
  bool m_pipeline_config_changed = true;
  bool m_rasterization_state_changed = true;
  bool m_depth_state_changed = true;
  bool m_blending_state_changed = true;
  bool m_cull_all = false;

  index_generator m_index_generator{};
  CPUCull m_cpu_cull;

private:
  // Minimum number of draws per command buffer when attempting to preempt a readback operation.
  static constexpr u32 MINIMUM_DRAW_CALLS_PER_COMMAND_BUFFER_FOR_READBACK = 10;

  // The draw's motion vector block: the viewport's scale and this frame's jitter, and for a GX
  // pipeline's specialized shaders (gx) the frame before's matrices of the draw it matches
  void UploadMotionVectors(PrimitiveType primitive_type, bool gx);
  void RenderDrawCall(pixel_shader_manager_t& pixel_shader_manager,
                      geometry_shader_manager_t& geometry_shader_manager,
                      PrimitiveType primitive_type, const AbstractPipeline* current_pipeline);
  void UpdatePipelineConfig();
  void UpdatePipelineObject();

  bool m_is_flushed = true;
  FlushStatistics m_flush_statistics = {};

  // CPU access tracking
  u32 m_draw_counter = 0;
  u32 m_last_efb_copy_draw_counter = 0;
  bool m_unflushed_efb_copy = false;
  // draws a CPU EFB access followed this frame, then the draws that kick a command buffer next
  // frame: both rising, so a cursor finds the next kick; past the end a frame stops recording.
  static constexpr u32 MAX_CPU_ACCESSES = 4096;
  static constexpr u32 MAX_COMMAND_BUFFER_KICKS = 4096;
  u32 m_cpu_accesses_this_frame[MAX_CPU_ACCESSES];
  u32 m_num_cpu_accesses = 0;
  u32 m_scheduled_command_buffer_kicks[MAX_COMMAND_BUFFER_KICKS];
  u32 m_num_command_buffer_kicks = 0;
  u32 m_next_command_buffer_kick = 0;
  bool m_allow_background_execution = true;

  u64 m_ticks_elapsed = 0;

  event_hook_t m_frame_end_event = {};
  event_hook_t m_after_present_event = {};
};

/* Deletes a vertex manager as the backend's own class; NULL is let be. */
void VertexManagerBaseDelete(VertexManagerBase* vertex_manager);

extern VertexManagerBase* g_vertex_manager;

/* What it asks of the backend in use (VideoCommon/GfxBackend.h) */

/* DataReader as the backend interface passes it, and back */
inline gfx_data_reader GfxDataReader(DataReader reader)
{
  gfx_data_reader out;
  out.buffer = reader.GetPointer();
  out.end = reader.GetPointer() + reader.size();
  return out;
}

inline DataReader DataReaderFromGfx(const gfx_data_reader& reader)
{
  return DataReader(reader.buffer, reader.end);
}

inline void VertexManagerBase::UploadUniforms()
{
  g_gfx_ops->upload_uniforms(reinterpret_cast<struct gfx_vertex_manager*>(this));
}

inline void VertexManagerBase::CommitBuffer(u32 num_vertices, u32 vertex_stride, u32 num_indices,
                                            u32* out_base_vertex, u32* out_base_index)
{
  g_gfx_ops->commit_buffer(reinterpret_cast<struct gfx_vertex_manager*>(this), num_vertices,
                           vertex_stride, num_indices, out_base_vertex, out_base_index);
}

inline void VertexManagerBase::DrawCurrentBatch(u32 base_index, u32 num_indices, u32 base_vertex)
{
  g_gfx_ops->draw_current_batch(reinterpret_cast<struct gfx_vertex_manager*>(this), base_index,
                                num_indices, base_vertex);
}

inline void VertexManagerBase::ResetBuffer(u32 vertex_stride)
{
  g_gfx_ops->reset_buffer(reinterpret_cast<struct gfx_vertex_manager*>(this), vertex_stride);
}

inline DataReader VertexManagerBase::PrepareForAdditionalData(OpcodeDecoder::Primitive primitive,
                                                              u32 count, u32 stride, bool cullall)
{
  return DataReaderFromGfx(g_gfx_ops->prepare_for_additional_data(
      reinterpret_cast<struct gfx_vertex_manager*>(this), static_cast<uint32_t>(primitive), count,
      stride, cullall));
}

inline void VertexManagerBase::UploadUtilityUniforms(const void* uniforms, u32 uniforms_size)
{
  g_gfx_ops->upload_utility_uniforms(reinterpret_cast<struct gfx_vertex_manager*>(this), uniforms,
                                     uniforms_size);
}

inline bool VertexManagerBase::UploadTexelBuffer(const void* data, u32 data_size,
                                                 TexelBufferFormat format, u32* out_offset)
{
  return g_gfx_ops->upload_texel_buffer(reinterpret_cast<struct gfx_vertex_manager*>(this), data,
                                        data_size, static_cast<uint32_t>(format), out_offset);
}

inline bool VertexManagerBase::UploadTexelBuffer(const void* data, u32 data_size,
                                                 TexelBufferFormat format, u32* out_offset,
                                                 const void* palette_data, u32 palette_size,
                                                 TexelBufferFormat palette_format,
                                                 u32* out_palette_offset)
{
  return g_gfx_ops->upload_texel_buffer_palette(
      reinterpret_cast<struct gfx_vertex_manager*>(this), data, data_size,
      static_cast<uint32_t>(format), out_offset, palette_data, palette_size,
      static_cast<uint32_t>(palette_format), out_palette_offset);
}

inline void VertexManagerBaseDelete(VertexManagerBase* object)
{
  if (!object)
    return;
  g_gfx_ops->vertex_manager_delete(reinterpret_cast<struct gfx_vertex_manager*>(object));
}

inline bool VertexManagerBase::Initialize()
{
  return g_gfx_ops->vertex_manager_initialize(reinterpret_cast<struct gfx_vertex_manager*>(this));
}
