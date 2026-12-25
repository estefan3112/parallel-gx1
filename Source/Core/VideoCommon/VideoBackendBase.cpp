// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VideoBackendBase.h"
#include <retro_miscellaneous.h>
#include "VideoCommon/ShaderDump.h"

#include "VideoCommon/ShaderArena.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/System.h"

// TODO: ugly
#ifdef _WIN32
#include "VideoBackends/D3D/VideoBackend.h"
#include "VideoBackends/D3D12/VideoBackend.h"
#endif
#include "VideoBackends/Null/VideoBackend.h"
#ifdef HAS_OPENGL
#include "VideoBackends/OGL/VideoBackend.h"
#include "VideoBackends/Software/VideoBackend.h"
#endif
#ifdef HAS_VULKAN
#include "VideoBackends/Vulkan/VideoBackend.h"
#endif

#include "DolphinLibretro/VideoContexts/ContextStatus.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/BPStructs.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GraphicsModSystem/Runtime/GraphicsModManager.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/Resources/CustomResourceManager.h"
#include "VideoCommon/TMEM.h"
#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoState.h"
#include "VideoCommon/Widescreen.h"
#include "VideoCommon/XFStateManager.h"

VideoBackendBase* g_video_backend = nullptr;

#ifdef _WIN32
#include <windows.h>

// Nvidia drivers >= v302 will check if the application exports a global
// variable named NvOptimusEnablement to know if it should run the app in high
// performance graphics mode or using the IGP.
// AMD drivers >= 13.35 do the same, but for the variable
// named AmdPowerXpressRequestHighPerformance instead.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

const char* video_backend_config_name(void)
{
  return g_video_backend->GetConfigName();
}

// Run from the CPU thread (from VideoInterface.cpp)
struct ViSwapEvent
{
  u32 xfb_addr;
  u32 fb_width;
  u32 fb_stride;
  u32 fb_height;
  u64 ticks;
};

struct BoundingBoxRead
{
  u32 index;
  u16 value;
};

static void ViSwapOnGPU(void* data)
{
  const ViSwapEvent* const swap = static_cast<const ViSwapEvent*>(data);
  g_presenter->ViSwap(swap->xfb_addr, swap->fb_width, swap->fb_stride, swap->fb_height,
                      swap->ticks);
}

static void SetNextSwapOnGPU(void* data)
{
  u64 ticks;
  std::memcpy(&ticks, data, sizeof(ticks));
  g_presenter->SetNextSwapEstimatedTicks(ticks);
}

static void FlushPerfQueryOnGPU(void*)
{
  gfx_flush_query_results();
}

static void ReadBoundingBoxOnGPU(void* data)
{
  BoundingBoxRead* const read = static_cast<BoundingBoxRead*>(data);
  read->value = bounding_box_get(read->index);
}

static void DoStateOnGPU(void* data)
{
  VideoCommon_DoState((pointer_wrap_t*)data);
}

void VideoBackendBase::Video_OutputXFB(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height,
                                       u64 ticks)
{
  if (!m_initialized || !g_presenter)
    return;

  auto& system = Core::System::GetInstance();

  if (!g_ActiveConfig.bImmediateXFB)
  {
    fifo_sync_gpu(&system.GetFifo(), true);

    ViSwapEvent swap;
    swap.xfb_addr = xfb_addr;
    swap.fb_width = fb_width;
    swap.fb_stride = fb_stride;
    swap.fb_height = fb_height;
    swap.ticks = ticks;
    async_requests_push(ViSwapOnGPU, &swap, sizeof(swap));
  }

  // Inform the Presenter of the next estimated swap time.

  video_interface_t* const vi = &system.GetVideoInterface();
  const s64 refresh_rate_den = vi_target_refresh_rate_denominator(vi);
  const s64 refresh_rate_num = vi_target_refresh_rate_numerator(vi);

  const u64 next_swap_estimated_ticks =
      ticks +
      (st_ticks_per_second(&system.GetSystemTimers()) * refresh_rate_den / refresh_rate_num);
  async_requests_push(SetNextSwapOnGPU, &next_swap_estimated_ticks,
                                          sizeof(next_swap_estimated_ticks));
}

void video_do_state(pointer_wrap_t* p)
{
  g_video_backend->DoState(p);
}

void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
  g_video_backend->Video_OutputXFB(xfb_addr, fb_width, fb_stride, fb_height, ticks);
}

u32 VideoBackendBase::Video_GetQueryResult(u32 type)
{
  if (!g_ActiveConfig.bPerfQueriesEnable)
  {
    return 0;
  }

  auto& system = Core::System::GetInstance();
  fifo_sync_gpu(&system.GetFifo(), true);

  if (!gfx_is_query_flushed())
  {
    async_requests_push_blocking(FlushPerfQueryOnGPU, nullptr);
  }

  return gfx_get_query_result(type);
}

