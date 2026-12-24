/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Turntable.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define BUTTON_EUPHORIA 0x1000
#define BUTTON_L_GREEN 0x0800
#define BUTTON_L_RED 0x20
#define BUTTON_L_BLUE 0x8000
#define BUTTON_R_GREEN 0x2000
#define BUTTON_R_RED 0x02
#define BUTTON_R_BLUE 0x0400
#define BUTTON_MINUS 0x10
#define BUTTON_PLUS 0x04

#define STICK_BIT_COUNT 6
#define STICK_CENTER ((1 << STICK_BIT_COUNT) / 2)
#define STICK_RADIUS (STICK_CENTER - 1)
#define STICK_RANGE ((1 << STICK_BIT_COUNT) - 1)
/* TODO: Test real hardware. Is this accurate? */
#define STICK_GATE_RADIUS 0x16

#define TABLE_BIT_COUNT 6
#define TABLE_RANGE ((1 << TABLE_BIT_COUNT) / 2 - 1)

#define EFFECT_DIAL_BIT_COUNT 5
#define EFFECT_DIAL_CENTER ((1 << EFFECT_DIAL_BIT_COUNT) / 2)
#define EFFECT_DIAL_RANGE ((1 << EFFECT_DIAL_BIT_COUNT) - 1)

#define CROSSFADE_BIT_COUNT 4
#define CROSSFADE_CENTER ((1 << CROSSFADE_BIT_COUNT) / 2)
#define CROSSFADE_RANGE ((1 << CROSSFADE_BIT_COUNT) - 1)

typedef struct wm_turntable
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *stick;
   cemu_group_t *effect_dial;
   cemu_group_t *left_table;
   cemu_group_t *right_table;
   cemu_group_t *crossfade;
} wm_turntable_t;

static const uint8_t turntable_id[6] = {0x03, 0x00, 0xa4, 0x20, 0x01, 0x03};

static const uint16_t turntable_button_bitmasks[9] = {
      BUTTON_L_GREEN, BUTTON_L_RED, BUTTON_L_BLUE, BUTTON_R_GREEN,  BUTTON_R_RED,
      BUTTON_R_BLUE,  BUTTON_MINUS, BUTTON_PLUS,   BUTTON_EUPHORIA,
};

static const char *const turntable_button_names[6] = {
      "Green Left", "Red Left", "Blue Left", "Green Right", "Red Right", "Blue Right",
};

static void turntable_build_desired_state(wm_extension_t *extension,
                                          wm_desired_extension_state_t *target)
{
   wm_turntable_t *const tt = (wm_turntable_t *)extension;
   wm_turntable_data_t tt_data;
   common_dvec2_t stick_state;
   uint8_t sx, sy, dial, slider;
   int8_t ltable, rtable;
   uint16_t bt = 0;

   /* stick */
   stick_state = cemu_reshape_state(tt->stick, true);
   sx = (uint8_t)wm_map_float(stick_state.x, STICK_CENTER, 0, STICK_RANGE);
   sy = (uint8_t)wm_map_float(stick_state.y, STICK_CENTER, 0, STICK_RANGE);

   /* left table */
   ltable =
         (int8_t)wm_map_float(cemu_slider_get_state(tt->left_table), 0, -TABLE_RANGE, TABLE_RANGE);

   /* right table */
   rtable =
         (int8_t)wm_map_float(cemu_slider_get_state(tt->right_table), 0, -TABLE_RANGE, TABLE_RANGE);

   /* effect dial */
   dial = (uint8_t)wm_map_float(cemu_slider_get_state(tt->effect_dial), EFFECT_DIAL_CENTER, 0,
                                EFFECT_DIAL_RANGE);

   /* crossfade slider */
   slider = (uint8_t)wm_map_float(cemu_slider_get_state(tt->crossfade), CROSSFADE_CENTER, 0,
                                  CROSSFADE_RANGE);

   /* buttons */
   cemu_buttons_get_state_u16(tt->buttons, &bt, turntable_button_bitmasks);

   /* the left table's sign sits in the buttons' bit 0 */
   bt = (uint16_t)((bt & ~1) | ((ltable >> 5) & 1));

   /* flip button bits :/ */
   bt ^= (BUTTON_L_GREEN | BUTTON_L_RED | BUTTON_L_BLUE | BUTTON_R_GREEN | BUTTON_R_RED |
          BUTTON_R_BLUE | BUTTON_MINUS | BUTTON_PLUS | BUTTON_EUPHORIA);

   /* the 6-bit stick with the right table's bits 3-4 and 1-2 */
   tt_data.bytes[0] = (uint8_t)((sx & 0x3f) | ((rtable >> 3) & 3) << 6);
   tt_data.bytes[1] = (uint8_t)((sy & 0x3f) | ((rtable >> 1) & 3) << 6);
   /* the right table's bit 5, the crossfade, the dial's bits 3-4 and the right table's bit 0 */
   tt_data.bytes[2] = (uint8_t)(((rtable >> 5) & 1) | (slider & 0xf) << 1 | ((dial >> 3) & 3) << 5 |
                                (rtable & 1) << 7);
   /* the left table's bits 0-4 and the dial's bits 0-2 */
   tt_data.bytes[3] = (uint8_t)((ltable & 0x1f) | (dial & 7) << 5);
   tt_data.bytes[4] = (uint8_t)bt;
   tt_data.bytes[5] = (uint8_t)(bt >> 8);

   target->type = WM_EXTENSION_TURNTABLE;
   target->data.turntable = tt_data;
}

