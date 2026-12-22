/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Guitar.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "InputCommon/ControlReference/ControlReferenceC.h"

#define BUTTON_PLUS 0x04
#define BUTTON_MINUS 0x10
#define BAR_DOWN 0x40
#define BAR_UP 0x0100
#define FRET_YELLOW 0x0800
#define FRET_GREEN 0x1000
#define FRET_BLUE 0x2000
#define FRET_RED 0x4000
#define FRET_ORANGE 0x8000

#define STICK_CENTER 0x20
#define STICK_RADIUS 0x1f
#define STICK_RANGE 0x3f
/* TODO: Test real hardware. Is this accurate? */
#define STICK_GATE_RADIUS 0x16

typedef struct wm_guitar
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *frets;
   cemu_group_t *strum;
   cemu_group_t *whammy;
   cemu_group_t *stick;
   cemu_group_t *slider_bar;
} wm_guitar_t;

/* Values determined using a PS3 Guitar Hero 5 controller, which maps the touchbar to Zr on
 * Windows. Sorted by slider value: the first entry at or above the slider position wins. */
static const ControlState s_slider_bar_values[] = {-0.4375,  -0.097656, 0.0,
                                                   0.203125, 0.578125,  1.0};
static const uint8_t s_slider_bar_control_codes[] = {
      0x04, /* top fret */
      0x0A, /* second fret */
      0x0F, /* not touching */
      0x12, /* third fret */
      0x17, /* fourth fret */
      0x1F, /* bottom fret */
};

static uint8_t slider_bar_control_code(ControlState value)
{
   const int count = (int)(sizeof(s_slider_bar_values) / sizeof(s_slider_bar_values[0]));
   int i;
   for (i = 0; i < count - 1; i++)
   {
      if (s_slider_bar_values[i] >= value)
         break;
   }
   return s_slider_bar_control_codes[i];
}

static const uint8_t guitar_id[6] = {0x00, 0x00, 0xa4, 0x20, 0x01, 0x03};

static const uint16_t guitar_fret_bitmasks[5] = {
      FRET_GREEN, FRET_RED, FRET_YELLOW, FRET_BLUE, FRET_ORANGE,
};

static const char *const guitar_fret_names[5] = {
      "Green", "Red", "Yellow", "Blue", "Orange",
};

static const uint16_t guitar_button_bitmasks[2] = {
      BUTTON_MINUS,
      BUTTON_PLUS,
};

static const uint16_t guitar_strum_bitmasks[2] = {
      BAR_UP,
      BAR_DOWN,
};

static void guitar_build_desired_state(wm_extension_t *extension,
                                       wm_desired_extension_state_t *target)
{
   wm_guitar_t *const gt = (wm_guitar_t *)extension;
   wm_guitar_data_t guitar_data;
   common_dvec2_t stick_state;
   uint8_t sb;
   ControlState whammy_state;
   uint16_t bt = 0;

   /* stick */
   stick_state = cemu_reshape_state(gt->stick, true);
   guitar_data.bytes[0] =
         (uint8_t)(wm_map_float(stick_state.x, STICK_CENTER, 0, STICK_RANGE) & 0x3f);
   guitar_data.bytes[1] =
         (uint8_t)(wm_map_float(stick_state.y, STICK_CENTER, 0, STICK_RANGE) & 0x3f);

   /* slider bar */
   if (control_ref_bound_count(&gt->slider_bar->controls[0]->ref) &&
       control_ref_bound_count(&gt->slider_bar->controls[1]->ref))
   {
      sb = slider_bar_control_code(cemu_slider_get_state(gt->slider_bar));
   }
   else
   {
      /* if user has not mapped controls for slider bar, tell game it's untouched */
      sb = 0x0F;
   }
   guitar_data.bytes[2] = (uint8_t)(sb & 0x1f);

   /* whammy bar */
   cemu_triggers_get_state(gt->whammy, &whammy_state, 1);
   guitar_data.bytes[3] = (uint8_t)(wm_map_float(whammy_state, 0, 0, 0x1F) & 0x1f);

   /* buttons */
   cemu_buttons_get_state_u16(gt->buttons, &bt, guitar_button_bitmasks);
   /* frets */
   cemu_buttons_get_state_u16(gt->frets, &bt, guitar_fret_bitmasks);
   /* strum */
   cemu_buttons_get_state_u16(gt->strum, &bt, guitar_strum_bitmasks);

   /* flip button bits */
   bt ^= 0xFFFF;
   guitar_data.bytes[4] = (uint8_t)bt;
   guitar_data.bytes[5] = (uint8_t)(bt >> 8);

   target->type = WM_EXTENSION_GUITAR;
   target->data.guitar = guitar_data;
}

