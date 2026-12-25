/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/BoundingBox.h"

#include <stdlib.h>

#include "Common/PointerWrap.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VideoConfigC.h"

struct gfx_bounding_box *g_bounding_box = NULL;

struct gfx_bounding_box *bounding_box_new(void)
{
   struct gfx_bounding_box *box = (struct gfx_bounding_box*)calloc(1, sizeof(*box));
   if (box)
      box->valid = true;
   return box;
}

/* Whether the GPU keeps it: else only what the game writes is read back */
static bool box_on_gpu(void)
{
   return g_ActiveConfig.bBBoxEnable && g_backend_info.bSupportsBBox;
}

void bounding_box_set_active(struct pixel_shader_manager *psm, bool active)
{
   g_bounding_box->active = active;
   psm_set_bounding_box_active(psm, active);
}

void bounding_box_flush(void)
{
   struct gfx_bounding_box *box = g_bounding_box;
   u32 start;

   if (!box_on_gpu())
      return;

   box->valid = false;

   /* each run of values written, in one call */
   for (start = 0; start < NUM_BBOX_VALUES; start++)
   {
      u32 end = start;
      while (end < NUM_BBOX_VALUES && box->dirty[end])
         box->dirty[end++] = false;
      if (end != start)
      {
         g_gfx_ops->bounding_box_write(box, start, box->values + start, end - start);
         start = end;
      }
   }
}

static void box_readback(struct gfx_bounding_box *box)
{
   s32 values[NUM_BBOX_VALUES];
   u32 i;

   g_gfx_ops->bounding_box_read(box, 0, NUM_BBOX_VALUES, values);

   /* Preserve dirty values, that way we don't need to sync. */
   for (i = 0; i < NUM_BBOX_VALUES; i++)
   {
      if (!box->dirty[i])
         box->values[i] = values[i];
   }
   box->valid = true;
}

u16 bounding_box_get(u32 index)
{
   struct gfx_bounding_box *box = g_bounding_box;

   if (index >= NUM_BBOX_VALUES)
      return 0;
   if (!box_on_gpu())
      return box->fallback[index];
   if (!box->valid)
      box_readback(box);
   return (u16)box->values[index];
}

void bounding_box_set(u32 index, u16 value)
{
   struct gfx_bounding_box *box = g_bounding_box;

   if (index >= NUM_BBOX_VALUES)
      return;
   if (!box_on_gpu())
   {
      box->fallback[index] = value;
      return;
   }
   if (box->valid && box->values[index] == value)
      return;
   box->values[index] = value;
   box->dirty[index] = true;
}

void bounding_box_do_state(struct pointer_wrap *p)
{
   struct gfx_bounding_box *box = g_bounding_box;
   /* We handle saving the backend values specially rather than reading them back and flushing them
    * so that we don't mess up the current cache state. Stored as a counted array. */
   s32 backend_values[NUM_BBOX_VALUES] = {0};
   u32 count = NUM_BBOX_VALUES;

   pointer_wrap_do(p, box->fallback, sizeof(box->fallback));
   pointer_wrap_do_bool(p, &box->active);
   pointer_wrap_do(p, box->values, sizeof(box->values));
   pointer_wrap_do(p, box->dirty, sizeof(box->dirty));
   pointer_wrap_do_bool(p, &box->valid);

   if (!pointer_wrap_is_read(p) && g_backend_info.bSupportsBBox)
      g_gfx_ops->bounding_box_read(box, 0, NUM_BBOX_VALUES, backend_values);
   POINTER_WRAP_DO(p, count);
   if (count != NUM_BBOX_VALUES)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, backend_values, sizeof(backend_values));
   if (pointer_wrap_is_read(p) && g_backend_info.bSupportsBBox)
      g_gfx_ops->bounding_box_write(box, 0, backend_values, NUM_BBOX_VALUES);
}
