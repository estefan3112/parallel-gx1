// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Metal/MTLObjectCache.h"

#include <cstdlib>
#include <cstring>
#include <iterator>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/retro_eventcount.h>
#include <type_traits>

#include "Common/Assert.h"
#include "Common/AtomicMap.h"
#include "Common/MsgHandler.h"

#include "VideoBackends/Metal/MTLPipeline.h"
#include "VideoBackends/Metal/MTLUtil.h"
#include "VideoBackends/Metal/MTLVertexFormat.h"

#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/VertexShaderGen.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"

MRCOwned<id<MTLDevice>> Metal::g_device;
MRCOwned<id<MTLCommandQueue>> Metal::g_queue;
std::unique_ptr<Metal::ObjectCache> Metal::g_object_cache;

static void SetupDepthStencil(
    MRCOwned<id<MTLDepthStencilState>> (&dss)[Metal::DepthStencilSelector::N_VALUES]);

void Metal::ObjectCache::Initialize(MRCOwned<id<MTLDevice>> device)
{
  g_device = std::move(device);
  g_queue = MRCTransfer([g_device newCommandQueue]);
  g_object_cache = std::unique_ptr<ObjectCache>(new ObjectCache);
}

void Metal::ObjectCache::Shutdown()
{
  g_object_cache.reset();
  g_queue = nullptr;
  g_device = nullptr;
}

// MARK: Depth Stencil State

// clang-format off

static MTLCompareFunction Convert(CompareMode mode)
{
  const bool invert_depth = !g_backend_info.bSupportsReversedDepthRange;
  switch (mode)
  {
  case COMPARE_MODE_NEVER:   return MTLCompareFunctionNever;
  case COMPARE_MODE_LESS:    return invert_depth ? MTLCompareFunctionGreater
                                                 : MTLCompareFunctionLess;
  case COMPARE_MODE_EQUAL:   return MTLCompareFunctionEqual;
  case COMPARE_MODE_LEQUAL:  return invert_depth ? MTLCompareFunctionGreaterEqual
                                                 : MTLCompareFunctionLessEqual;
  case COMPARE_MODE_GREATER: return invert_depth ? MTLCompareFunctionLess
                                                 : MTLCompareFunctionGreater;
  case COMPARE_MODE_NEQUAL:  return MTLCompareFunctionNotEqual;
  case COMPARE_MODE_GEQUAL:  return invert_depth ? MTLCompareFunctionLessEqual
                                                 : MTLCompareFunctionGreaterEqual;
  case COMPARE_MODE_ALWAYS:  return MTLCompareFunctionAlways;
  }
}

static const char* to_string(MTLCompareFunction compare)
{
  switch (compare)
  {
  case MTLCompareFunctionNever:        return "Never";
  case MTLCompareFunctionGreater:      return "Greater";
  case MTLCompareFunctionEqual:        return "Equal";
  case MTLCompareFunctionGreaterEqual: return "GEqual";
  case MTLCompareFunctionLess:         return "Less";
  case MTLCompareFunctionNotEqual:     return "NEqual";
  case MTLCompareFunctionLessEqual:    return "LEqual";
  case MTLCompareFunctionAlways:       return "Always";
  }
}

// clang-format on

static void
SetupDepthStencil(MRCOwned<id<MTLDepthStencilState>> (&dss)[Metal::DepthStencilSelector::N_VALUES])
{
  auto desc = MRCTransfer([MTLDepthStencilDescriptor new]);
  Metal::DepthStencilSelector sel;
  for (size_t i = 0; i < std::size(dss); ++i)
  {
    sel.value = i;
    MTLCompareFunction mcompare = Convert(sel.CompareMode());
    [desc setDepthWriteEnabled:sel.UpdateEnable()];
    [desc setDepthCompareFunction:mcompare];
    [desc setLabel:[NSString stringWithFormat:@"DSS %s%s", to_string(mcompare),
                                              sel.UpdateEnable() ? "+Write" : ""]];
    dss[i] = MRCTransfer([Metal::g_device newDepthStencilStateWithDescriptor:desc]);
  }
}

// MARK: Samplers

// clang-format off

static MTLSamplerMinMagFilter ConvertMinMag(FilterMode filter)
{
  switch (filter)
  {
  case FILTER_MODE_LINEAR: return MTLSamplerMinMagFilterLinear;
  case FILTER_MODE_NEAR:   return MTLSamplerMinMagFilterNearest;
  }
}

