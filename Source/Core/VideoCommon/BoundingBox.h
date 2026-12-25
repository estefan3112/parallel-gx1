/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The box around the pixels drawn, which the pixel shaders grow in GPU memory and the game reads
 * from the pixel engine */
#ifndef VIDEOCOMMON_BOUNDING_BOX_H
#define VIDEOCOMMON_BOUNDING_BOX_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

struct pixel_shader_manager;
struct pointer_wrap;

#define NUM_BBOX_VALUES 4

struct gfx_bounding_box
{
   s32  values[NUM_BBOX_VALUES]; /* left, right, top, bottom */
   bool dirty[NUM_BBOX_VALUES];
   bool active;
   /* the values are those in GPU memory */
   bool valid;
   /* Nintendo's SDK seems to write "default" bounding box values before every draw (1023 0 1023 0
    * are the only values encountered so far, which happen to be the extents allowed by the BP
    * registers) to reset the registers for comparison in the pixel engine, and presumably to
    * detect whether GX has updated the registers with real values.
    *
    * We can store these values when Bounding Box emulation is disabled and return them on read,
    * which the game will interpret as "no pixels have been drawn"
    *
    * This produces much better results than just returning garbage, which can cause games to
    * crash */
   u16  fallback[NUM_BBOX_VALUES];
};

/* The one in use, NULL without */
extern struct gfx_bounding_box *g_bounding_box;

/* NULL when there is no memory */
struct gfx_bounding_box *bounding_box_new(void);

static INLINE void bounding_box_delete(struct gfx_bounding_box *box)
{
   if (box)
      g_gfx_ops->bounding_box_delete(box);
}

/* The backend's memory for it; only where it supports one */
static INLINE bool bounding_box_initialize(struct gfx_bounding_box *box)
{
   return g_gfx_ops->bounding_box_initialize(box);
}

/* Whether the draws grow it */
void bounding_box_set_active(struct pixel_shader_manager *psm, bool active);
/* Before a draw that grows it: what the game wrote goes to the GPU */
void bounding_box_flush(void);
/* A value as the game reads and writes it; reading waits for the GPU */
u16 bounding_box_get(u32 index);
void bounding_box_set(u32 index, u16 value);
void bounding_box_do_state(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
