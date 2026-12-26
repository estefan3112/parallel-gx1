/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEO_COMMON_EFB_INTERFACE_H
#define VIDEO_COMMON_EFB_INTERFACE_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* The CPU's access to the EFB, in the backend in use (g_video_backend_kind): the hardware ones go
 * through the framebuffer manager, the software renderer has its own EFB, which is only read, and
 * the null renderer reads as zero. */
u32 efb_peek_color(u16 x, u16 y);
u32 efb_peek_depth(u16 x, u16 y);
void efb_poke_color(u16 x, u16 y, u32 color);
void efb_poke_depth(u16 x, u16 y, u32 depth);

RETRO_END_DECLS

#endif
