/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/DrawsomeTablet.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

typedef struct wm_drawsome_tablet
{
   wm_encrypted_extension_t base;
   cemu_group_t *stylus;
   cemu_group_t *touch;
} wm_drawsome_tablet_t;

static const uint8_t drawsome_tablet_id[6] = {0xff, 0x00, 0xa4, 0x20, 0x00, 0x13};

static void drawsome_build_desired_state(wm_extension_t *extension,
                                         wm_desired_extension_state_t *target)
{
   wm_drawsome_tablet_t *const ds = (wm_drawsome_tablet_t *)extension;
   wm_drawsome_tablet_data_t *const tablet_data = &target->data.drawsome_tablet;

   /* Stylus X/Y (calibrated values): */
   const uint16_t min_x = 0x0000;
   const uint16_t max_x = 0x27ff;

   /* Note: While 0x15ff seems to be the ideal calibrated value,
    * the "Drawsome" game expects you to go "off screen" a bit to access some menu items. */
   const uint16_t min_y = 0x15ff + 0x100;
   const uint16_t max_y = 0x00;

   const uint16_t center_x = (max_x + min_x + 1) / 2;
   const uint16_t center_y = (max_y + min_y + 1) / 2;

   const uint8_t neutral_status = 0x8;
   const uint8_t pen_lifted_bit = 0x10;

   /* Pressure (0 - 0x7ff): */
   const uint16_t max_pressure = 0x7ff;

   common_dvec2_t stylus_state;
   uint16_t stylus_x;
   uint16_t stylus_y;
   ControlState touch_state[2];
   bool is_stylus_lifted;
   uint8_t status;
   uint16_t pressure;

   target->type = WM_EXTENSION_DRAWSOME_TABLET;
   memset(tablet_data, 0, sizeof(*tablet_data));

   stylus_state = cemu_reshape_state(ds->stylus, true);
   stylus_x = (uint16_t)wm_map_float(stylus_state.x, center_x, min_x, max_x);
   stylus_y = (uint16_t)wm_map_float(-stylus_state.y, center_y, max_y, min_y);

   /* Pen X/Y is little endian. */
   tablet_data->bytes[0] = (uint8_t)stylus_x;
   tablet_data->bytes[1] = (uint8_t)(stylus_x >> 8);
   tablet_data->bytes[2] = (uint8_t)stylus_y;
   tablet_data->bytes[3] = (uint8_t)(stylus_y >> 8);

   cemu_triggers_get_state(ds->touch, touch_state, 2);

   /* Note: Pen X/Y holds the last value when the pen is lifted. */
   is_stylus_lifted = lround(touch_state[1]) != 0;

   status = neutral_status;
   if (is_stylus_lifted)
      status |= pen_lifted_bit;

   pressure = (uint16_t)wm_map_float(touch_state[0], 0, 0, max_pressure);
   tablet_data->bytes[4] = (uint8_t)pressure;
   /* pressure's bits 8-10 under the 5-bit status */
   tablet_data->bytes[5] = (uint8_t)(((pressure >> 8) & 7) | (status & 0x1f) << 3);
}

static void drawsome_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_drawsome_tablet_t *const ds = (wm_drawsome_tablet_t *)extension;
   wm_default_extension_update(
         &ds->base.reg,
         target->type == WM_EXTENSION_DRAWSOME_TABLET ? &target->data.drawsome_tablet : NULL,
         sizeof(wm_drawsome_tablet_data_t));
}

static void drawsome_reset(wm_extension_t *extension)
{
   wm_drawsome_tablet_t *const ds = (wm_drawsome_tablet_t *)extension;

   wm_encrypted_extension_reset(extension);

   memcpy(ds->base.reg.identifier, drawsome_tablet_id, sizeof(drawsome_tablet_id));

   /* Assuming calibration data is 0xff filled. */
   memset(ds->base.reg.calibration, 0xff, sizeof(ds->base.reg.calibration));
}

static const wm_extension_ops_t drawsome_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      drawsome_reset,
      wm_encrypted_extension_do_state,
      drawsome_build_desired_state,
      drawsome_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_drawsome_tablet_new(void)
{
   static const cemu_stick_gate_t square_gate = {CEMU_GATE_SQUARE, 1.0};
   wm_drawsome_tablet_t *const ds = (wm_drawsome_tablet_t *)calloc(1, sizeof(*ds));
   wm_extension_t *extension;
   cemu_group_t *group;

   if (!ds)
      abort();
   extension = &ds->base.base;
   /* i18n: The "Drawsome" (combination of "Draw" and "Awesome") tablet wiimote extension by
    * Ubisoft. */
   wm_encrypted_extension_init(&ds->base, &drawsome_ops, "Drawsome", true);

   /* Stylus */
   group = cemu_group_alloc();
   cemu_analog_stick_init(group, "Stylus", "Stylus", &square_gate);
   ds->stylus = wm_extension_add_group(extension, group);

   /* Touch */
   group = cemu_group_alloc();
   cemu_triggers_init(group, "Touch");
   ds->touch = wm_extension_add_group(extension, group);
   cemu_group_add_input(ds->touch, CEMU_TRANSLATE, "Pressure", "Pressure");
   cemu_group_add_input(ds->touch, CEMU_TRANSLATE, "Lift", "Lift");

   return extension;
}

cemu_group_t *wm_drawsome_tablet_get_group(wm_extension_t *extension,
                                           enum wm_drawsome_tablet_group group)
{
   wm_drawsome_tablet_t *const ds = (wm_drawsome_tablet_t *)extension;
   switch (group)
   {
      case WM_DRAWSOME_TABLET_GROUP_STYLUS:
         return ds->stylus;
      case WM_DRAWSOME_TABLET_GROUP_TOUCH:
         return ds->touch;
      default:
         return NULL;
   }
}