u16 VideoBackendBase::Video_GetBoundingBox(int index)
{

  if (!g_ActiveConfig.bBBoxEnable)
  {
    static bool warn_once = true;
    if (warn_once)
    {
      ERROR_LOG(VIDEO, "BBox shall be used but it is disabled. Please use a gameini to enable it "
                       "for this game.");
    }
    warn_once = false;
  }
  else if (!g_backend_info.bSupportsBBox)
  {
    static bool warn_once = true;
    if (warn_once)
    {
      PanicAlert("This game requires bounding box emulation to run properly but your graphics "
                 "card or its drivers do not support it. As a result you will experience bugs or "
                 "freezes while running this game.");
    }
    warn_once = false;
  }

  auto& system = Core::System::GetInstance();
  fifo_sync_gpu(&system.GetFifo(), true);

  BoundingBoxRead read;
  read.index = index;
  async_requests_push_blocking(ReadBoundingBoxOnGPU, &read);
  return read.value;
}

#ifdef HAVE_DEKO3D
namespace Deko3D
{
/* The deko3d backend as VideoCommon picks it by name: the backend itself is C
 * (VideoBackends/Deko3D), made on the frontend's device (DolphinLibretro/Video.cpp) */
class VideoBackend final : public VideoBackendBase
{
public:
  VideoBackend() : VideoBackendBase(VIDEO_BACKEND_DEKO3D) {}

  /* without the frontend's context there is no device */
  bool Initialize(float backbuffer_scale) { return false; }
  void Shutdown() { ShutdownShared(); }

  const char* GetConfigName() const { return "Deko3D"; }
  std::string GetDisplayName() const { return "deko3d"; }
  void InitBackendInfo();
};

void VideoBackend::InitBackendInfo()
{
  backend_info_t* const info = &g_backend_info;
  /* the shaders are the ones built for Vulkan, whose clip space it takes too */
  info->api_type = API_TYPE_VULKAN;
  info->MaxTextureSize = 16384;
  info->AAModes = backend_aa_mode_bit(1);
  info->bSupportsDualSourceBlend = true;
  info->bSupportsPrimitiveRestart = true;
  info->bSupportsEarlyZ = true;
  info->bSupportsBBox = true;
  info->bSupportsFragmentStoresAndAtomics = true;
  info->bSupportsPaletteConversion = true;
  info->bSupportsClipControl = true;
  info->bSupportsDepthClamp = true;
  info->bSupportsReversedDepthRange = true;
  info->bSupportsLogicOp = true;
  info->bSupportsST3CTextures = true;
  info->bSupportsBPTCTextures = true;
  info->bSupportsCopyToVram = true;
  info->bSupportsBitfield = true;
  info->bSupportsDynamicSamplerIndexing = true;
  info->bSupportsBackgroundCompiling = true;
  info->bSupportsPartialDepthCopies = true;
  info->bSupportsDepthReadback = true;
  info->bSupportsShaderBinaries = true;
  info->bSupportsCoarseDerivatives = true;
  info->bSupportsTextureQueryLevels = true;
  info->bSupportsLodBiasInSampler = true;
  info->bSupportsDynamicVertexLoader = true;
  /* lines and points are widened by the vertex shader, with no geometry stage */
  info->bSupportsVSLinePointExpand = true;
  /* all but the primitive is set per draw */
  info->uDrawStateRasterizationBits = 3;
  info->uDrawStateDepthBits = ~0u;
  info->uDrawStateBlendingBits = ~0u;
}
}  // namespace Deko3D
#endif

// Every backend this build has, the default first
#ifdef _WIN32
static DX11::VideoBackend s_d3d_backend;
static DX12::VideoBackend s_d3d12_backend;
#endif
#ifdef HAS_OPENGL
static OGL::VideoBackend s_ogl_backend;
static SW::VideoSoftware s_software_backend;
#endif
#ifdef HAS_VULKAN
static Vulkan::VideoBackend s_vulkan_backend;
#endif
#ifdef HAVE_DEKO3D
static Deko3D::VideoBackend s_deko3d_backend;
#endif
static Null::VideoBackend s_null_backend;

static VideoBackendBase* const s_backends[] = {
#if defined(HAS_VULKAN) && defined(__APPLE__)
    // On macOS, Vulkan takes precedence over the deprecated OpenGL
    &s_vulkan_backend,
#endif
#ifdef _WIN32
    &s_d3d_backend,      &s_d3d12_backend,
#endif
#ifdef HAS_OPENGL
    &s_ogl_backend,
#endif
#if defined(HAS_VULKAN) && !defined(__APPLE__)
    &s_vulkan_backend,
#endif
#ifdef HAVE_DEKO3D
    &s_deko3d_backend,
#endif
#ifdef HAS_OPENGL
    &s_software_backend,
#endif
    &s_null_backend,
};

