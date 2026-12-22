/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Drums.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define BUTTON_PLUS 0x04
#define BUTTON_MINUS 0x10

/* FYI: The hi-hat pedal sets no bits here. */
#define PAD_BASS 0x04
#define PAD_BLUE 0x08
#define PAD_GREEN 0x10
#define PAD_YELLOW 0x20
#define PAD_RED 0x40
#define PAD_ORANGE 0x80

/* Note: My hardware's octagon stick produced the complete range of values (0 - 0x3f)
 * It also had perfect center values of 0x20 with absolutely no "play". */
#define GATE_RADIUS 1.0
#define STICK_MIN 0x00
#define STICK_CENTER 0x20
#define STICK_MAX 0x3f

/* For which "pad" the velocity data is for. */
#define VELOCITY_ID_NONE 0x7f
#define VELOCITY_ID_BASS 0x5b
/* TODO: Implement HiHatPedal (0x1b). */
#define VELOCITY_ID_RED 0x59
#define VELOCITY_ID_YELLOW 0x51
#define VELOCITY_ID_BLUE 0x4f
#define VELOCITY_ID_ORANGE 0x4e
#define VELOCITY_ID_GREEN 0x52

#define NUM_PADS 6

typedef struct wm_drums
{
   wm_encrypted_extension_t base;
   cemu_group_t *buttons;
   cemu_group_t *pads;
   cemu_group_t *stick;

   cemu_setting_value_t hit_strength_setting;

   /* Holds previous user input state to watch for "new" hits. */
   uint8_t prev_pad_input;
   /* Holds new drum pad hits that still need velocity data to be sent. */
   uint8_t new_pad_hits;
   /* Holds how many more frames to send each drum-pad bit. */
   uint8_t pad_remaining_frames[NUM_PADS];
} wm_drums_t;

static const uint8_t drums_id[6] = {0x01, 0x00, 0xa4, 0x20, 0x01, 0x03};

static const uint8_t drum_pad_bitmasks[NUM_PADS] = {
      PAD_RED, PAD_YELLOW, PAD_BLUE, PAD_ORANGE, PAD_GREEN, PAD_BASS,
};

static const char *const drum_pad_names[NUM_PADS] = {
      "Red", "Yellow", "Blue", "Orange", "Green", "Bass",
};

static const uint8_t drum_pad_velocity_ids[NUM_PADS] = {
      VELOCITY_ID_RED,    VELOCITY_ID_YELLOW, VELOCITY_ID_BLUE,
      VELOCITY_ID_ORANGE, VELOCITY_ID_GREEN,  VELOCITY_ID_BASS,
};

static const uint8_t drum_button_bitmasks[2] = {
      BUTTON_MINUS,
      BUTTON_PLUS,
};

static void drums_build_desired_state(wm_extension_t *extension,
                                      wm_desired_extension_state_t *target)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;
   wm_drums_desired_state_t *const state = &target->data.drums;
   common_dvec2_t stick_state;

   target->type = WM_EXTENSION_DRUMS;
   memset(state, 0, sizeof(*state));

   stick_state = cemu_reshape_state(dr->stick, true);
   state->stick_x = (uint8_t)wm_map_float(stick_state.x, STICK_CENTER, STICK_MIN, STICK_MAX);
   state->stick_y = (uint8_t)wm_map_float(stick_state.y, STICK_CENTER, STICK_MIN, STICK_MAX);

   state->buttons = 0;
   cemu_buttons_get_state_u8(dr->buttons, &state->buttons, drum_button_bitmasks);

   state->drum_pads = 0;
   cemu_buttons_get_state_u8(dr->pads, &state->drum_pads, drum_pad_bitmasks);

   state->softness =
         (uint8_t)(0x7F - lround(cemu_setting_get_double(&dr->hit_strength_setting) * 0x7F / 100));
}

