/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Classic.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define PAD_RIGHT 0x80
#define PAD_DOWN 0x40
#define TRIGGER_L 0x20
#define BUTTON_MINUS 0x10
#define BUTTON_HOME 0x08
#define BUTTON_PLUS 0x04
#define TRIGGER_R 0x02
#define BUTTON_ZL 0x8000
#define BUTTON_B 0x4000
#define BUTTON_Y 0x2000
#define BUTTON_A 0x1000
#define BUTTON_X 0x0800
#define BUTTON_ZR 0x0400
#define PAD_LEFT 0x0200
#define PAD_UP 0x0100

#define LEFT_STICK_BITS 6
#define RIGHT_STICK_BITS 5
#define CAL_STICK_BITS 8

/* Typical value pulled from physical Classic Controller. */
#define STICK_GATE_RADIUS 0x61
#define CAL_STICK_CENTER 0x80
#define CAL_STICK_RADIUS 0x7f
#define CAL_STICK_RANGE 0xff

#define LEFT_STICK_CENTER (CAL_STICK_CENTER >> (CAL_STICK_BITS - LEFT_STICK_BITS))
#define LEFT_STICK_RANGE (CAL_STICK_RANGE >> (CAL_STICK_BITS - LEFT_STICK_BITS))
#define RIGHT_STICK_CENTER (CAL_STICK_CENTER >> (CAL_STICK_BITS - RIGHT_STICK_BITS))
#define RIGHT_STICK_RANGE (CAL_STICK_RANGE >> (CAL_STICK_BITS - RIGHT_STICK_BITS))

#define TRIGGER_RANGE 0x1F

typedef struct wm_classic
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *triggers;
   cemu_group_t *dpad;
   cemu_group_t *left_stick;
   cemu_group_t *right_stick;
} wm_classic_t;

static const uint8_t classic_id[6] = {0x00, 0x00, 0xa4, 0x20, 0x01, 0x01};

static const uint16_t classic_button_bitmasks[9] = {
      BUTTON_A,  BUTTON_B,     BUTTON_X,    BUTTON_Y,    BUTTON_ZL,
      BUTTON_ZR, BUTTON_MINUS, BUTTON_PLUS, BUTTON_HOME,
};

static const uint16_t classic_trigger_bitmasks[2] = {
      TRIGGER_L,
      TRIGGER_R,
};

static const uint16_t classic_dpad_bitmasks[4] = {
      PAD_UP,
      PAD_DOWN,
      PAD_LEFT,
      PAD_RIGHT,
};

static void classic_build_desired_state(wm_extension_t *extension,
                                        wm_desired_extension_state_t *target)
{
   wm_classic_t *const cc = (wm_classic_t *)extension;
   wm_classic_data_t classic_data;
   common_dvec2_t stick;
   uint8_t lx, ly, rx, ry, lt, rt;
   uint16_t buttons = 0;
   ControlState triggers[2] = {0, 0};

   /* left stick */
   stick = cemu_reshape_state(cc->left_stick, true);
   lx = (uint8_t)wm_map_float(stick.x, LEFT_STICK_CENTER, 0, LEFT_STICK_RANGE);
   ly = (uint8_t)wm_map_float(stick.y, LEFT_STICK_CENTER, 0, LEFT_STICK_RANGE);

   /* right stick */
   stick = cemu_reshape_state(cc->right_stick, true);
   rx = (uint8_t)wm_map_float(stick.x, RIGHT_STICK_CENTER, 0, RIGHT_STICK_RANGE);
   ry = (uint8_t)wm_map_float(stick.y, RIGHT_STICK_CENTER, 0, RIGHT_STICK_RANGE);

   /* triggers */
   cemu_mixed_triggers_get_state(cc->triggers, &buttons, classic_trigger_bitmasks, triggers, true);
   lt = (uint8_t)wm_map_float(triggers[0], 0, 0, TRIGGER_RANGE);
   rt = (uint8_t)wm_map_float(triggers[1], 0, 0, TRIGGER_RANGE);

   /* buttons and dpad */
   cemu_buttons_get_state_u16(cc->buttons, &buttons, classic_button_bitmasks);
   cemu_buttons_get_state_u16(cc->dpad, &buttons, classic_dpad_bitmasks);

   /* 6-bit left stick and the right stick's x bits 3-4 */
   classic_data.bytes[0] = (uint8_t)((lx & 0x3f) | ((rx >> 3) & 3) << 6);
   /* 6-bit left stick and the right stick's x bits 1-2 */
   classic_data.bytes[1] = (uint8_t)((ly & 0x3f) | ((rx >> 1) & 3) << 6);
   /* 5-bit right stick y, the left trigger's bits 3-4 and the right stick's x bit 0 */
   classic_data.bytes[2] = (uint8_t)((ry & 0x1f) | ((lt >> 3) & 3) << 5 | (rx & 1) << 7);
   /* 5-bit right trigger and the left trigger's bits 0-2 */
   classic_data.bytes[3] = (uint8_t)((rt & 0x1f) | (lt & 7) << 5);
   /* 0 == pressed. */
   buttons = (uint16_t)~buttons;
   classic_data.bytes[4] = (uint8_t)buttons;
   classic_data.bytes[5] = (uint8_t)(buttons >> 8);

   target->type = WM_EXTENSION_CLASSIC;
   target->data.classic = classic_data;
}

