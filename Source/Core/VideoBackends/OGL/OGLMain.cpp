// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/OGL/VideoBackend.h"

#include <memory>
#include <string>
#include <vector>

#include "Common/Common.h"
#include "Common/GL/GLContext.h"
#include "Common/GL/GLUtil.h"
#include "Common/MsgHandler.h"

#include "DolphinLibretro/Common/Options.h"
#include "DolphinLibretro/Video.h"
#include "DolphinLibretro/VideoContexts/ContextStatus.h"

#include "Core/Config/GraphicsSettings.h"

#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/VertexManagerBase.h"

#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace OGL
{
const char* VideoBackend::GetConfigName() const
{
  return CONFIG_NAME;
}

std::string VideoBackend::GetDisplayName() const
{
  if (g_ogl_config.bIsES)
    return _trans("OpenGL ES");
  else
    return _trans("OpenGL");
}

// Takes the frontend's context: false until it is ready.
static bool TakeFrontendGLContext(gl_context_t* context)
{
  const int efb_scale =
      Libretro::Options::GetCached<int>(Libretro::Options::gfx_settings::EFB_SCALE, 1);
  const unsigned context_type = Libretro::Video::hw_render.context_type;

  context->get_proc_address = Libretro::Video::hw_render.get_proc_address;
  context->video_cb = Libretro::Video::video_cb;
  context->backbuffer_width = Libretro::Video::GetAdjustedBaseWidth() * efb_scale;
  context->backbuffer_height = Libretro::Video::GetAdjustedBaseHeight() * efb_scale;
  context->is_gles = context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION ||
                     context_type == RETRO_HW_CONTEXT_OPENGLES3;
  return libretro_context_is_ready();
}

void VideoBackend::InitBackendInfo()
{
  gl_context_t temp_gl_context;
  if (!TakeFrontendGLContext(&temp_gl_context))
    return;

  ogl_fill_backend_info(&temp_gl_context);
}

bool VideoBackend::Initialize(float backbuffer_scale)
{
  gl_context_t main_gl_context;
  if (!TakeFrontendGLContext(&main_gl_context))
    return false;

  if (!ogl_fill_backend_info(&main_gl_context))
    return false;

  AbstractGfx* const gfx = new AbstractGfx();
  ogl_gfx_install(reinterpret_cast<struct gfx_device*>(gfx), &main_gl_context, backbuffer_scale);
  UpdateActiveConfig();
  ogl_gfx_create_caches();

  return InitializeShared(gfx, new VertexManagerBase(), new PerfQueryBase(), new BoundingBox());
}

void VideoBackend::Shutdown()
{
  ShutdownShared();

  ogl_gfx_destroy_caches();
}
}  // namespace OGL
