/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/SWBoundingBox.h"

/* left, right, top and bottom */
static uint16_t s_coordinates[4];

void sw_bounding_box_update(uint16_t left, uint16_t right, uint16_t top, uint16_t bottom)
{
   if (left < s_coordinates[0])
      s_coordinates[0] = left;
   if (right > s_coordinates[1])
      s_coordinates[1] = right;
   if (top < s_coordinates[2])
      s_coordinates[2] = top;
   if (bottom > s_coordinates[3])
      s_coordinates[3] = bottom;
}

void sw_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values)
{
   uint32_t i;
   (void)self;
   for (i = 0; i < length; i++)
      values[i] = s_coordinates[index + i];
}

void sw_bounding_box_write(struct gfx_bounding_box *self, uint32_t index, const int32_t *values,
      uint32_t length)
{
   uint32_t i;
   (void)self;
   for (i = 0; i < length; i++)
      s_coordinates[index + i] = (uint16_t)values[i];
}
