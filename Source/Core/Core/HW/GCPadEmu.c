/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCPadEmu.h"

#include <stdio.h>
#include <stdlib.h>

#include "DolphinLibretro/Common/GlobalsC.h"

#define BUTTONS_GROUP "Buttons"
#define MAIN_STICK_GROUP "Main Stick"
#define C_STICK_GROUP "C-Stick"
#define DPAD_GROUP "D-Pad"
#define TRIGGERS_GROUP "Triggers"
#define RUMBLE_GROUP "Rumble"
#define MIC_GROUP "Microphone"
#define OPTIONS_GROUP "Options"
#define TRIFORCE_GROUP "Triforce"

typedef struct gc_pad
{
   /* First: the pad is its container */
   cemu_container_t container;
   cemu_controller_t controller;
   cemu_group_t *buttons;
   cemu_group_t *main_stick;
   cemu_group_t *c_stick;
   cemu_group_t *dpad;
   cemu_group_t *triggers;
   cemu_group_t *rumble;
   cemu_group_t *mic;
   cemu_group_t *options;
   cemu_group_t *triforce;
   cemu_setting_value_t always_connected;
   unsigned index;
   /* The name in config files */
   char name[16];
} gc_pad_t;

static const uint16_t button_bitmasks[] = {
      PAD_BUTTON_A,
      PAD_BUTTON_B,
      PAD_BUTTON_X,
      PAD_BUTTON_Y,
      PAD_TRIGGER_Z,
      PAD_BUTTON_START,
      0 /* MIC HAX */
};

static const uint16_t trigger_bitmasks[] = {PAD_TRIGGER_L, PAD_TRIGGER_R};

static const uint16_t dpad_bitmasks[] = {PAD_BUTTON_UP, PAD_BUTTON_DOWN, PAD_BUTTON_LEFT,
                                         PAD_BUTTON_RIGHT};
static const uint8_t triforce_bitmask[] = {SWITCH_TEST, SWITCH_SERVICE, SWITCH_COIN};

#ifndef ANDROID
/* Our defaults use keyboard input */
static const cemu_stick_gate_t square_gate = {CEMU_GATE_SQUARE, 1.0};
#endif

static const char *pad_name(const cemu_container_t *container)
{
   return ((const gc_pad_t *)container)->name;
}

static void pad_destroy(cemu_container_t *container)
{
   gc_pad_t *const pad = (gc_pad_t *)container;
   /* the groups go first: the expressions still bound hold the controller's variables */
   cemu_container_deinit(&pad->container);
   cemu_setting_value_deinit(&pad->always_connected);
   cemu_controller_deinit(&pad->controller);
   free(pad);
}

static cemu_controller_t *pad_controller(cemu_container_t *container)
{
   return &((gc_pad_t *)container)->controller;
}

