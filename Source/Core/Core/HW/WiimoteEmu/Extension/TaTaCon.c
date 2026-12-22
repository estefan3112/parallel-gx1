/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/TaTaCon.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define CENTER_LEFT 0x40
#define CENTER_RIGHT 0x10
#define RIM_LEFT 0x20
#define RIM_RIGHT 0x08

typedef struct wm_tatacon
{
   wm_encrypted_extension_t base;
   cemu_group_t *center;
   cemu_group_t *rim;
} wm_tatacon_t;

static const uint8_t tatacon_id[6] = {0x00, 0x00, 0xa4, 0x20, 0x01, 0x11};

static const uint8_t center_bitmasks[2] = {
      CENTER_LEFT,
      CENTER_RIGHT,
};

static const uint8_t rim_bitmasks[2] = {
      RIM_LEFT,
      RIM_RIGHT,
};

static const char *const position_names[2] = {
      "Left",
      "Right",
};

static void tatacon_build_desired_state(wm_extension_t *extension,
                                        wm_desired_extension_state_t *target)
{
   wm_tatacon_t *const tc = (wm_tatacon_t *)extension;
   wm_tatacon_desired_state_t tatacon_data;

   tatacon_data.state = 0;
   cemu_buttons_get_state_u8(tc->center, &tatacon_data.state, center_bitmasks);
   cemu_buttons_get_state_u8(tc->rim, &tatacon_data.state, rim_bitmasks);

   target->type = WM_EXTENSION_TATACON;
   target->data.tatacon = tatacon_data;
}

static void tatacon_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_tatacon_t *const tc = (wm_tatacon_t *)extension;
   uint8_t state = 0;

   if (target->type == WM_EXTENSION_TATACON)
      state = target->data.tatacon.state;

   /* Flip button bits. The 6 bytes of data: 5 unused, then the state. */
   tc->base.reg.controller_data[5] = (uint8_t)(state ^ 0xff);
}

static void tatacon_reset(wm_extension_t *extension)
{
   wm_tatacon_t *const tc = (wm_tatacon_t *)extension;

   wm_encrypted_extension_reset(extension);

   memset(&tc->base.reg, 0, sizeof(tc->base.reg));
   memcpy(tc->base.reg.identifier, tatacon_id, sizeof(tatacon_id));

   /* Assuming calibration is 0xff filled like every other 3rd-party extension. */
   memset(tc->base.reg.calibration, 0xff, sizeof(tc->base.reg.calibration));
}

static const wm_extension_ops_t tatacon_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      tatacon_reset,
      wm_encrypted_extension_do_state,
      tatacon_build_desired_state,
      tatacon_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_tatacon_new(void)
{
   wm_tatacon_t *const tc = (wm_tatacon_t *)calloc(1, sizeof(*tc));
   wm_extension_t *extension;
   int i;

   if (!tc)
      abort();
   extension = &tc->base.base;
   /* i18n: The drum controller used in "Taiko no Tatsujin" games. Also known as a "TaTaCon". */
   wm_encrypted_extension_init(&tc->base, &tatacon_ops, "TaTaCon", true);

   /* i18n: Refers to the "center" of a TaTaCon drum. */
   tc->center = wm_extension_add_buttons(extension, "Center");
   for (i = 0; i < 2; i++)
      cemu_group_add_input(tc->center, CEMU_TRANSLATE, position_names[i], position_names[i]);

   /* i18n: Refers to the "rim" of a TaTaCon drum. */
   tc->rim = wm_extension_add_buttons(extension, "Rim");
   for (i = 0; i < 2; i++)
      cemu_group_add_input(tc->rim, CEMU_TRANSLATE, position_names[i], position_names[i]);

   return extension;
}

cemu_group_t *wm_tatacon_get_group(wm_extension_t *extension, enum wm_tatacon_group group)
{
   wm_tatacon_t *const tc = (wm_tatacon_t *)extension;
   switch (group)
   {
      case WM_TATACON_GROUP_CENTER:
         return tc->center;
      case WM_TATACON_GROUP_RIM:
         return tc->rim;
      default:
         return NULL;
   }
}
