// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/CommonTypes.h"
#include "DolphinLibretro/Common/Globals.h"

#include "VideoBackends/Software/Clipper.h"
#include "VideoBackends/Software/EfbCopy.h"
#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoBackends/Software/SWGfx.h"

/* What the renderer does, for SWGfx.c */
void sw_renderer_init(void)
{
  Clipper::Init();
  Rasterizer::Init();
}

void sw_scissor_changed(void)
{
  Rasterizer::ScissorChanged();
}

void sw_clear_efb(void)
{
  EfbCopy::ClearEfb();
}

void sw_reset_queries(void)
{
  EfbInterface::ResetPerfQuery();
}

uint32_t sw_query_result(uint32_t type)
{
  return EfbInterface::GetPerfQueryResult(type);
}

void sw_video_refresh(const void* data, unsigned width, unsigned height, size_t pitch)
{
  Libretro::Video::video_cb(data, width, height, pitch);
}
