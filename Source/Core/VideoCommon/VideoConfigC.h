/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_CONFIG_C_H
#define VIDEOCOMMON_VIDEO_CONFIG_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What the video settings can be, which keep the numbers */

typedef enum aspect_mode
{
   ASPECT_MODE_AUTO = 0,        /* ~4:3 or ~16:9, detected */
   ASPECT_MODE_FORCE_WIDE,      /* ~16:9 */
   ASPECT_MODE_FORCE_STANDARD,  /* ~4:3 */
   ASPECT_MODE_STRETCH,
   ASPECT_MODE_CUSTOM,          /* the custom one, relative */
   ASPECT_MODE_CUSTOM_STRETCH,  /* the custom one, absolute */
   ASPECT_MODE_RAW              /* square pixels */
} aspect_mode_t;

typedef enum stereo_mode
{
   STEREO_MODE_OFF = 0,
   STEREO_MODE_SIDE_BY_SIDE,
   STEREO_MODE_TOP_AND_BOTTOM,
   STEREO_MODE_ANAGLYPH,
   STEREO_MODE_QUAD_BUFFER,
   STEREO_MODE_PASSIVE
} stereo_mode_t;

typedef enum shader_compilation_mode
{
   SHADER_COMPILATION_SYNCHRONOUS = 0,
   SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS,
   SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS,
   SHADER_COMPILATION_ASYNCHRONOUS_SKIP_RENDERING
} shader_compilation_mode_t;

typedef enum texture_filtering_mode
{
   TEXTURE_FILTERING_DEFAULT = 0,
   TEXTURE_FILTERING_NEAREST,
   TEXTURE_FILTERING_LINEAR
} texture_filtering_mode_t;

/* The samples are 1 << mode */
typedef enum anisotropic_filtering_mode
{
   ANISOTROPIC_FILTERING_DEFAULT = -1,
   ANISOTROPIC_FILTERING_1X = 0,
   ANISOTROPIC_FILTERING_2X,
   ANISOTROPIC_FILTERING_4X,
   ANISOTROPIC_FILTERING_8X,
   ANISOTROPIC_FILTERING_16X
} anisotropic_filtering_mode_t;

typedef enum color_correction_region
{
   COLOR_CORRECTION_SMPTE_NTSCM = 0,
   COLOR_CORRECTION_SYSTEMJ_NTSCJ,
   COLOR_CORRECTION_EBU_PAL
} color_correction_region_t;

typedef enum tri_state
{
   TRI_STATE_OFF = 0,
   TRI_STATE_ON,
   TRI_STATE_AUTO
} tri_state_t;

typedef enum vertex_loader_type
{
   VERTEX_LOADER_NATIVE = 0,
   VERTEX_LOADER_SOFTWARE
} vertex_loader_type_t;

/* Whether the active video settings draw both eyes side by side */
bool video_config_active_side_by_side(void);

RETRO_END_DECLS

#endif
