/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_TEXTURE_SAMPLER_H
#define VIDEOBACKENDS_SOFTWARE_TEXTURE_SAMPLER_H

#include <boolean.h>

#include "Common/CommonTypes.h"

/* A sample's bytes: red, green, blue and alpha */
#define SW_SAMPLE_ALPHA 3

/* A texture unit's texture at s and t, in s17.7, and a LOD, in s28.4 */
void sw_sample_texture(s32 s, s32 t, s32 lod, bool linear, u32 texmap, u8 *sample);

#endif
