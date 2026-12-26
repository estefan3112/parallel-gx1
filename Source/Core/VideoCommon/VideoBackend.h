/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_BACKEND_H
#define VIDEOCOMMON_VIDEO_BACKEND_H

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/VideoBackendKind.h"

RETRO_BEGIN_DECLS

struct gfx_bounding_box;
struct gfx_device;
struct gfx_perf_query;

/* A backend as VideoCommon picks it, by name. A new one adds its own to the list in
 * VideoBackend.c. */
struct video_backend
{
   enum VideoBackendKind kind;
   /* the setting's value, and what the files it writes are called by */
   const char *name;
   /* What it can do, into g_backend_info */
   void (*fill_info)(void);
   /* Brought up, at a scale of the output. NULL where the frontend owns the device: its glue does
    * it, once it has that (DolphinLibretro/Video.cpp). */
   bool (*init)(float backbuffer_scale);
   void (*shutdown)(void);
};

extern const struct video_backend g_d3d11_backend;
extern const struct video_backend g_d3d12_backend;
extern const struct video_backend g_deko3d_backend;
extern const struct video_backend g_null_backend;
extern const struct video_backend g_ogl_backend;
extern const struct video_backend g_software_backend;
extern const struct video_backend g_vulkan_backend;

/* The one in use, NULL before any was picked */
extern const struct video_backend *g_video_backend;

/* Picks the one the setting names: the default for none, the last one for one this build lacks */
void video_backend_activate(void);
/* The same, with what it can do in g_backend_info and the settings made to fit; nothing while a
 * game runs */
void video_backend_populate_info(void);

/* What every backend has around its own parts, which are taken, whether or not it works out: the
 * rest of the video code, and the emulated state unless a game goes on with a new context */
bool video_backend_init_shared(struct gfx_device *gfx, struct gfx_perf_query *perf_query,
      struct gfx_bounding_box *bounding_box);
void video_backend_shutdown_shared(void);

RETRO_END_DECLS

#endif