static VideoBackendBase* GetDefaultVideoBackend()
{
  return s_backends[0];
}

static void ActivateNamedBackend(void*, const char* name)
{
  size_t i;
  // If empty or unknown, the default backend stays (expected behavior)
  if (!*name || !g_video_backend)
    g_video_backend = GetDefaultVideoBackend();

  for (i = 0; i < sizeof(s_backends) / sizeof(s_backends[0]); i++)
  {
    if (!std::strcmp(s_backends[i]->GetConfigName(), name))
    {
      g_video_backend = s_backends[i];
      return;
    }
  }
}

void VideoBackendBase::ActivateBackend()
{
  config_read_string(&MAIN_GFX_BACKEND, ActivateNamedBackend, nullptr);
}

#ifdef _WIN32
#define BACKEND_CASES_D3D(q, call)                                                                 \
  case VIDEO_BACKEND_D3D11:                                                                        \
    return static_cast<q DX11::VideoBackend*>(this)->call;                                         \
  case VIDEO_BACKEND_D3D12:                                                                        \
    return static_cast<q DX12::VideoBackend*>(this)->call;
#else
#define BACKEND_CASES_D3D(q, call)
#endif
#ifdef HAS_OPENGL
#define BACKEND_CASES_OGL(q, call)                                                                 \
  case VIDEO_BACKEND_OGL:                                                                          \
    return static_cast<q OGL::VideoBackend*>(this)->call;                                          \
  case VIDEO_BACKEND_SOFTWARE:                                                                     \
    return static_cast<q SW::VideoSoftware*>(this)->call;
#else
#define BACKEND_CASES_OGL(q, call)
#endif
#ifdef HAS_VULKAN
#define BACKEND_CASES_VULKAN(q, call)                                                              \
  case VIDEO_BACKEND_VULKAN:                                                                       \
    return static_cast<q Vulkan::VideoBackend*>(this)->call;
#else
#define BACKEND_CASES_VULKAN(q, call)
#endif
#ifdef HAVE_DEKO3D
#define BACKEND_CASES_DEKO3D(q, call)                                                              \
  case VIDEO_BACKEND_DEKO3D:                                                                       \
    return static_cast<q Deko3D::VideoBackend*>(this)->call;
#else
#define BACKEND_CASES_DEKO3D(q, call)
#endif

/* The call made on the backend this is; Null for any this build lacks */
#define VIDEO_BACKEND_CALL(q, call)                                                                \
  switch (backend_kind)                                                                            \
  {                                                                                                \
    BACKEND_CASES_D3D(q, call)                                                                     \
    BACKEND_CASES_OGL(q, call)                                                                     \
    BACKEND_CASES_VULKAN(q, call)                                                                  \
    BACKEND_CASES_DEKO3D(q, call)                                                                  \
  default:                                                                                         \
    break;                                                                                         \
  }                                                                                                \
  return static_cast<q Null::VideoBackend*>(this)->call;

bool VideoBackendBase::Initialize(float backbuffer_scale)
{
  VIDEO_BACKEND_CALL(, Initialize(backbuffer_scale))
}

void VideoBackendBase::Shutdown()
{
  VIDEO_BACKEND_CALL(, Shutdown())
}

void VideoBackendBase::InitBackendInfo(){VIDEO_BACKEND_CALL(, InitBackendInfo())}

const char* VideoBackendBase::GetConfigName() const {VIDEO_BACKEND_CALL(const, GetConfigName())}

std::string VideoBackendBase::GetDisplayName() const
{
  VIDEO_BACKEND_CALL(const, GetDisplayName())
}

void VideoBackendBase::PopulateBackendInfo()
{
  // If the core has been initialized, the backend info will have been populated already. Doing it
  // again would be unnecessary and could cause the UI thread to race with the GPU thread.
  if (!Core::IsUninitialized(Core::System::GetInstance()))
    return;

  video_config_refresh(&g_Config);
  // Reset backend_info so if the backend forgets to initialize something it doesn't end up using
  // a value from the previously used renderer
  g_backend_info = {};
  ActivateBackend();
  g_video_backend->InitBackendInfo();
  if (g_backend_info.api_type == API_TYPE_NOTHING)
    return;
  // We validate the config after initializing the backend info, as system-specific settings
  // such as anti-aliasing, or the selected adapter may be invalid, and should be checked.
  video_config_verify_validity(&g_Config);
}