static void pad_load_defaults(cemu_container_t *container)
{
   gc_pad_t *const pad = (gc_pad_t *)container;

   cemu_controller_load_defaults(&pad->controller, &pad->container);

#ifdef ANDROID
   /* Rumble */
   cemu_group_set_control_expression(pad->rumble, 0, "`Android/0/Device Sensors:Motor 0`");

   /* Triforce Coin */
   cemu_group_set_control_expression(pad->triforce, 2,
                                     "pulse(`Android/0/Device Sensors:Accel Down` > 15, 0.1)");
#else
   /* Buttons: A, B, X, Y, Z */
   cemu_group_set_control_expression(pad->buttons, 0, "`X`");
   cemu_group_set_control_expression(pad->buttons, 1, "`Z`");
   cemu_group_set_control_expression(pad->buttons, 2, "`C`");
   cemu_group_set_control_expression(pad->buttons, 3, "`S`");
   cemu_group_set_control_expression(pad->buttons, 4, "`D`");
#ifdef _WIN32
   cemu_group_set_control_expression(pad->buttons, 5, "`RETURN`"); /* Start */
#else
   /* OS X/Linux */
   /* Start */
   cemu_group_set_control_expression(pad->buttons, 5, "`Return`");
#endif

   /* D-Pad */
   cemu_group_set_control_expression(pad->dpad, 0, "`T`"); /* Up */
   cemu_group_set_control_expression(pad->dpad, 1, "`G`"); /* Down */
   cemu_group_set_control_expression(pad->dpad, 2, "`F`"); /* Left */
   cemu_group_set_control_expression(pad->dpad, 3, "`H`"); /* Right */

   /* Triforce */
   cemu_group_set_control_expression(pad->triforce, 0, "`1`"); /* Test */
   cemu_group_set_control_expression(pad->triforce, 1, "`2`"); /* Service */
   cemu_group_set_control_expression(pad->triforce, 2, "`3`"); /* Coin */

   /* C Stick */
   cemu_group_set_control_expression(pad->c_stick, 0, "`I`"); /* Up */
   cemu_group_set_control_expression(pad->c_stick, 1, "`K`"); /* Down */
   cemu_group_set_control_expression(pad->c_stick, 2, "`J`"); /* Left */
   cemu_group_set_control_expression(pad->c_stick, 3, "`L`"); /* Right */
   /* Modifier */
   cemu_group_set_control_expression(pad->c_stick, 4, "`Ctrl`");

   /* Control Stick */
#ifdef _WIN32
   cemu_group_set_control_expression(pad->main_stick, 0, "`UP`");    /* Up */
   cemu_group_set_control_expression(pad->main_stick, 1, "`DOWN`");  /* Down */
   cemu_group_set_control_expression(pad->main_stick, 2, "`LEFT`");  /* Left */
   cemu_group_set_control_expression(pad->main_stick, 3, "`RIGHT`"); /* Right */
#elif __APPLE__
   cemu_group_set_control_expression(pad->main_stick, 0, "`Up Arrow`");    /* Up */
   cemu_group_set_control_expression(pad->main_stick, 1, "`Down Arrow`");  /* Down */
   cemu_group_set_control_expression(pad->main_stick, 2, "`Left Arrow`");  /* Left */
   cemu_group_set_control_expression(pad->main_stick, 3, "`Right Arrow`"); /* Right */
#else
   cemu_group_set_control_expression(pad->main_stick, 0, "`Up`");    /* Up */
   cemu_group_set_control_expression(pad->main_stick, 1, "`Down`");  /* Down */
   cemu_group_set_control_expression(pad->main_stick, 2, "`Left`");  /* Left */
   cemu_group_set_control_expression(pad->main_stick, 3, "`Right`"); /* Right */
#endif
   /* Modifier */
   cemu_group_set_control_expression(pad->main_stick, 4, "`Shift`");

   /* Because our defaults use keyboard input, set calibration shapes to squares. */
   cemu_reshape_set_calibration_from_gate(pad->c_stick, &square_gate);
   cemu_reshape_set_calibration_from_gate(pad->main_stick, &square_gate);

   /* Triggers */
   cemu_group_set_control_expression(pad->triggers, 0, "`Q`"); /* L */
   cemu_group_set_control_expression(pad->triggers, 1, "`W`"); /* R */
#endif
}

static const cemu_container_ops_t pad_ops = {pad_name, pad_destroy, pad_controller,
                                             pad_load_defaults};

/* A typed group the pad holds */
static cemu_group_t *add_group(gc_pad_t *pad, cemu_group_t *group)
{
   cemu_container_add_group(&pad->container, cemu_group_adopt(group));
   return group;
}

static cemu_group_t *add_buttons(gc_pad_t *pad, const char *name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_buttons_init(group, name, name);
   return add_group(pad, group);
}

static cemu_group_t *add_octagon_stick(gc_pad_t *pad, const char *name, const char *ui_name,
                                       ControlState gate_radius)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, name, ui_name, gate_radius);
   return add_group(pad, group);
}

cemu_container_t *gc_pad_new(unsigned index)
{
   static const char *const named_buttons[] = {"A", "B", "X", "Y", "Z"};
   static const char *const named_triggers[] = {"L", "R", "L-Analog", "R-Analog"};
   static const char *const named_directions[] = {"Up", "Down", "Left", "Right"};
   static const char *const named_triforce[] = {"Test", "Service", "Coin"};
   gc_pad_t *const pad = (gc_pad_t *)calloc(1, sizeof(*pad));
   cemu_group_t *group;
   int i;

   if (!pad)
      abort();
   cemu_container_init(&pad->container, &pad_ops);
   cemu_controller_init(&pad->controller);
   cemu_setting_value_init(&pad->always_connected);
   pad->index = index;
   snprintf(pad->name, sizeof(pad->name), "GCPad%u", index + 1);

   /* buttons */
   pad->buttons = add_buttons(pad, BUTTONS_GROUP);
   for (i = 0; i < 5; i++)
      cemu_group_add_input(pad->buttons, CEMU_DO_NOT_TRANSLATE, named_buttons[i], named_buttons[i]);
   /* The START/PAUSE button on GameCube controllers */
   cemu_group_add_input(pad->buttons, CEMU_TRANSLATE, "Start", "START");

   /* sticks */
   pad->main_stick =
         add_octagon_stick(pad, MAIN_STICK_GROUP, "Control Stick", GC_PAD_MAIN_STICK_GATE_RADIUS);
   pad->c_stick = add_octagon_stick(pad, C_STICK_GROUP, "C Stick", GC_PAD_C_STICK_GATE_RADIUS);

   /* triggers */
   group = cemu_group_alloc();
   cemu_mixed_triggers_init(group, TRIGGERS_GROUP);
   pad->triggers = add_group(pad, group);
   for (i = 0; i < 4; i++)
      cemu_group_add_input(pad->triggers, CEMU_TRANSLATE, named_triggers[i], named_triggers[i]);

   /* dpad */
   pad->dpad = add_buttons(pad, DPAD_GROUP);
   for (i = 0; i < 4; i++)
      cemu_group_add_input(pad->dpad, CEMU_TRANSLATE, named_directions[i], named_directions[i]);

   /* triforce */
   pad->triforce = add_buttons(pad, TRIFORCE_GROUP);
   for (i = 0; i < 3; i++)
      cemu_group_add_input(pad->triforce, CEMU_TRANSLATE, named_triforce[i], named_triforce[i]);

   /* Microphone */
   pad->mic = add_buttons(pad, MIC_GROUP);
   cemu_group_add_input(pad->mic, CEMU_TRANSLATE, "Button", "Button");

   /* rumble */
   pad->rumble = cemu_group_new(RUMBLE_GROUP, RUMBLE_GROUP, CEMU_GROUP_OTHER, CEMU_ALWAYS_ENABLED);
   cemu_container_add_group(&pad->container, pad->rumble);
   cemu_group_add_output(pad->rumble, CEMU_TRANSLATE, "Motor");

   /* options: the emulated controller always connected, or as its default device is */
   pad->options =
         cemu_group_new(OPTIONS_GROUP, OPTIONS_GROUP, CEMU_GROUP_OTHER, CEMU_ALWAYS_ENABLED);
   cemu_container_add_group(&pad->container, pad->options);
   cemu_group_add_setting(pad->options, &pad->always_connected, CEMU_SETTING_BOOL,
                          "Always Connected", 0.0);

   return &pad->container;
}