static MTLSamplerMipFilter ConvertMip(FilterMode filter)
{
  switch (filter)
  {
  case FILTER_MODE_LINEAR: return MTLSamplerMipFilterLinear;
  case FILTER_MODE_NEAR:   return MTLSamplerMipFilterNearest;
  }
}

static MTLSamplerAddressMode Convert(WrapMode wrap)
{
  switch (wrap)
  {
  case WRAP_MODE_CLAMP:  return MTLSamplerAddressModeClampToEdge;
  case WRAP_MODE_MIRROR: return MTLSamplerAddressModeMirrorRepeat;
  case WRAP_MODE_REPEAT: return MTLSamplerAddressModeRepeat;
  }
}

static const char* to_string(FilterMode filter)
{
  switch (filter)
  {
  case FILTER_MODE_LINEAR: return "Ln";
  case FILTER_MODE_NEAR:   return "Pt";
  }
}
static const char* to_string(WrapMode wrap)
{
  switch (wrap)
  {
  case WRAP_MODE_CLAMP:  return "C";
  case WRAP_MODE_MIRROR: return "M";
  case WRAP_MODE_REPEAT: return "R";
  }
}

// clang-format on

MRCOwned<id<MTLSamplerState>> Metal::ObjectCache::CreateSampler(SamplerSelector sel)
{
  @autoreleasepool
  {
    auto desc = MRCTransfer([MTLSamplerDescriptor new]);
    [desc setMinFilter:ConvertMinMag(sel.MinFilter())];
    [desc setMagFilter:ConvertMinMag(sel.MagFilter())];
    [desc setMipFilter:ConvertMip(sel.MipFilter())];
    [desc setSAddressMode:Convert(sel.WrapU())];
    [desc setTAddressMode:Convert(sel.WrapV())];
    [desc setMaxAnisotropy:1 << sel.AnisotropicFiltering()];
    [desc setLabel:MRCTransfer([[NSString alloc]
                       initWithFormat:@"%s%s%s %s%s%d", to_string(sel.MinFilter()),
                                      to_string(sel.MagFilter()), to_string(sel.MipFilter()),
                                      to_string(sel.WrapU()), to_string(sel.WrapV()),
                                      1 << sel.AnisotropicFiltering()])];
    return MRCTransfer([Metal::g_device newSamplerStateWithDescriptor:desc]);
  }
}

void Metal::ObjectCache::ReloadSamplers()
{
  for (auto& sampler : m_samplers)
    sampler = nullptr;
}

// MARK: Pipelines

static MTLPrimitiveTopologyClass GetClass(PrimitiveType prim)
{
  switch (prim)
  {
  case PRIMITIVE_TYPE_POINTS:
    return MTLPrimitiveTopologyClassPoint;
  case PRIMITIVE_TYPE_LINES:
    return MTLPrimitiveTopologyClassLine;
  case PRIMITIVE_TYPE_TRIANGLES:
  case PRIMITIVE_TYPE_TRIANGLE_STRIP:
    return MTLPrimitiveTopologyClassTriangle;
  }
}

static MTLPrimitiveType Convert(PrimitiveType prim)
{
  // clang-format off
  switch (prim)
  {
  case PRIMITIVE_TYPE_POINTS:        return MTLPrimitiveTypePoint;
  case PRIMITIVE_TYPE_LINES:         return MTLPrimitiveTypeLine;
  case PRIMITIVE_TYPE_TRIANGLES:     return MTLPrimitiveTypeTriangle;
  case PRIMITIVE_TYPE_TRIANGLE_STRIP: return MTLPrimitiveTypeTriangleStrip;
  }
  // clang-format on
}

static MTLCullMode Convert(CullMode cull)
{
  switch (cull)
  {
  case CULL_MODE_NONE:
  case CULL_MODE_ALL:  // Handled by VertexLoaderManager::RunVertices
    return MTLCullModeNone;
  case CULL_MODE_FRONT:
    return MTLCullModeFront;
  case CULL_MODE_BACK:
    return MTLCullModeBack;
  }
}

