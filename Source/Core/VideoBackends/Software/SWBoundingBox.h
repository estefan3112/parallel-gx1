/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The bounding box, which the TEV grows by each pixel it draws */
#ifndef VIDEOBACKENDS_SOFTWARE_SWBOUNDINGBOX_H
#define VIDEOBACKENDS_SOFTWARE_SWBOUNDINGBOX_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct gfx_bounding_box;

void sw_bounding_box_update(uint16_t left, uint16_t right, uint16_t top, uint16_t bottom);

/* What the backend interface calls */
void sw_bounding_box_read(
      struct gfx_bounding_box *self, uint32_t index, uint32_t length, int32_t *values);
void sw_bounding_box_write(
      struct gfx_bounding_box *self, uint32_t index, const int32_t *values, uint32_t length);

RETRO_END_DECLS

#endif
