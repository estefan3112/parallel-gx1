/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Shinkansen.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "InputCommon/ControlReference/ControlReferenceC.h"

typedef struct wm_shinkansen
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *levers;
   cemu_group_t *led;
} wm_shinkansen_t;

/* TODO: check this (only the last byte is known good) */
static const uint8_t shinkansen_id[6] = {0x00, 0x00, 0xa4, 0x20, 0x01, 0x10};

static void shinkansen_build_desired_state(wm_extension_t *extension,
                                           wm_desired_extension_state_t *target)
{
   /* The game requires these specific values, all other values are treated like 0/255 (which are
    * guesses). */
   static const uint8_t brake_values[] = {0, 53, 79, 105, 132, 159, 187, 217, 250};
   static const uint8_t power_values[] = {255, 229, 208, 189, 170, 153, 135,
                                          118, 101, 85,  68,  51,  35,  17};
   /* Note: This currently assumes a little-endian host. */
   static const uint16_t button_bitmasks[] = {
         0x0100, /* Up */
         0x0040, /* Down */
         0x0200, /* Left */
         0x0080, /* Right */
         0x2000, /* A */
         0x4000, /* B */
         0x1000, /* C */
         0x0800, /* D */
         0x0010, /* Select */
         0x0004, /* Start */
   };
   wm_shinkansen_t *const sk = (wm_shinkansen_t *)extension;
   wm_shinkansen_desired_state_t *const state = &target->data.shinkansen;
   ControlState analog[2];

   target->type = WM_EXTENSION_SHINKANSEN;
   memset(state, 0, sizeof(*state));

   cemu_triggers_get_state(sk->levers, analog, 2);

   state->brake = brake_values[(int)wm_map_float(analog[0], 0, 0, (int)(sizeof(brake_values) - 1))];
   state->power = power_values[(int)wm_map_float(analog[1], 0, 0, (int)(sizeof(power_values) - 1))];

   cemu_buttons_get_state_u16(sk->buttons, &state->buttons, button_bitmasks);
}

static void shinkansen_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_shinkansen_t *const sk = (wm_shinkansen_t *)extension;
   uint8_t *const data = sk->base.reg.controller_data;
   wm_shinkansen_desired_state_t desired_state;
   uint16_t buttons;

   if (target->type == WM_EXTENSION_SHINKANSEN)
   {
      desired_state = target->data.shinkansen;
   }
   else
   {
      desired_state.brake = 0;
      desired_state.power = 255;
      desired_state.buttons = 0;
   }

   /* 8 bytes of data: 2 unknown, brake, power, 2 unknown and the buttons, little endian */
   buttons = (uint16_t)(desired_state.buttons ^ 0xFFFF);
   memset(data, 0, 8);
   data[2] = desired_state.brake;
   data[3] = desired_state.power;
   data[6] = (uint8_t)buttons;
   data[7] = (uint8_t)(buttons >> 8);

   control_ref_state(&sk->led->controls[0]->ref, sk->base.reg.identifier[1]);
}

static void shinkansen_reset(wm_extension_t *extension)
{
   wm_shinkansen_t *const sk = (wm_shinkansen_t *)extension;

   wm_encrypted_extension_reset(extension);

   memset(&sk->base.reg, 0, sizeof(sk->base.reg));
   memcpy(sk->base.reg.identifier, shinkansen_id, sizeof(shinkansen_id));
   memset(sk->base.reg.calibration, 0xff, sizeof(sk->base.reg.calibration));
}

static const wm_extension_ops_t shinkansen_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      shinkansen_reset,
      wm_encrypted_extension_do_state,
      shinkansen_build_desired_state,
      shinkansen_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_shinkansen_new(void)
{
   static const char *const translated_buttons[4] = {"Up", "Down", "Left", "Right"};
   static const char *const letter_buttons[4] = {"A", "B", "C", "D"};
   wm_shinkansen_t *const sk = (wm_shinkansen_t *)calloc(1, sizeof(*sk));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!sk)
      abort();
   extension = &sk->base.base;
   wm_encrypted_extension_init(&sk->base, &shinkansen_ops, "Shinkansen", true);

   /* Button layout on the controller:
    *
    *    Up      Select Start   D
    * Left Right              A   C
    *   Down                    B
    */
   sk->buttons = wm_extension_add_buttons(extension, "Buttons");
   for (i = 0; i < 4; i++)
   {
      cemu_group_add_input(sk->buttons, CEMU_TRANSLATE, translated_buttons[i],
                           translated_buttons[i]);
   }
   for (i = 0; i < 4; i++)
   {
      cemu_group_add_input(sk->buttons, CEMU_DO_NOT_TRANSLATE, letter_buttons[i],
                           letter_buttons[i]);
   }
   cemu_group_add_input(sk->buttons, CEMU_TRANSLATE, "SELECT", "SELECT");
   cemu_group_add_input(sk->buttons, CEMU_TRANSLATE, "START", "START");

   /* For easier axis mapping the right lever is inverted in Dolphin,
    * so that the train coasts when no trigger is squeezed. */
   group = cemu_group_alloc();
   cemu_triggers_init(group, "Levers");
   sk->levers = wm_extension_add_group(extension, group);
   cemu_group_add_input(sk->levers, CEMU_TRANSLATE, "L", "L");
   cemu_group_add_input(sk->levers, CEMU_TRANSLATE, "R", "R");

   /* i18n: Noun. This is used as a label for a control group that represents lights on
    * controllers. */
   sk->led = cemu_group_new("Light", "Light", CEMU_GROUP_OTHER, CEMU_ALWAYS_ENABLED);
   cemu_container_add_group(&extension->container, sk->led);
   /* i18n: A light on the Shinkansen controller that lights up when the train doors are locked.
    * Labeled 戸じめ (in Japanese) on the actual controller. */
   cemu_group_add_output(sk->led, CEMU_TRANSLATE, "Doors Locked");

   return extension;
}

cemu_group_t *wm_shinkansen_get_group(wm_extension_t *extension, enum wm_shinkansen_group group)
{
   wm_shinkansen_t *const sk = (wm_shinkansen_t *)extension;
   switch (group)
   {
      case WM_SHINKANSEN_GROUP_LEVERS:
         return sk->levers;
      case WM_SHINKANSEN_GROUP_BUTTONS:
         return sk->buttons;
      case WM_SHINKANSEN_GROUP_LIGHT:
         return sk->led;
      default:
         return NULL;
   }
}