static MTLBlendFactor Convert(DstBlendFactor factor, bool use_dual_src)
{
  // clang-format off
  switch (factor)
  {
  case DST_BLEND_FACTOR_ZERO:        return MTLBlendFactorZero;
  case DST_BLEND_FACTOR_ONE:         return MTLBlendFactorOne;
  case DST_BLEND_FACTOR_SRC_CLR:      return MTLBlendFactorSourceColor;
  case DST_BLEND_FACTOR_INV_SRC_CLR:   return MTLBlendFactorOneMinusSourceColor;
  case DST_BLEND_FACTOR_SRC_ALPHA:    return use_dual_src ? MTLBlendFactorSource1Alpha
                                                      : MTLBlendFactorSourceAlpha;
  case DST_BLEND_FACTOR_INV_SRC_ALPHA: return use_dual_src ? MTLBlendFactorOneMinusSource1Alpha
                                                      : MTLBlendFactorOneMinusSourceAlpha;
  case DST_BLEND_FACTOR_DST_ALPHA:    return MTLBlendFactorDestinationAlpha;
  case DST_BLEND_FACTOR_INV_DST_ALPHA: return MTLBlendFactorOneMinusDestinationAlpha;
  }
  // clang-format on
}

static MTLBlendFactor Convert(SrcBlendFactor factor, bool use_dual_src)
{
  // clang-format off
  switch (factor)
  {
  case SRC_BLEND_FACTOR_ZERO:        return MTLBlendFactorZero;
  case SRC_BLEND_FACTOR_ONE:         return MTLBlendFactorOne;
  case SRC_BLEND_FACTOR_DST_CLR:      return MTLBlendFactorDestinationColor;
  case SRC_BLEND_FACTOR_INV_DST_CLR:   return MTLBlendFactorOneMinusDestinationColor;
  case SRC_BLEND_FACTOR_SRC_ALPHA:    return use_dual_src ? MTLBlendFactorSource1Alpha
                                                      : MTLBlendFactorSourceAlpha;
  case SRC_BLEND_FACTOR_INV_SRC_ALPHA: return use_dual_src ? MTLBlendFactorOneMinusSource1Alpha
                                                      : MTLBlendFactorOneMinusSourceAlpha;
  case SRC_BLEND_FACTOR_DST_ALPHA:    return MTLBlendFactorDestinationAlpha;
  case SRC_BLEND_FACTOR_INV_DST_ALPHA: return MTLBlendFactorOneMinusDestinationAlpha;
  }
  // clang-format on
}

class Metal::ObjectCache::Internal
{
public:
  using StoredPipeline = std::pair<MRCOwned<id<MTLRenderPipelineState>>, PipelineReflection>;
  /// A pipeline and whether it is there yet: written by the thread that makes it, then only read.
  /// It stays while its shaders do, and whoever asks for it has them.
  struct PipelineEntry
  {
    StoredPipeline pipeline;  // no pipeline state once ready: it couldn't be created
    retro_atomic_int_t ready;
    PipelineEntry() { retro_atomic_int_init(&ready, 0); }
  };
  /// One of a shader's pipelines, on the shader's list
  struct ShaderPipeline
  {
    mpsc_stack_node_t link;  // first: the list's nodes are these
    retro_atomic_ptr_t* slot;
  };
  /// Holds only the things that are actually used in a Metal pipeline
  struct PipelineID
  {
    struct VertexAttribute
    {
      // Just hold the things that might differ while using the same shader
      // (Really only a thing for ubershaders)
      u8 offset : 6;
      u8 components : 2;
      VertexAttribute() = default;
      explicit VertexAttribute(AttributeFormat format)
          : offset(format.offset), components(format.components - 1)
      {
        if (!format.enable)
          offset = 0x3F;  // Set it to something unlikely
      }
    };
    template <size_t N>
    static void CopyAll(VertexAttribute (&output)[N], const AttributeFormat (&input)[N])
    {
      for (size_t i = 0; i < N; ++i)
        output[i] = VertexAttribute(input[i]);
    }
    PipelineID(const AbstractPipelineConfig& cfg)
    {
      memset(this, 0, sizeof(*this));
      if (const NativeVertexFormat* v = cfg.vertex_format)
      {
        const PortableVertexDeclaration& decl = v->GetVertexDeclaration();
        v_stride = v->GetVertexStride();
        v_position = VertexAttribute(decl.position);
        CopyAll(v_normals, decl.normals);
        CopyAll(v_colors, decl.colors);
        CopyAll(v_texcoords, decl.texcoords);
        v_posmtx = VertexAttribute(decl.posmtx);
      }
      vertex_shader = static_cast<const Shader*>(cfg.vertex_shader);
      fragment_shader = static_cast<const Shader*>(cfg.pixel_shader);
      framebuffer.color_texture_format = cfg.framebuffer_state.color_texture_format;
      framebuffer.depth_texture_format = cfg.framebuffer_state.depth_texture_format;
      framebuffer.samples = cfg.framebuffer_state.samples;
      blend.color_update = cfg.blending_state.color_update;
      blend.alpha_update = cfg.blending_state.alpha_update;
      if (cfg.blending_state.blend_enable)
      {
        // clang-format off
        blend.blend_enable = true;
        blend.use_dual_src     = cfg.blending_state.use_dual_src;
        blend.src_factor      = cfg.blending_state.src_factor;
        blend.dst_factor      = cfg.blending_state.dst_factor;
        blend.src_factor_alpha = cfg.blending_state.src_factor_alpha;
        blend.dst_factor_alpha = cfg.blending_state.dst_factor_alpha;
        blend.subtract       = cfg.blending_state.subtract;
        blend.subtract_alpha  = cfg.blending_state.subtract_alpha;
        // clang-format on
      }

      if (cfg.usage != AbstractPipelineUsage::GXUber)
      {
        if (cfg.rasterization_state.primitive == PRIMITIVE_TYPE_POINTS)
          is_points = true;
        else if (cfg.rasterization_state.primitive == PRIMITIVE_TYPE_LINES)
          is_lines = true;
      }
    }
    PipelineID(const PipelineID& other) = delete;
    PipelineID& operator=(const PipelineID& other) = delete;