static void turntable_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_turntable_t *const tt = (wm_turntable_t *)extension;
   wm_default_extension_update(
         &tt->base.reg, target->type == WM_EXTENSION_TURNTABLE ? &target->data.turntable : NULL,
         sizeof(wm_turntable_data_t));
}

static void turntable_reset(wm_extension_t *extension)
{
   wm_turntable_t *const tt = (wm_turntable_t *)extension;

   wm_encrypted_extension_reset(extension);

   memcpy(tt->base.reg.identifier, turntable_id, sizeof(turntable_id));

   /* TODO: Is there calibration data? */
}

static const wm_extension_ops_t turntable_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      turntable_reset,
      wm_encrypted_extension_do_state,
      turntable_build_desired_state,
      turntable_update,
      wm_encrypted_extension_destroy,
};

static cemu_group_t *add_slider(wm_extension_t *extension, const char *name, const char *ui_name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_slider_init(group, name, ui_name);
   return wm_extension_add_group(extension, group);
}

wm_extension_t *wm_turntable_new(void)
{
   wm_turntable_t *const tt = (wm_turntable_t *)calloc(1, sizeof(*tt));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!tt)
      abort();
   extension = &tt->base.base;
   wm_encrypted_extension_init(&tt->base, &turntable_ops, "Turntable", false);

   /* buttons */
   tt->buttons = wm_extension_add_buttons(extension, "Buttons");
   for (i = 0; i < 6; i++)
   {
      cemu_group_add_input(tt->buttons, CEMU_TRANSLATE, turntable_button_names[i],
                           turntable_button_names[i]);
   }
   cemu_group_add_input(tt->buttons, CEMU_DO_NOT_TRANSLATE, "-", "-");
   cemu_group_add_input(tt->buttons, CEMU_DO_NOT_TRANSLATE, "+", "+");

   /* i18n: This button name refers to a gameplay element in DJ Hero */
   cemu_group_add_input(tt->buttons, CEMU_TRANSLATE, "Euphoria", "Euphoria");

   /* turntables
    * i18n: "Table" refers to a turntable */
   tt->left_table = add_slider(extension, "Table Left", "Left Table");
   tt->right_table = add_slider(extension, "Table Right", "Right Table");

   /* stick */
   group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, "Stick", "Stick",
                                  (ControlState)STICK_GATE_RADIUS / STICK_RADIUS);
   tt->stick = wm_extension_add_group(extension, group);

   /* effect dial */
   tt->effect_dial = add_slider(extension, "Effect", "Effect");

   /* crossfade */
   tt->crossfade = add_slider(extension, "Crossfade", "Crossfade");

   return extension;
}

cemu_group_t *wm_turntable_get_group(wm_extension_t *extension, enum wm_turntable_group group)
{
   wm_turntable_t *const tt = (wm_turntable_t *)extension;
   switch (group)
   {
      case WM_TURNTABLE_GROUP_BUTTONS:
         return tt->buttons;
      case WM_TURNTABLE_GROUP_STICK:
         return tt->stick;
      case WM_TURNTABLE_GROUP_EFFECT_DIAL:
         return tt->effect_dial;
      case WM_TURNTABLE_GROUP_LEFT_TABLE:
         return tt->left_table;
      case WM_TURNTABLE_GROUP_RIGHT_TABLE:
         return tt->right_table;
      case WM_TURNTABLE_GROUP_CROSSFADE:
         return tt->crossfade;
      default:
         return NULL;
   }
}