static void guitar_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_guitar_t *const gt = (wm_guitar_t *)extension;
   wm_default_extension_update(&gt->base.reg,
                               target->type == WM_EXTENSION_GUITAR ? &target->data.guitar : NULL,
                               sizeof(wm_guitar_data_t));
}

static void guitar_reset(wm_extension_t *extension)
{
   wm_guitar_t *const gt = (wm_guitar_t *)extension;

   wm_encrypted_extension_reset(extension);

   memcpy(gt->base.reg.identifier, guitar_id, sizeof(guitar_id));

   /* TODO: Is there calibration data? */
}

static const wm_extension_ops_t guitar_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      guitar_reset,
      wm_encrypted_extension_do_state,
      guitar_build_desired_state,
      guitar_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_guitar_new(void)
{
   wm_guitar_t *const gt = (wm_guitar_t *)calloc(1, sizeof(*gt));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!gt)
      abort();
   extension = &gt->base.base;
   wm_encrypted_extension_init(&gt->base, &guitar_ops, "Guitar", false);

   /* frets */
   gt->frets = wm_extension_add_buttons(extension, "Frets");
   for (i = 0; i < 5; i++)
      cemu_group_add_input(gt->frets, CEMU_TRANSLATE, guitar_fret_names[i], guitar_fret_names[i]);

   /* strum */
   gt->strum = wm_extension_add_buttons(extension, "Strum");
   cemu_group_add_input(gt->strum, CEMU_TRANSLATE, "Up", "Up");
   cemu_group_add_input(gt->strum, CEMU_TRANSLATE, "Down", "Down");

   /* buttons */
   gt->buttons = wm_extension_add_buttons(extension, "Buttons");
   cemu_group_add_input(gt->buttons, CEMU_DO_NOT_TRANSLATE, "-", "-");
   cemu_group_add_input(gt->buttons, CEMU_DO_NOT_TRANSLATE, "+", "+");

   /* stick */
   group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, "Stick", "Stick",
                                  (ControlState)STICK_GATE_RADIUS / STICK_RADIUS);
   gt->stick = wm_extension_add_group(extension, group);

   /* whammy */
   group = cemu_group_alloc();
   cemu_triggers_init(group, "Whammy");
   gt->whammy = wm_extension_add_group(extension, group);
   cemu_group_add_input(gt->whammy, CEMU_TRANSLATE, "Bar", "Bar");

   /* slider bar */
   group = cemu_group_alloc();
   cemu_slider_init(group, "Slider Bar", "Slider Bar");
   gt->slider_bar = wm_extension_add_group(extension, group);

   return extension;
}

cemu_group_t *wm_guitar_get_group(wm_extension_t *extension, enum wm_guitar_group group)
{
   wm_guitar_t *const gt = (wm_guitar_t *)extension;
   switch (group)
   {
      case WM_GUITAR_GROUP_BUTTONS:
         return gt->buttons;
      case WM_GUITAR_GROUP_FRETS:
         return gt->frets;
      case WM_GUITAR_GROUP_STRUM:
         return gt->strum;
      case WM_GUITAR_GROUP_WHAMMY:
         return gt->whammy;
      case WM_GUITAR_GROUP_STICK:
         return gt->stick;
      case WM_GUITAR_GROUP_SLIDER_BAR:
         return gt->slider_bar;
      default:
         return NULL;
   }
}