    u8 v_stride;
    VertexAttribute v_position;
    VertexAttribute v_normals[3];
    VertexAttribute v_colors[2];
    VertexAttribute v_texcoords[8];
    VertexAttribute v_posmtx;
    const Shader* vertex_shader;
    const Shader* fragment_shader;
    union
    {
      BlendingState blend;
      // Throw extras in bits we don't otherwise use
      struct
      {
        u32 : 30;
        u32 is_points : 1;
        u32 is_lines : 1;
      };
    };
    FramebufferState framebuffer;
  };

  // PipelineID to PipelineEntry, read and written without a lock
  atomic_slot_map_t* const m_pipelines = atomic_slot_map_new(1024);
  retro_eventcount_t m_made;  // an entry became ready
  retro_atomic_int_t m_pipeline_counter[3];

  Internal()
  {
    ASSERT(m_pipelines);
    retro_eventcount_init(&m_made);
    for (retro_atomic_int_t& counter : m_pipeline_counter)
      retro_atomic_int_init(&counter, 0);
  }

  ~Internal()
  {
    atomic_slot_map_for_each(
        m_pipelines,
        [](retro_atomic_ptr_t* slot, void*) {
          delete static_cast<PipelineEntry*>(retro_atomic_exchange_ptr(slot, nullptr));
        },
        nullptr);
    atomic_slot_map_free(m_pipelines);
    retro_eventcount_free(&m_made);
  }