void VideoBackendBase::DoState(pointer_wrap_t* p)
{
  auto& system = Core::System::GetInstance();
  if (!system.IsDualCoreMode())
  {
    VideoCommon_DoState(p);
    return;
  }

  async_requests_push_blocking(DoStateOnGPU, p);
}

bool VideoBackendBase::InitializeShared(struct gfx_device* gfx, VertexManagerBase* vertex_manager,
                                        struct gfx_perf_query* perf_query,
                                        struct gfx_bounding_box* bounding_box)
{
  if (!gfx || !perf_query || !bounding_box)
  {
    bounding_box_delete(bounding_box);
    gfx_perf_query_delete(perf_query);
    VertexManagerBaseDelete(vertex_manager);
    gfx_device_delete(gfx);
    return false;
  }

  const bool is_initialized = libretro_context_is_initialized();
  if(!is_initialized)
  {
    memset(reinterpret_cast<u8*>(&g_main_cp_state), 0, sizeof(g_main_cp_state));
    memset(reinterpret_cast<u8*>(&g_preprocess_cp_state), 0, sizeof(g_preprocess_cp_state));
    std::memset(s_tex_mem, 0, sizeof(s_tex_mem));
  }
  // do not initialize again for the config window
  m_initialized = true;

  /* taken: deleted by ShutdownShared */
  g_gfx = gfx;
  g_vertex_manager = vertex_manager;
  g_perf_query = perf_query;
  g_bounding_box = bounding_box;

  g_texture_cache = new TextureCacheBase();

  g_presenter = new VideoCommon::Presenter();
  g_framebuffer_manager = new FramebufferManager();
  g_shader_cache = new VideoCommon::ShaderCache();
  delete g_graphics_mod_manager;
  g_graphics_mod_manager = new GraphicsModManager();
  g_widescreen = new WidescreenManager();

  if (!g_vertex_manager->Initialize() || !g_shader_cache->Initialize() ||
      !g_gfx_ops->perf_query_initialize(g_perf_query) || !g_presenter->Initialize() ||
      !g_framebuffer_manager->Initialize(g_ActiveConfig.iEFBScale) ||
      !g_texture_cache->Initialize() ||
      (g_backend_info.bSupportsBBox && !bounding_box_initialize(g_bounding_box)) ||
      !g_graphics_mod_manager->Initialize())
  {
    PanicAlert("Failed to initialize renderer classes");
    Shutdown();
    return false;
  }

  auto& system = Core::System::GetInstance();
  /* the emulated state, set up once: a context reset mid-game keeps it */
  if (!is_initialized)
  {
    cp_init(&system.GetCommandProcessor());
    fifo_init(&system.GetFifo());
    pe_init(&system.GetPixelEngine());
    BPInit();
    VertexLoaderManager::Init();
    vsm_init(&system.GetVertexShaderManager());
    gsm_init(&system.GetGeometryShaderManager());
    psm_init(&system.GetPixelShaderManager());
    xf_state_init(&system.GetXFState());
    TMEM::Init();
  }

  video_config_verify_validity(&g_Config);
  UpdateActiveConfig();

  if (g_Config.bDumpTextures)
  {
    core_display_message("Texture Dumping is enabled. This will reduce performance.");
  }

  g_shader_cache->InitializeShaderCache();
  system.GetCustomResourceManager().Initialize();

  return true;
}

void VideoBackendBase::ShutdownShared()
{
  auto& system = Core::System::GetInstance();
  system.GetCustomResourceManager().Shutdown();
  /* the GBAs render into the GPU's memory: given back before it goes */
  GBAScreensRevoke();
  delete g_presenter;
  g_presenter = nullptr;

  if (g_shader_cache)
    g_shader_cache->Shutdown();
  if (g_texture_cache)
    g_texture_cache->Shutdown();

  bounding_box_delete(g_bounding_box);
  g_bounding_box = nullptr;
  gfx_perf_query_delete(g_perf_query);
  g_perf_query = nullptr;
  delete g_graphics_mod_manager;
  g_graphics_mod_manager = nullptr;
  delete g_texture_cache;
  g_texture_cache = nullptr;
  TCacheEntryPoolFree();
  delete g_framebuffer_manager;
  g_framebuffer_manager = nullptr;
  delete g_shader_cache;
  g_shader_cache = nullptr;
  /* nothing compiles now: every thread's rslc block goes */
  shader_arenas_free();
  VertexManagerBaseDelete(g_vertex_manager);
  g_vertex_manager = nullptr;
  delete g_widescreen;
  g_widescreen = nullptr;
  gfx_device_delete(g_gfx);
  g_gfx = nullptr;

  m_initialized = false;

  /* the loaders stay with the emulated state, for a context given back mid-game */
  VertexLoaderManager::ClearNativeFormats();
}
