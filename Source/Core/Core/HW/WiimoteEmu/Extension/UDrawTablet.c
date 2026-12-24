/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/UDrawTablet.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define BUTTON_ROCKER_UP 0x1
#define BUTTON_ROCKER_DOWN 0x2

typedef struct wm_udraw_tablet
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *stylus;
   cemu_group_t *touch;
} wm_udraw_tablet_t;

static const uint8_t udraw_tablet_id[6] = {0xff, 0x00, 0xa4, 0x20, 0x01, 0x12};

static const uint8_t udraw_tablet_button_bitmasks[2] = {
      BUTTON_ROCKER_UP,
      BUTTON_ROCKER_DOWN,
};

static const char *const udraw_tablet_button_names[2] = {
      "Rocker Up",
      "Rocker Down",
};

static void udraw_build_desired_state(wm_extension_t *extension,
                                      wm_desired_extension_state_t *target)
{
   wm_udraw_tablet_t *const ud = (wm_udraw_tablet_t *)extension;
   /* Pressure:
    * Min/Max values produced on my device: 0x08, 0xf2
    * We're just gonna assume it's an old sensor and use the full byte range:
    * Note: Pressure values are valid even when stylus is lifted. */
   const uint8_t max_pressure = 0xff;
   /* Stylus X/Y:
    * Min/Max X values (when touched) produced on my device: 0x4f, 0x7B3
    * Drawing area edge (approx) X values on my device: 0x56, 0x7a5
    * Min/Max Y values (when touched) produced on my device: 0x53, 0x5b4
    * Drawing area edge (approx) Y values on my device: 0x5e, 0x5a5 */

   /* Calibrated for "uDraw Studio: Instant Artist". */
   const uint16_t min_x = 0x56;
   const uint16_t max_x = 0x780;
   const uint16_t min_y = 0x65;
   const uint16_t max_y = 0x5a5;
   const double center_x = (max_x + min_x) / 2.0;
   const double center_y = (max_y + min_y) / 2.0;
   /* buttons 0 == pressed, 0x04 always unset */
   const uint8_t buttons_neutral_state = 0xfb;
   wm_udraw_tablet_data_t tablet_data;
   ControlState touch_state[2];
   /* Neutral (lifted) stylus state: */
   uint16_t stylus_x = 0xfff;
   uint16_t stylus_y = 0xfff;
   bool is_stylus_lifted;
   common_dvec2_t stylus_state;
   uint8_t buttons = 0;

   cemu_triggers_get_state(ud->touch, touch_state, 2);

   is_stylus_lifted = lround(touch_state[1]) != 0;

   stylus_state = cemu_reshape_state(ud->stylus, true);

   if (!is_stylus_lifted)
   {
      stylus_x = (uint16_t)(center_x + stylus_state.x * (max_x - center_x));
      stylus_y = (uint16_t)(center_y + stylus_state.y * (max_y - center_y));
   }

   /* Buttons: */
   cemu_buttons_get_state_u8(ud->buttons, &buttons, udraw_tablet_button_bitmasks);

   /* Bytes 0-2 are 0xff when stylus is lifted. X increases from left to right and Y from bottom
    * to top. */
   tablet_data.bytes[0] = (uint8_t)(stylus_x & 0xff);
   tablet_data.bytes[1] = (uint8_t)(stylus_y & 0xff);
   tablet_data.bytes[2] = (uint8_t)(((stylus_x >> 8) & 0xf) | ((stylus_y >> 8) & 0xf) << 4);
   tablet_data.bytes[3] = (uint8_t)(touch_state[0] * max_pressure);
   /* Always 0xff */
   tablet_data.bytes[4] = 0xff;
   /* Flip button bits */
   tablet_data.bytes[5] = (uint8_t)(buttons ^ buttons_neutral_state);

   target->type = WM_EXTENSION_UDRAW_TABLET;
   target->data.udraw_tablet = tablet_data;
}

static void udraw_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_udraw_tablet_t *const ud = (wm_udraw_tablet_t *)extension;
   wm_default_extension_update(
         &ud->base.reg,
         target->type == WM_EXTENSION_UDRAW_TABLET ? &target->data.udraw_tablet : NULL,
         sizeof(wm_udraw_tablet_data_t));
}

static void udraw_reset(wm_extension_t *extension)
{
   wm_udraw_tablet_t *const ud = (wm_udraw_tablet_t *)extension;

   wm_encrypted_extension_reset(extension);

   memcpy(ud->base.reg.identifier, udraw_tablet_id, sizeof(udraw_tablet_id));

   /* Both 0x20 and 0x30 calibration sections are just filled with 0xff on the real tablet: */
   memset(ud->base.reg.calibration, 0xff, sizeof(ud->base.reg.calibration));
}

static const wm_extension_ops_t udraw_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      udraw_reset,
      wm_encrypted_extension_do_state,
      udraw_build_desired_state,
      udraw_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_udraw_tablet_new(void)
{
   static const cemu_stick_gate_t square_gate = {CEMU_GATE_SQUARE, 1.0};
   wm_udraw_tablet_t *const ud = (wm_udraw_tablet_t *)calloc(1, sizeof(*ud));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!ud)
      abort();
   extension = &ud->base.base;
   wm_encrypted_extension_init(&ud->base, &udraw_ops, "uDraw", true);

   /* Buttons */
   ud->buttons = wm_extension_add_buttons(extension, "Buttons");
   for (i = 0; i < 2; i++)
   {
      cemu_group_add_input(ud->buttons, CEMU_TRANSLATE, udraw_tablet_button_names[i],
                           udraw_tablet_button_names[i]);
   }

   /* Stylus */
   group = cemu_group_alloc();
   cemu_analog_stick_init(group, "Stylus", "Stylus", &square_gate);
   ud->stylus = wm_extension_add_group(extension, group);

   /* Touch */
   group = cemu_group_alloc();
   cemu_triggers_init(group, "Touch");
   ud->touch = wm_extension_add_group(extension, group);
   cemu_group_add_input(ud->touch, CEMU_TRANSLATE, "Pressure", "Pressure");
   cemu_group_add_input(ud->touch, CEMU_TRANSLATE, "Lift", "Lift");

   return extension;
}

cemu_group_t *wm_udraw_tablet_get_group(wm_extension_t *extension, enum wm_udraw_tablet_group group)
{
   wm_udraw_tablet_t *const ud = (wm_udraw_tablet_t *)extension;
   switch (group)
   {
      case WM_UDRAW_TABLET_GROUP_BUTTONS:
         return ud->buttons;
      case WM_UDRAW_TABLET_GROUP_STYLUS:
         return ud->stylus;
      case WM_UDRAW_TABLET_GROUP_TOUCH:
         return ud->touch;
      default:
         return NULL;
   }
}