  StoredPipeline CreatePipeline(const AbstractPipelineConfig& config)
  {
    @autoreleasepool
    {
      ASSERT(!config.geometry_shader);
      auto desc = MRCTransfer([MTLRenderPipelineDescriptor new]);
      [desc setVertexFunction:static_cast<const Shader*>(config.vertex_shader)->GetShader()];
      [desc setFragmentFunction:static_cast<const Shader*>(config.pixel_shader)->GetShader()];
      if (config.usage == AbstractPipelineUsage::GXUber)
        [desc setLabel:[NSString
                           stringWithFormat:@"GX Uber Pipeline %d",
                                            retro_atomic_fetch_add_int(&m_pipeline_counter[0], 1)]];
      else if (config.usage == AbstractPipelineUsage::GX)
        [desc setLabel:[NSString
                           stringWithFormat:@"GX Pipeline %d",
                                            retro_atomic_fetch_add_int(&m_pipeline_counter[1], 1)]];
      else
        [desc setLabel:[NSString
                           stringWithFormat:@"Utility Pipeline %d",
                                            retro_atomic_fetch_add_int(&m_pipeline_counter[2], 1)]];
      if (config.vertex_format)
        [desc setVertexDescriptor:static_cast<const VertexFormat*>(config.vertex_format)->Get()];
      RasterizationState rs = config.rasterization_state;
      if (config.usage != AbstractPipelineUsage::GXUber)
        [desc setInputPrimitiveTopology:GetClass(rs.primitive)];
      MTLRenderPipelineColorAttachmentDescriptor* color0 =
          [[desc colorAttachments] objectAtIndexedSubscript:0];
      BlendingState bs = config.blending_state;
      MTLColorWriteMask mask = MTLColorWriteMaskNone;
      if (bs.color_update)
        mask |= MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
      if (bs.alpha_update)
        mask |= MTLColorWriteMaskAlpha;
      [color0 setWriteMask:mask];
      if (bs.blend_enable)
      {
        // clang-format off
        [color0 setBlendingEnabled:YES];
        [color0 setSourceRGBBlendFactor:       Convert(bs.src_factor,      bs.use_dual_src)];
        [color0 setSourceAlphaBlendFactor:     Convert(bs.src_factor_alpha, bs.use_dual_src)];
        [color0 setDestinationRGBBlendFactor:  Convert(bs.dst_factor,      bs.use_dual_src)];
        [color0 setDestinationAlphaBlendFactor:Convert(bs.dst_factor_alpha, bs.use_dual_src)];
        [color0 setRgbBlendOperation:  bs.subtract      ? MTLBlendOperationReverseSubtract : MTLBlendOperationAdd];
        [color0 setAlphaBlendOperation:bs.subtract_alpha ? MTLBlendOperationReverseSubtract : MTLBlendOperationAdd];
        // clang-format on
      }
      FramebufferState fs = config.framebuffer_state;
      if (fs.color_texture_format == AbstractTextureFormat::Undefined &&
          fs.depth_texture_format == AbstractTextureFormat::Undefined)
      {
        // Intel HD 4000's Metal driver asserts if you try to make one of these
        PanicAlert("Attempted to create pipeline with no render targets!");
      }
      [desc setRasterSampleCount:fs.samples];
      [color0 setPixelFormat:Util::FromAbstract(fs.color_texture_format)];
      [desc setDepthAttachmentPixelFormat:Util::FromAbstract(fs.depth_texture_format)];
      if (Util::HasStencil(fs.depth_texture_format))
        [desc setStencilAttachmentPixelFormat:Util::FromAbstract(fs.depth_texture_format)];
      NSError* err = nullptr;
      MTLRenderPipelineReflection* reflection = nullptr;
      id<MTLRenderPipelineState> pipe =
          [g_device newRenderPipelineStateWithDescriptor:desc
                                                 options:MTLPipelineOptionArgumentInfo
                                              reflection:&reflection
                                                   error:&err];
      if (err)
      {
        char filename[PATH_MAX_LENGTH];
        shader_dump_path(filename, sizeof(filename), "pipeline");
        FILE* file = fopen(filename, "w");
        if (file)
        {
          fprintf(file, "=============== Error ===============\n");
          fprintf(file, "%s\n", [[err localizedDescription] UTF8String]);
          fprintf(file, "============== Pipeline =============\n");
          fprintf(file, "VS: %s\n", [[[desc vertexFunction] label] UTF8String]);
          fprintf(file, "PS: %s\n", [[[desc fragmentFunction] label] UTF8String]);
          fprintf(file, "Color Format: %u\n", static_cast<u32>(fs.color_texture_format));
          fprintf(file, "Depth Format: %u\n", static_cast<u32>(fs.depth_texture_format));
          fprintf(file, "Sample Count: %u\n", static_cast<u32>(fs.samples));
          if (bs.color_update && bs.alpha_update)
            fprintf(file, "Write Color, Alpha\n");
          else if (bs.color_update)
            fprintf(file, "Write Color\n");
          else if (bs.alpha_update)
            fprintf(file, "Write Alpha\n");
          else
            fprintf(file, "Write None\n");
          if (bs.blend_enable)
          {
            auto print_blend = [file](const char* name, SrcBlendFactor src, DstBlendFactor dst,
                                      bool subtract) {
              if (subtract)
                fprintf(file, "%s: dst * %u - src * %u\n", name, static_cast<u32>(dst),
                        static_cast<u32>(src));
              else
                fprintf(file, "%s: src * %u + dst * %u\n", name, static_cast<u32>(src),
                        static_cast<u32>(dst));
            };
            print_blend("Color Blend", bs.src_factor, bs.dst_factor, bs.subtract);
            print_blend("Alpha Blend", bs.src_factor_alpha, bs.dst_factor_alpha, bs.subtract_alpha);
            fprintf(file, "Blend Dual Source: %s\n", bs.use_dual_src ? "true" : "false");
          }
          else
          {
            fprintf(file, "Blend Disabled\n");
          }
          if (const Shader* vs = static_cast<const Shader*>(config.vertex_shader))
          {
            fprintf(file, "========= Vertex Shader MSL =========\n");
            fprintf(file, "%s\n", vs->GetMSL().c_str());
          }
          if (const Shader* ps = static_cast<const Shader*>(config.pixel_shader))
          {
            fprintf(file, "========== Pixel Shader MSL =========\n");
            fprintf(file, "%s\n", ps->GetMSL().c_str());
          }
          fclose(file);
        }

        std::string file_msg = "Failed to write detailed info";
        if (file)
          file_msg = std::string("Details were written to ") + filename;

        PanicAlert("Failed to compile pipeline for %s and %s: %s\n%s",
                   [[[desc vertexFunction] label] UTF8String],
                   [[[desc fragmentFunction] label] UTF8String],
                   [[err localizedDescription] UTF8String], file_msg.c_str());
        return std::make_pair(nullptr, PipelineReflection());
      }

      return std::make_pair(MRCTransfer(pipe), PipelineReflection(reflection));
    }
  }

