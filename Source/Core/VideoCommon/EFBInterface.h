/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEO_COMMON_EFB_INTERFACE_H
#define VIDEO_COMMON_EFB_INTERFACE_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

/* CPU access to the EFB, for the backend in use (g_video_backend_kind):
 * the hardware backends go through the framebuffer manager, the software
 * renderer reads its own EFB and the null renderer reads zero. */
u32 EFBPeekColor(u16 x, u16 y);
u32 EFBPeekDepth(u16 x, u16 y);
void EFBPokeColor(u16 x, u16 y, u32 color);
void EFBPokeDepth(u16 x, u16 y, u32 depth);

RETRO_END_DECLS

#endif