static void classic_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_classic_t *const cc = (wm_classic_t *)extension;
   wm_default_extension_update(&cc->base.reg,
                               target->type == WM_EXTENSION_CLASSIC ? &target->data.classic : NULL,
                               sizeof(wm_classic_data_t));
}

static void classic_reset(wm_extension_t *extension)
{
   wm_classic_t *const cc = (wm_classic_t *)extension;

   /* Build calibration data:
    * All values are to 8 bits of precision. */
   static const uint8_t calibration[16] = {
         /* Left Stick X max,min,center: */
         CAL_STICK_CENTER + STICK_GATE_RADIUS,
         CAL_STICK_CENTER - STICK_GATE_RADIUS,
         CAL_STICK_CENTER,
         /* Left Stick Y max,min,center: */
         CAL_STICK_CENTER + STICK_GATE_RADIUS,
         CAL_STICK_CENTER - STICK_GATE_RADIUS,
         CAL_STICK_CENTER,
         /* Right Stick X max,min,center: */
         CAL_STICK_CENTER + STICK_GATE_RADIUS,
         CAL_STICK_CENTER - STICK_GATE_RADIUS,
         CAL_STICK_CENTER,
         /* Right Stick Y max,min,center: */
         CAL_STICK_CENTER + STICK_GATE_RADIUS,
         CAL_STICK_CENTER - STICK_GATE_RADIUS,
         CAL_STICK_CENTER,
         /* Left/Right trigger neutrals. */
         0,
         0,
         /* 2 checksum bytes calculated below: */
         0x00,
         0x00,
   };

   wm_encrypted_extension_reset(extension);

   memcpy(cc->base.reg.identifier, classic_id, sizeof(classic_id));

   memcpy(cc->base.reg.calibration, calibration, sizeof(calibration));
   wm_update_calibration_checksum(cc->base.reg.calibration, sizeof(cc->base.reg.calibration),
                                  WM_EXTENSION_CALIBRATION_CHECKSUM_BYTES);
}

static const wm_extension_ops_t classic_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      classic_reset,
      wm_encrypted_extension_do_state,
      classic_build_desired_state,
      classic_update,
      wm_encrypted_extension_destroy,
};

static cemu_group_t *add_octagon_stick(wm_extension_t *extension, const char *name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, name, name,
                                  (ControlState)STICK_GATE_RADIUS / CAL_STICK_RADIUS);
   return wm_extension_add_group(extension, group);
}

wm_extension_t *wm_classic_new(void)
{
   static const char *const button_names[8] = {"A", "B", "X", "Y", "ZL", "ZR", "-", "+"};
   static const char *const trigger_names[4] = {"L", "R", "L-Analog", "R-Analog"};
   static const char *const named_directions[4] = {"Up", "Down", "Left", "Right"};
   wm_classic_t *const cc = (wm_classic_t *)calloc(1, sizeof(*cc));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!cc)
      abort();
   extension = &cc->base.base;
   wm_encrypted_extension_init(&cc->base, &classic_ops, "Classic", false);

   /* buttons */
   cc->buttons = wm_extension_add_buttons(extension, "Buttons");
   for (i = 0; i < 8; i++)
      cemu_group_add_input(cc->buttons, CEMU_DO_NOT_TRANSLATE, button_names[i], button_names[i]);
   cemu_group_add_input(cc->buttons, CEMU_DO_NOT_TRANSLATE, "Home", "HOME");

   /* sticks */
   cc->left_stick = add_octagon_stick(extension, "Left Stick");
   cc->right_stick = add_octagon_stick(extension, "Right Stick");

   /* triggers */
   group = cemu_group_alloc();
   cemu_mixed_triggers_init(group, "Triggers");
   cc->triggers = wm_extension_add_group(extension, group);
   for (i = 0; i < 4; i++)
      cemu_group_add_input(cc->triggers, CEMU_TRANSLATE, trigger_names[i], trigger_names[i]);

   /* dpad */
   cc->dpad = wm_extension_add_buttons(extension, "D-Pad");
   for (i = 0; i < 4; i++)
      cemu_group_add_input(cc->dpad, CEMU_TRANSLATE, named_directions[i], named_directions[i]);

   return extension;
}

cemu_group_t *wm_classic_get_group(wm_extension_t *extension, enum wm_classic_group group)
{
   wm_classic_t *const cc = (wm_classic_t *)extension;
   switch (group)
   {
      case WM_CLASSIC_GROUP_BUTTONS:
         return cc->buttons;
      case WM_CLASSIC_GROUP_TRIGGERS:
         return cc->triggers;
      case WM_CLASSIC_GROUP_DPAD:
         return cc->dpad;
      case WM_CLASSIC_GROUP_LEFT_STICK:
         return cc->left_stick;
      case WM_CLASSIC_GROUP_RIGHT_STICK:
         return cc->right_stick;
      default:
         return NULL;
   }
}
