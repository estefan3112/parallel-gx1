/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/EFBInterface.h"

#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/SystemC.h"
#include "VideoBackends/Software/SWGfx.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

/* An access the video thread makes: a peek's value comes back in it */
struct efb_access
{
   u32 x;
   u32 y;
   union
   {
      u32 color;
      float depth;
   } value;
};

static void peek_color_on_gpu(void *data)
{
   struct efb_access *const peek = (struct efb_access *)data;
   peek->value.color = fbm_peek_color(peek->x, peek->y);
}

static void peek_depth_on_gpu(void *data)
{
   struct efb_access *const peek = (struct efb_access *)data;
   peek->value.depth = fbm_peek_depth(peek->x, peek->y);
}

static void poke_color_on_gpu(void *data)
{
   const struct efb_access *const poke = (const struct efb_access *)data;
   fbm_poke_color(poke->x, poke->y, poke->value.color);
}

static void poke_depth_on_gpu(void *data)
{
   const struct efb_access *const poke = (const struct efb_access *)data;
   fbm_poke_depth(poke->x, poke->y, poke->value.depth);
}

static bool skips_access(u16 x, u16 y)
{
   return !video_config_cpu_has(VIDEO_CPU_EFB_ACCESS) || x >= EFB_WIDTH || y >= EFB_HEIGHT;
}

static bool skips_poke(u16 x, u16 y)
{
   return g_video_backend_kind == VIDEO_BACKEND_NULL
         || g_video_backend_kind == VIDEO_BACKEND_SOFTWARE || skips_access(x, y);
}

/* Between RGBA and the BGRA the CPU sees */
static u32 swap_red_blue(u32 color)
{
   return (color & 0xFF00FF00) | ((color >> 16) & 0xFF) | ((color << 16) & 0xFF0000);
}

static u32 read_color(u16 x, u16 y)
{
   struct efb_access peek;
   u32 color;

   if (g_video_backend_kind == VIDEO_BACKEND_NULL)
      return 0;
   if (g_video_backend_kind == VIDEO_BACKEND_SOFTWARE)
      return sw_peek_color(x, y);

   peek.x = x;
   peek.y = y;
   async_requests_push_blocking(peek_color_on_gpu, &peek);
   color = swap_red_blue(peek.value.color);

   if (bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24)
      return RGBA8ToRGBA6ToRGBA8(color);
   if (bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGB565_Z16)
      color = RGBA8ToRGB565ToRGBA8(color);
   return color | 0xFF000000;
}

u32 efb_peek_color(u16 x, u16 y)
{
   enum pe_alpha_read_mode mode;
   u32 color;

   if (skips_access(x, y))
      return 0;
   color = read_color(x, y);

   /* GX_PokeAlphaRead */
   mode = pe_alpha_read_mode(core_system_pixel_engine(core_system_instance()));
   if (mode == PE_ALPHA_READ_NONE)
      return color;
   if (mode == PE_ALPHA_READ_FF)
      return color | 0xFF000000;
   if (mode != PE_ALPHA_READ_00)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Invalid PE alpha read mode: %u", (unsigned)mode);
   return color & 0x00FFFFFF;
}

u32 efb_peek_depth(u16 x, u16 y)
{
   struct efb_access peek;
   float depth;
   u32 z24;

   if (skips_access(x, y) || g_video_backend_kind == VIDEO_BACKEND_NULL)
      return 0;
   if (g_video_backend_kind == VIDEO_BACKEND_SOFTWARE)
      return sw_peek_depth(x, y);

   peek.x = x;
   peek.y = y;
   async_requests_push_blocking(peek_depth_on_gpu, &peek);
   depth = peek.value.depth;

   /* The depth buffer is inverted for precision near the far plane */
   if (!g_backend_info.bSupportsReversedDepthRange)
      depth = 1.0f - depth;
   z24 = MIN((u32)(depth * 16777216.0f), 0xFFFFFFu);

   /* A 16-bit value then, presumably a resolved sample of the MSAA buffer. The three samples of
    * that mode are not emulated: the framebuffer has 24-bit depth, 8-bit color and the user's MSAA
    * and resolution instead, which only an access like this one shows. */
   if (bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGB565_Z16)
      return CompressZ16(z24, bpmem.zcontrol.zformat);
   return z24;
}

void efb_poke_color(u16 x, u16 y, u32 color)
{
   struct efb_access poke;
   if (skips_poke(x, y))
      return;
   poke.x = x;
   poke.y = y;
   poke.value.color = swap_red_blue(color);
   async_requests_push(poke_color_on_gpu, &poke, sizeof(poke));
}

void efb_poke_depth(u16 x, u16 y, u32 depth)
{
   struct efb_access poke;
   if (skips_poke(x, y))
      return;
   poke.x = x;
   poke.y = y;
   poke.value.depth = (float)(depth & 0xFFFFFF) / 16777216.0f;
   if (!g_backend_info.bSupportsReversedDepthRange)
      poke.value.depth = 1.0f - poke.value.depth;
   async_requests_push(poke_depth_on_gpu, &poke, sizeof(poke));
}
