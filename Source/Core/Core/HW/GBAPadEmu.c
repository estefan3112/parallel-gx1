/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GBAPadEmu.h"

#include <stdio.h>
#include <stdlib.h>

#define BUTTONS_GROUP "Buttons"
#define DPAD_GROUP "D-Pad"

typedef struct gba_pad
{
   /* First: the pad is its container */
   cemu_container_t container;
   cemu_controller_t controller;
   cemu_group_t *buttons;
   cemu_group_t *dpad;
   /* A reset asked for, taken by the next poll */
   bool reset_pending;
   unsigned index;
   /* The name in config files */
   char name[16];
} gba_pad_t;

static const uint16_t dpad_bitmasks[] = {PAD_BUTTON_UP, PAD_BUTTON_DOWN, PAD_BUTTON_LEFT,
                                         PAD_BUTTON_RIGHT};
static const uint16_t button_bitmasks[] = {PAD_BUTTON_B,  PAD_BUTTON_A,  PAD_TRIGGER_L,
                                           PAD_TRIGGER_R, PAD_TRIGGER_Z, PAD_BUTTON_START};

static const char *pad_name(const cemu_container_t *container)
{
   return ((const gba_pad_t *)container)->name;
}

static void pad_destroy(cemu_container_t *container)
{
   gba_pad_t *const pad = (gba_pad_t *)container;
   /* the groups go first: the expressions still bound hold the controller's variables */
   cemu_container_deinit(&pad->container);
   cemu_controller_deinit(&pad->controller);
   free(pad);
}

static cemu_controller_t *pad_controller(cemu_container_t *container)
{
   return &((gba_pad_t *)container)->controller;
}

static void pad_load_defaults(cemu_container_t *container)
{
   gba_pad_t *const pad = (gba_pad_t *)container;

   cemu_controller_load_defaults(&pad->controller, &pad->container);

#ifndef ANDROID
   /* Buttons */
   cemu_group_set_control_expression(pad->buttons, 0, "`Z`"); /* B */
   cemu_group_set_control_expression(pad->buttons, 1, "`X`"); /* A */
   cemu_group_set_control_expression(pad->buttons, 2, "`Q`"); /* L */
   cemu_group_set_control_expression(pad->buttons, 3, "`W`"); /* R */
#ifdef _WIN32
   cemu_group_set_control_expression(pad->buttons, 4, "`BACK`");   /* Select */
   cemu_group_set_control_expression(pad->buttons, 5, "`RETURN`"); /* Start */
#elif defined __APPLE__
   cemu_group_set_control_expression(pad->buttons, 4, "`Backspace`"); /* Select */
   cemu_group_set_control_expression(pad->buttons, 5, "`Return`");    /* Start */
#else
   cemu_group_set_control_expression(pad->buttons, 4, "`BackSpace`"); /* Select */
   cemu_group_set_control_expression(pad->buttons, 5, "`Return`");    /* Start */
#endif

   /* D-Pad */
   cemu_group_set_control_expression(pad->dpad, 0, "`T`"); /* Up */
   cemu_group_set_control_expression(pad->dpad, 1, "`G`"); /* Down */
   cemu_group_set_control_expression(pad->dpad, 2, "`F`"); /* Left */
   cemu_group_set_control_expression(pad->dpad, 3, "`H`"); /* Right */
#endif
}

static const cemu_container_ops_t pad_ops = {pad_name, pad_destroy, pad_controller,
                                             pad_load_defaults};

static cemu_group_t *add_buttons(gba_pad_t *pad, const char *name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_buttons_init(group, name, name);
   cemu_container_add_group(&pad->container, cemu_group_adopt(group));
   return group;
}

cemu_container_t *gba_pad_new(unsigned index)
{
   static const char *const named_buttons[] = {"B", "A", "L", "R"};
   static const char *const translated_buttons[] = {"SELECT", "START"};
   static const char *const named_directions[] = {"Up", "Down", "Left", "Right"};
   gba_pad_t *const pad = (gba_pad_t *)calloc(1, sizeof(*pad));
   int i;

   if (!pad)
      abort();
   cemu_container_init(&pad->container, &pad_ops);
   cemu_controller_init(&pad->controller);
   pad->index = index;
   snprintf(pad->name, sizeof(pad->name), "GBA%u", index + 1);

   /* Buttons */
   pad->buttons = add_buttons(pad, BUTTONS_GROUP);
   for (i = 0; i < 4; i++)
      cemu_group_add_input(pad->buttons, CEMU_DO_NOT_TRANSLATE, named_buttons[i], named_buttons[i]);
   for (i = 0; i < 2; i++)
      cemu_group_add_input(pad->buttons, CEMU_TRANSLATE, translated_buttons[i],
                           translated_buttons[i]);

   /* DPad */
   pad->dpad = add_buttons(pad, DPAD_GROUP);
   for (i = 0; i < 4; i++)
      cemu_group_add_input(pad->dpad, CEMU_TRANSLATE, named_directions[i], named_directions[i]);

   return &pad->container;
}

cemu_group_t *gba_pad_get_group(cemu_container_t *container, enum gba_pad_group group)
{
   gba_pad_t *const pad = (gba_pad_t *)container;
   switch (group)
   {
      case GBA_PAD_GROUP_BUTTONS:
         return pad->buttons;
      case GBA_PAD_GROUP_DPAD:
         return pad->dpad;
      default:
         return NULL;
   }
}

GCPadStatus gba_pad_get_input(cemu_container_t *container)
{
   gba_pad_t *const pad = (gba_pad_t *)container;
   GCPadStatus status;

   gc_pad_status_init(&status);

   /* Buttons */
   cemu_buttons_get_state_u16(pad->buttons, &status.button, button_bitmasks);

   /* DPad */
   cemu_buttons_get_state_u16(pad->dpad, &status.button, dpad_bitmasks);

   /* Use X button as a reset signal */
   if (pad->reset_pending)
      status.button |= PAD_BUTTON_X;
   pad->reset_pending = false;

   return status;
}

void gba_pad_set_reset(cemu_container_t *container, bool reset)
{
   ((gba_pad_t *)container)->reset_pending = reset;
}
