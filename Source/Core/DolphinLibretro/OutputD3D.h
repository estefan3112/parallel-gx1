/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_OUTPUT_D3D_H
#define DOLPHIN_LIBRETRO_OUTPUT_D3D_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Direct3D backends on the frontend's device, with the interface the frontend's new context
 * comes with: false when one cannot be brought up, the log having said why */

bool libretro_d3d11_context_reset(void);
/* The context is gone, and its lock with it */
void libretro_d3d11_forget_context(void);
/* The context lock (Video.h), nothing without one */
void libretro_d3d11_lock(void);
void libretro_d3d11_unlock(void);

bool libretro_d3d12_context_reset(void);

RETRO_END_DECLS

#endif
