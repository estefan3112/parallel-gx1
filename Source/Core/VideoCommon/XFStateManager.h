/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_XF_STATE_MANAGER_H
#define VIDEOCOMMON_XF_STATE_MANAGER_H

/* What of XF memory changed since the vertex shader constants were last made from it: flags,
 * set as XF is written and cleared as the constants take each change, and ranges as a [first,
 * last) pair, -1 for none. A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

typedef struct xf_state
{
   bool tex_matrices_changed[2];
   bool pos_normal_matrix_changed;
   bool projection_changed;
   bool viewport_changed;
   bool tex_mtx_info_changed;
   bool lighting_config_changed;
   /* a bit for each of the ambient colors (0, 1) and the material colors (2, 3) */
   u32 materials_changed;
   int minmax_transform_matrices_changed[2];
   int minmax_normal_matrices_changed[2];
   int minmax_post_transform_matrices_changed[2];
   int minmax_lights_changed[2];
} xf_state_t;

void xf_state_init(xf_state_t *xf);
void xf_state_do_state(xf_state_t *xf, struct pointer_wrap *p);

/* XF memory from start up to end written */
void xf_state_invalidate_range(xf_state_t *xf, int start, int end);
/* The CP's matrix index registers written */
void xf_state_set_tex_matrix_changed_a(xf_state_t *xf, u32 value);
void xf_state_set_tex_matrix_changed_b(xf_state_t *xf, u32 value);

/* A range's change taken */
static inline void xf_state_reset_range(int minmax[2])
{
   minmax[0] = minmax[1] = -1;
}

RETRO_END_DECLS

#endif