cemu_group_t *gc_pad_get_group(cemu_container_t *container, enum gc_pad_group group)
{
   gc_pad_t *const pad = (gc_pad_t *)container;
   switch (group)
   {
      case GC_PAD_GROUP_BUTTONS:
         return pad->buttons;
      case GC_PAD_GROUP_MAIN_STICK:
         return pad->main_stick;
      case GC_PAD_GROUP_C_STICK:
         return pad->c_stick;
      case GC_PAD_GROUP_DPAD:
         return pad->dpad;
      case GC_PAD_GROUP_TRIGGERS:
         return pad->triggers;
      case GC_PAD_GROUP_RUMBLE:
         return pad->rumble;
      case GC_PAD_GROUP_MIC:
         return pad->mic;
      case GC_PAD_GROUP_OPTIONS:
         return pad->options;
      case GC_PAD_GROUP_TRIFORCE:
         return pad->triforce;
      default:
         return NULL;
   }
}

GCPadStatus gc_pad_get_input(cemu_container_t *container)
{
   gc_pad_t *const pad = (gc_pad_t *)container;
   GCPadStatus status;
   common_dvec2_t stick;
   ControlState triggers[2];

   gc_pad_status_init(&status);

   if (!(cemu_setting_get_bool(&pad->always_connected) ||
         cemu_controller_default_device_connected(&pad->controller)))
   {
      status.isConnected = false;
      return status;
   }

   /* buttons */
   cemu_buttons_get_state_u16(pad->buttons, &status.button, button_bitmasks);

   /* set analog A/B analog to full or w/e, prolly not needed */
   if (status.button & PAD_BUTTON_A)
      status.analogA = 0xFF;
   if (status.button & PAD_BUTTON_B)
      status.analogB = 0xFF;

   /* dpad */
   cemu_buttons_get_state_u16(pad->dpad, &status.button, dpad_bitmasks);

   /* triforce */
   cemu_buttons_get_state_u8(pad->triforce, &status.switches, triforce_bitmask);

   /* sticks */
   stick = cemu_reshape_state(pad->main_stick, true);
   status.stickX = cemu_map_float_u8(stick.x, GC_PAD_MAIN_STICK_CENTER_X, 1, 255);
   status.stickY = cemu_map_float_u8(stick.y, GC_PAD_MAIN_STICK_CENTER_Y, 1, 255);

   stick = cemu_reshape_state(pad->c_stick, true);
   status.substickX = cemu_map_float_u8(stick.x, GC_PAD_C_STICK_CENTER_X, 1, 255);
   status.substickY = cemu_map_float_u8(stick.y, GC_PAD_C_STICK_CENTER_Y, 1, 255);

   /* triggers */
   cemu_mixed_triggers_get_state(pad->triggers, &status.button, trigger_bitmasks, triggers, true);
   status.triggerLeft = cemu_map_float_u8(triggers[0], 0, 0, 255);
   status.triggerRight = cemu_map_float_u8(triggers[1], 0, 0, 255);

   return status;
}

void gc_pad_set_output(cemu_container_t *container, ControlState strength)
{
   gc_pad_t *const pad = (gc_pad_t *)container;
   control_ref_state(&pad->rumble->controls[0]->ref, strength);
}

bool gc_pad_get_mic_button(void)
{
   int i;
   for (i = 0; i < 4; i++)
      if (libretro_gc_mic_button[i])
         return true;
   return false;
}
