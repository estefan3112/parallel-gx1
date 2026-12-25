/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTE_COMMON_DATA_REPORT_H
#define CORE_HW_WIIMOTE_COMMON_DATA_REPORT_H

/* What a Wii Remote's data reports have in them, by their id, the mode */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Matrix.h"

RETRO_BEGIN_DECLS

/* The most bytes of one after its id */
#define WM_DATA_REPORT_MAX 21

/* The offsets are from the byte after the id; a part of size 0 is not there */
typedef struct wm_data_layout
{
   uint8_t size;
   uint8_t has_buttons; /* in the first two bytes */
   uint8_t accel;       /* 0 for none */
   uint8_t ir_offset;
   uint8_t ir_size;
   uint8_t ir_format_offset; /* what of the camera's data it starts at */
   uint8_t ext_offset;
   uint8_t ext_size;
} wm_data_layout_t;

bool wm_is_data_mode(uint8_t mode);
/* Of a mode that is none, a report with nothing in it */
const wm_data_layout_t *wm_data_layout_of(uint8_t mode);

/* data is the report after its id. The buttons are WM_BUTTON_MASK's bits, 0 where it has none;
 * writing a part it does not have does nothing. */
uint16_t wm_data_buttons(const wm_data_layout_t *layout, const uint8_t *data);
void wm_data_set_buttons(const wm_data_layout_t *layout, uint8_t *data, uint16_t buttons);
/* 10 bits an axis */
void wm_data_set_accel(const wm_data_layout_t *layout, uint8_t *data,
      const common_vec3_u16_t *accel);

RETRO_END_DECLS

#endif