  /// Lends the pipeline, which stays while the config's shaders do
  const StoredPipeline& GetOrCreatePipeline(const AbstractPipelineConfig& config)
  {
    const PipelineID pid(config);
    retro_atomic_ptr_t* const slot = atomic_slot_map_slot(m_pipelines, &pid, sizeof(pid));
    ASSERT(slot);
    auto* entry = static_cast<PipelineEntry*>(retro_atomic_load_acquire_ptr(slot));
    if (!entry)
    {
      // Reserve the spot now, so other threads know we're making it
      auto* const made = new PipelineEntry();
      if (retro_atomic_cas_ptr(slot, nullptr, made))
      {
        AddToShader(pid.vertex_shader, slot);
        AddToShader(pid.fragment_shader, slot);
        made->pipeline = CreatePipeline(config);
        retro_atomic_store_release_int(&made->ready, 1);
        retro_eventcount_notify(&m_made);  // Wake up anyone who might be waiting
        return made->pipeline;
      }
      delete made;
      entry = static_cast<PipelineEntry*>(retro_atomic_load_acquire_ptr(slot));
    }

    // Wait for whoever's already compiling this
    while (!retro_atomic_load_acquire_int(&entry->ready))
    {
      const int key = retro_eventcount_prepare_wait(&m_made);
      if (retro_atomic_load_acquire_int(&entry->ready))
      {
        retro_eventcount_cancel_wait(&m_made);
        break;
      }
      retro_eventcount_commit_wait(&m_made, key);
    }
    return entry->pipeline;
  }

  static void AddToShader(const Shader* shader, retro_atomic_ptr_t* slot)
  {
    if (!shader)
      return;
    auto* const item = static_cast<ShaderPipeline*>(std::malloc(sizeof(ShaderPipeline)));
    ASSERT(item);
    item->slot = slot;
    mpsc_stack_push(shader->GetPipelines(), &item->link);
  }

  /// It's unlikely, but if a shader is destroyed, a new one could be made with the same address
  /// (Also, we know it won't be used anymore, so there's no reason to keep these around)
  /// A pipeline is on both of its shaders' lists: whichever goes first takes it out.
  static void ShaderDestroyed(const Shader* shader)
  {
    mpsc_stack_node_t* node = mpsc_stack_drain(shader->GetPipelines());
    while (node)
    {
      auto* const item = reinterpret_cast<ShaderPipeline*>(node);
      node = node->next;
      delete static_cast<PipelineEntry*>(retro_atomic_exchange_ptr(item->slot, nullptr));
      std::free(item);
    }
  }
};

Metal::ObjectCache::ObjectCache()
{
  m_internal = std::make_unique<Internal>();
  SetupDepthStencil(m_dss);
}

// This is defined here instead of the header so that the definition of Internal is visible when
// m_internal is destroyed, preventing a compile error caused by calling unique_ptr's destructor
// with an incomplete type.
Metal::ObjectCache::~ObjectCache() = default;

std::unique_ptr<AbstractPipeline>
Metal::ObjectCache::CreatePipeline(const AbstractPipelineConfig& config)
{
  const Internal::StoredPipeline& pipeline = m_internal->GetOrCreatePipeline(config);
  if (!pipeline.first)
    return nullptr;
  return std::make_unique<Pipeline>(
      config, pipeline.first, pipeline.second, Convert(config.rasterization_state.primitive),
      Convert(config.rasterization_state.cull_mode), config.depth_state, config.usage);
}

void Metal::ObjectCache::ShaderDestroyed(const Shader* shader)
{
  m_internal->ShaderDestroyed(shader);
}
