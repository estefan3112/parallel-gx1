/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_OGL_OGLCONFIG_H
#define VIDEOBACKENDS_OGL_OGLCONFIG_H

/* What the context can do that only this backend asks: the rest is g_backend_info's */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/GL/GLContext.h"

RETRO_BEGIN_DECLS

/* in order: a later one has what an earlier one has, among its own kind */
enum ogl_glsl_version
{
   OGL_GLSL_130 = 0,
   OGL_GLSL_140,
   OGL_GLSL_150,
   OGL_GLSL_330,
   OGL_GLSL_400,    /* and above */
   OGL_GLSL_430,    /* 430 to 440 */
   OGL_GLSL_450,    /* and above */
   OGL_GLSL_ES_300,
   OGL_GLSL_ES_310,
   OGL_GLSL_ES_320
};

enum ogl_es_point_size
{
   OGL_ES_POINT_SIZE_NONE = 0,
   OGL_ES_POINT_SIZE_OES,
   OGL_ES_POINT_SIZE_EXT
};

enum ogl_es_texbuf
{
   OGL_ES_TEXBUF_NONE = 0,
   OGL_ES_TEXBUF_CORE,
   OGL_ES_TEXBUF_OES,
   OGL_ES_TEXBUF_EXT
};

enum ogl_es_fb_fetch
{
   OGL_ES_FB_FETCH_NONE = 0,
   OGL_ES_FB_FETCH_EXT,
   OGL_ES_FB_FETCH_ARM
};

enum ogl_multisample_tex_storage
{
   OGL_MS_TEX_STORAGE_NONE = 0,
   OGL_MS_TEX_STORAGE_CORE,
   OGL_MS_TEX_STORAGE_OES
};

typedef struct ogl_video_config
{
   const char *gl_vendor;
   const char *gl_renderer;
   const char *gl_version;
   enum ogl_glsl_version eSupportedGLSLVersion;
   enum ogl_es_point_size SupportedESPointSize;
   enum ogl_es_texbuf SupportedESTextureBuffer;
   enum ogl_multisample_tex_storage SupportedMultisampleTexStorage;
   enum ogl_es_fb_fetch SupportedFramebufferFetch;
   bool bIsES;
   bool bSupportsGLPinnedMemory;
   bool bSupportsGLSync;
   bool bSupportsGLBaseVertex;
   bool bSupportsGLBufferStorage;
   bool bSupportsMSAA;
   bool bSupportViewportFloat;
   bool bSupportsAEP;
   bool bSupportsDebug;
   bool bSupportsCopySubImage;
   bool bSupportsTextureStorage;
   bool bSupportsConservativeDepth;
   bool bSupportsImageLoadStore;
   bool bSupportsAniso;
   bool bSupportsBitfield;
   bool bSupportsTextureSubImage;
   /* The driver compiles and links on threads of its own (GL_KHR/ARB_parallel_shader_compile),
    * told done with GL_COMPLETION_STATUS */
   bool bSupportsParallelShaderCompile;
   bool bSupportsKHRShaderSubgroup; /* basic, arithmetic and ballot */
   bool bSupportsExplicitLayoutInShader;
} ogl_video_config_t;

extern ogl_video_config_t g_ogl_config;

/* The driver's vendor, family and version, for the bugs known of it (DriverDetails.h) */
void ogl_init_driver_info(void);
/* Fills g_ogl_config and the rest of g_backend_info from the context; false where it lacks
 * something the backend cannot do without */
bool ogl_populate_config(const gl_context_t *main_gl_context);
/* What the backend can do, of the context: its extensions are loaded first */
bool ogl_fill_backend_info(const gl_context_t *context);

RETRO_END_DECLS

#endif