static void drums_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;
   wm_drums_desired_state_t desired_state;
   uint8_t velocity = 0x7F;
   uint8_t velocity_id = VELOCITY_ID_NONE;
   /* 1 with no velocity data and 0 when velocity data is present. */
   uint8_t no_velocity_data = 1;
   uint8_t buttons;
   uint8_t drum_pads = 0;
   uint8_t current_pad_input;
   uint8_t *const data = dr->base.reg.controller_data;
   size_t i;

   if (target->type == WM_EXTENSION_DRUMS)
   {
      desired_state = target->data.drums;
   }
   else
   {
      /* Set a sane default */
      desired_state.stick_x = STICK_CENTER;
      desired_state.stick_y = STICK_CENTER;
      desired_state.buttons = 0;
      desired_state.drum_pads = 0;
      desired_state.softness = 0x7F;
   }

   /* Drum pads. */
   current_pad_input = desired_state.drum_pads;
   dr->new_pad_hits |= ~dr->prev_pad_input & current_pad_input;
   dr->prev_pad_input = current_pad_input;

   /* Figure out which velocity id to send. (needs to be sent once for each newly hit drum-pad) */
   for (i = 0; i != NUM_PADS; ++i)
   {
      const uint8_t drum_pad = drum_pad_bitmasks[i];
      if (dr->new_pad_hits & drum_pad)
      {
         /* A drum-pad hit causes the relevant bit to be triggered for the next 10 frames. */
         const uint8_t hit_frame_count = 10;

         /* Clear the bit so velocity data is not sent again until the next hit. */
         dr->new_pad_hits &= ~drum_pad;

         velocity_id = drum_pad_velocity_ids[i];
         no_velocity_data = 0;

         velocity = desired_state.softness;

         dr->pad_remaining_frames[i] = hit_frame_count;

         break;
      }
   }

   /* Figure out which drum-pad bits to send.
    * Note: Relevant bits are not set until after velocity data has been sent.
    * My drums never exposed simultaneous hits. One pad bit was always sent before the other. */
   for (i = 0; i != NUM_PADS; ++i)
   {
      if (dr->pad_remaining_frames[i] != 0)
      {
         drum_pads |= drum_pad_bitmasks[i];
         --dr->pad_remaining_frames[i];
      }
   }

   /* Button bits hold the velocity's bits 0 and 1 at bits 0 and 7. */
   buttons =
         (uint8_t)((desired_state.buttons & 0x7e) | (velocity & 1) | ((velocity >> 1) & 1) << 7);

   /* Copy data to proper region in the "register": the stick, with bits that are usually set,
    * then the velocity and the pads, 0 == pressed. */
   data[0] = (uint8_t)((desired_state.stick_x & 0x3f) | 3 << 6);
   data[1] = (uint8_t)((desired_state.stick_y & 0x3f) | 3 << 6);
   data[2] = (uint8_t)(((velocity >> 3) & 1) | (velocity_id & 0x7f) << 1);
   data[3] = (uint8_t)(((velocity >> 2) & 1) | no_velocity_data << 1 | 3 << 2 |
                       no_velocity_data << 4 | ((velocity >> 4) & 7) << 5);
   data[4] = (uint8_t)(buttons ^ 0x7e);
   data[5] = (uint8_t)(drum_pads ^ 0xff);
}

static void drums_reset(wm_extension_t *extension)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;

   wm_encrypted_extension_reset(extension);

   memcpy(dr->base.reg.identifier, drums_id, sizeof(drums_id));

   /* Both 16-byte blocks of calibration data seem to be 0xff filled. */
   memset(dr->base.reg.calibration, 0xff, sizeof(dr->base.reg.calibration));

   dr->prev_pad_input = 0;
   dr->new_pad_hits = 0;
   memset(dr->pad_remaining_frames, 0, sizeof(dr->pad_remaining_frames));
}

static void drums_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;

   wm_encrypted_extension_do_state(extension, p);

   pointer_wrap_do(p, &dr->prev_pad_input, 1);
   pointer_wrap_do(p, &dr->new_pad_hits, 1);
   pointer_wrap_do(p, dr->pad_remaining_frames, sizeof(dr->pad_remaining_frames));
}

static void drums_destroy(wm_extension_t *extension)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;
   /* the groups go first: the setting is the drums' */
   wm_extension_deinit(extension);
   cemu_setting_value_deinit(&dr->hit_strength_setting);
   free(dr);
}

static const wm_extension_ops_t drums_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      drums_reset,
      drums_do_state,
      drums_build_desired_state,
      drums_update,
      drums_destroy,
};

wm_extension_t *wm_drums_new(void)
{
   wm_drums_t *const dr = (wm_drums_t *)calloc(1, sizeof(*dr));
   wm_extension_t *extension;
   cemu_group_t *group;
   int i;

   if (!dr)
      abort();
   extension = &dr->base.base;
   wm_encrypted_extension_init(&dr->base, &drums_ops, "Drums", false);
   cemu_setting_value_init(&dr->hit_strength_setting);

   /* Pads. */
   dr->pads = wm_extension_add_buttons(extension, "Pads");
   for (i = 0; i < NUM_PADS; i++)
      cemu_group_add_input(dr->pads, CEMU_TRANSLATE, drum_pad_names[i], drum_pad_names[i]);

   /* i18n: Refers to how hard emulated drum pads are struck. */
   cemu_group_add_setting(dr->pads, &dr->hit_strength_setting, CEMU_SETTING_DOUBLE, "Hit Strength",
                          50);

   /* Buttons. */
   dr->buttons = wm_extension_add_buttons(extension, "Buttons");
   cemu_group_add_input(dr->buttons, CEMU_DO_NOT_TRANSLATE, "-", "-");
   cemu_group_add_input(dr->buttons, CEMU_DO_NOT_TRANSLATE, "+", "+");

   /* Stick. */
   group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, "Stick", "Stick", GATE_RADIUS);
   dr->stick = wm_extension_add_group(extension, group);

   return extension;
}

cemu_group_t *wm_drums_get_group(wm_extension_t *extension, enum wm_drums_group group)
{
   wm_drums_t *const dr = (wm_drums_t *)extension;
   switch (group)
   {
      case WM_DRUMS_GROUP_BUTTONS:
         return dr->buttons;
      case WM_DRUMS_GROUP_PADS:
         return dr->pads;
      case WM_DRUMS_GROUP_STICK:
         return dr->stick;
      default:
         return NULL;
   }
}
