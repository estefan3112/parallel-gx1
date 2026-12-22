/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCKeyboardEmu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct gc_keyboard
{
   /* First: the keyboard is its container */
   cemu_container_t container;
   cemu_controller_t controller;
   /* One group of buttons per row of the keyboard status */
   cemu_group_t *keys[GC_KEYBOARD_NUM_GROUPS];
   unsigned index;
   /* The name in config files */
   char name[16];
} gc_keyboard_t;

static const uint16_t keys0_bitmasks[] = {
      KEYMASK_HOME, KEYMASK_END, KEYMASK_PGUP, KEYMASK_PGDN, KEYMASK_SCROLLLOCK, KEYMASK_A,
      KEYMASK_B,    KEYMASK_C,   KEYMASK_D,    KEYMASK_E,    KEYMASK_F,          KEYMASK_G,
      KEYMASK_H,    KEYMASK_I,   KEYMASK_J,    KEYMASK_K};
static const uint16_t keys1_bitmasks[] = {
      KEYMASK_L, KEYMASK_M, KEYMASK_N, KEYMASK_O, KEYMASK_P, KEYMASK_Q, KEYMASK_R, KEYMASK_S,
      KEYMASK_T, KEYMASK_U, KEYMASK_V, KEYMASK_W, KEYMASK_X, KEYMASK_Y, KEYMASK_Z, KEYMASK_1};
static const uint16_t keys2_bitmasks[] = {
      KEYMASK_2,          KEYMASK_3,           KEYMASK_4,     KEYMASK_5,
      KEYMASK_6,          KEYMASK_7,           KEYMASK_8,     KEYMASK_9,
      KEYMASK_0,          KEYMASK_MINUS,       KEYMASK_PLUS,  KEYMASK_PRINTSCR,
      KEYMASK_BRACE_OPEN, KEYMASK_BRACE_CLOSE, KEYMASK_COLON, KEYMASK_QUOTE};
static const uint16_t keys3_bitmasks[] = {
      KEYMASK_HASH, KEYMASK_COMMA, KEYMASK_PERIOD, KEYMASK_QUESTIONMARK, KEYMASK_INTERNATIONAL1,
      KEYMASK_F1,   KEYMASK_F2,    KEYMASK_F3,     KEYMASK_F4,           KEYMASK_F5,
      KEYMASK_F6,   KEYMASK_F7,    KEYMASK_F8,     KEYMASK_F9,           KEYMASK_F10,
      KEYMASK_F11};
static const uint16_t keys4_bitmasks[] = {
      KEYMASK_F12,         KEYMASK_ESC,        KEYMASK_INSERT,       KEYMASK_DELETE,
      KEYMASK_TILDE,       KEYMASK_BACKSPACE,  KEYMASK_TAB,          KEYMASK_CAPSLOCK,
      KEYMASK_LEFTSHIFT,   KEYMASK_RIGHTSHIFT, KEYMASK_LEFTCONTROL,  KEYMASK_RIGHTALT,
      KEYMASK_LEFTWINDOWS, KEYMASK_SPACE,      KEYMASK_RIGHTWINDOWS, KEYMASK_MENU};
static const uint16_t keys5_bitmasks[] = {KEYMASK_LEFTARROW, KEYMASK_DOWNARROW, KEYMASK_UPARROW,
                                          KEYMASK_RIGHTARROW, KEYMASK_ENTER};

static const char *const named_keys0[] = {"HOME", "END", "PGUP", "PGDN", "SCR LK", "A", "B", "C",
                                          "D",    "E",   "F",    "G",    "H",      "I", "J", "K"};
static const char *const named_keys1[] = {"L", "M", "N", "O", "P", "Q", "R", "S",
                                          "T", "U", "V", "W", "X", "Y", "Z", "1"};
static const char *const named_keys2[] = {"2", "3", "4", "5",      "6", "7", "8",      "9",
                                          "0", "-", "`", "PRT SC", "'", "[", "EQUALS", "*"};
static const char *const named_keys3[] = {"]",  ",",  ".",  "/",  "\\", "F1", "F2",  "F3",
                                          "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11"};
static const char *const named_keys4[] = {
      "F12",     "ESC",     "INSERT", "DELETE", ";",     "BACKSPACE", "TAB",   "CAPS LOCK",
      "L SHIFT", "R SHIFT", "L CTRL", "R ALT",  "L WIN", "SPACE",     "R WIN", "MENU"};
static const char *const named_keys5[] = {"LEFT", "DOWN", "UP", "RIGHT", "ENTER"};

static const char *const *const named_keys[GC_KEYBOARD_NUM_GROUPS] = {
      named_keys0, named_keys1, named_keys2, named_keys3, named_keys4, named_keys5};
static const int key_counts[GC_KEYBOARD_NUM_GROUPS] = {16, 16, 16, 16, 16, 5};

static const char *keyboard_name(const cemu_container_t *container)
{
   return ((const gc_keyboard_t *)container)->name;
}

static void keyboard_destroy(cemu_container_t *container)
{
   gc_keyboard_t *const kb = (gc_keyboard_t *)container;
   /* the groups go first: the expressions still bound hold the controller's variables */
   cemu_container_deinit(&kb->container);
   cemu_controller_deinit(&kb->controller);
   free(kb);
}

static cemu_controller_t *keyboard_controller(cemu_container_t *container)
{
   return &((gc_keyboard_t *)container)->controller;
}

static void keyboard_load_defaults(cemu_container_t *container)
{
   gc_keyboard_t *const kb = (gc_keyboard_t *)container;

   cemu_controller_load_defaults(&kb->controller, &kb->container);

   /* Buttons */
   cemu_group_set_control_expression(kb->keys[0], 5, "A");
   cemu_group_set_control_expression(kb->keys[0], 6, "B");
   cemu_group_set_control_expression(kb->keys[0], 7, "C");
   cemu_group_set_control_expression(kb->keys[0], 8, "D");
   cemu_group_set_control_expression(kb->keys[0], 9, "E");
   cemu_group_set_control_expression(kb->keys[0], 10, "F");
   cemu_group_set_control_expression(kb->keys[0], 11, "G");
   cemu_group_set_control_expression(kb->keys[0], 12, "H");
   cemu_group_set_control_expression(kb->keys[0], 13, "I");
   cemu_group_set_control_expression(kb->keys[0], 14, "J");
   cemu_group_set_control_expression(kb->keys[0], 15, "K");
   cemu_group_set_control_expression(kb->keys[1], 0, "L");
   cemu_group_set_control_expression(kb->keys[1], 1, "M");
   cemu_group_set_control_expression(kb->keys[1], 2, "N");
   cemu_group_set_control_expression(kb->keys[1], 3, "O");
   cemu_group_set_control_expression(kb->keys[1], 4, "P");
   cemu_group_set_control_expression(kb->keys[1], 5, "Q");
   cemu_group_set_control_expression(kb->keys[1], 6, "R");
   cemu_group_set_control_expression(kb->keys[1], 7, "S");
   cemu_group_set_control_expression(kb->keys[1], 8, "T");
   cemu_group_set_control_expression(kb->keys[1], 9, "U");
   cemu_group_set_control_expression(kb->keys[1], 10, "V");
   cemu_group_set_control_expression(kb->keys[1], 11, "W");
   cemu_group_set_control_expression(kb->keys[1], 12, "X");
   cemu_group_set_control_expression(kb->keys[1], 13, "Y");
   cemu_group_set_control_expression(kb->keys[1], 14, "Z");

   cemu_group_set_control_expression(kb->keys[1], 15, "`1`");
   cemu_group_set_control_expression(kb->keys[2], 0, "`2`");
   cemu_group_set_control_expression(kb->keys[2], 1, "`3`");
   cemu_group_set_control_expression(kb->keys[2], 2, "`4`");
   cemu_group_set_control_expression(kb->keys[2], 3, "`5`");
   cemu_group_set_control_expression(kb->keys[2], 4, "`6`");
   cemu_group_set_control_expression(kb->keys[2], 5, "`7`");
   cemu_group_set_control_expression(kb->keys[2], 6, "`8`");
   cemu_group_set_control_expression(kb->keys[2], 7, "`9`");
   cemu_group_set_control_expression(kb->keys[2], 8, "`0`");

   cemu_group_set_control_expression(kb->keys[3], 5, "F1");
   cemu_group_set_control_expression(kb->keys[3], 6, "F2");
   cemu_group_set_control_expression(kb->keys[3], 7, "F3");
   cemu_group_set_control_expression(kb->keys[3], 8, "F4");
   cemu_group_set_control_expression(kb->keys[3], 9, "F5");
   cemu_group_set_control_expression(kb->keys[3], 10, "F6");
   cemu_group_set_control_expression(kb->keys[3], 11, "F7");
   cemu_group_set_control_expression(kb->keys[3], 12, "F8");
   cemu_group_set_control_expression(kb->keys[3], 13, "F9");
   cemu_group_set_control_expression(kb->keys[3], 14, "F10");
   cemu_group_set_control_expression(kb->keys[3], 15, "F11");
   cemu_group_set_control_expression(kb->keys[4], 0, "F12");

#ifdef _WIN32
   cemu_group_set_control_expression(kb->keys[0], 0, "HOME");
   cemu_group_set_control_expression(kb->keys[0], 1, "END");
   cemu_group_set_control_expression(kb->keys[0], 2, "PRIOR");
   cemu_group_set_control_expression(kb->keys[0], 3, "NEXT");
   cemu_group_set_control_expression(kb->keys[0], 4, "SCROLL");

   cemu_group_set_control_expression(kb->keys[2], 9, "MINUS");
   cemu_group_set_control_expression(kb->keys[2], 10, "GRAVE");
   cemu_group_set_control_expression(kb->keys[2], 11, "SYSRQ");
   cemu_group_set_control_expression(kb->keys[2], 12, "APOSTROPHE");
   cemu_group_set_control_expression(kb->keys[2], 13, "LBRACKET");
   cemu_group_set_control_expression(kb->keys[2], 14, "EQUALS");
   cemu_group_set_control_expression(kb->keys[2], 15, "MULTIPLY");
   cemu_group_set_control_expression(kb->keys[3], 0, "RBRACKET");
   cemu_group_set_control_expression(kb->keys[3], 1, "COMMA");
   cemu_group_set_control_expression(kb->keys[3], 2, "PERIOD");
   cemu_group_set_control_expression(kb->keys[3], 3, "SLASH");
   cemu_group_set_control_expression(kb->keys[3], 4, "BACKSLASH");

   cemu_group_set_control_expression(kb->keys[4], 1, "ESCAPE");
   cemu_group_set_control_expression(kb->keys[4], 2, "INSERT");
   cemu_group_set_control_expression(kb->keys[4], 3, "DELETE");
   cemu_group_set_control_expression(kb->keys[4], 4, "SEMICOLON");
   cemu_group_set_control_expression(kb->keys[4], 5, "BACK");
   cemu_group_set_control_expression(kb->keys[4], 6, "TAB");
   cemu_group_set_control_expression(kb->keys[4], 7, "CAPITAL");
   cemu_group_set_control_expression(kb->keys[4], 8, "LSHIFT");
   cemu_group_set_control_expression(kb->keys[4], 9, "RSHIFT");
   cemu_group_set_control_expression(kb->keys[4], 10, "LCONTROL");
   cemu_group_set_control_expression(kb->keys[4], 11, "RMENU");
   cemu_group_set_control_expression(kb->keys[4], 12, "LWIN");
   cemu_group_set_control_expression(kb->keys[4], 13, "SPACE");
   cemu_group_set_control_expression(kb->keys[4], 14, "RWIN");
   cemu_group_set_control_expression(kb->keys[4], 15, "MENU");

   cemu_group_set_control_expression(kb->keys[5], 0, "LEFT");
   cemu_group_set_control_expression(kb->keys[5], 1, "DOWN");
   cemu_group_set_control_expression(kb->keys[5], 2, "UP");
   cemu_group_set_control_expression(kb->keys[5], 3, "RIGHT");
   cemu_group_set_control_expression(kb->keys[5], 4, "RETURN");
#elif __APPLE__
   cemu_group_set_control_expression(kb->keys[0], 0, "Home");
   cemu_group_set_control_expression(kb->keys[0], 1, "End");
   cemu_group_set_control_expression(kb->keys[0], 2, "`Page Up`");
   cemu_group_set_control_expression(kb->keys[0], 3, "`Page Down`");
   cemu_group_set_control_expression(kb->keys[0], 4, ""); /* Scroll lock */

   cemu_group_set_control_expression(kb->keys[2], 9, "`-`");
   cemu_group_set_control_expression(kb->keys[2], 10, "Paragraph");
   cemu_group_set_control_expression(kb->keys[2], 11, ""); /* Print Scr */
   cemu_group_set_control_expression(kb->keys[2], 12, "`'`");
   cemu_group_set_control_expression(kb->keys[2], 13, "`[`");
   cemu_group_set_control_expression(kb->keys[2], 14, "`=`");
   cemu_group_set_control_expression(kb->keys[2], 15, "`Keypad *`");
   cemu_group_set_control_expression(kb->keys[3], 0, "`]`");
   cemu_group_set_control_expression(kb->keys[3], 1, "`,`");
   cemu_group_set_control_expression(kb->keys[3], 2, "`.`");
   cemu_group_set_control_expression(kb->keys[3], 3, "`/`");
   cemu_group_set_control_expression(kb->keys[3], 4, "`\\`");

   cemu_group_set_control_expression(kb->keys[4], 1, "Escape");
   cemu_group_set_control_expression(kb->keys[4], 2, "Insert");
   cemu_group_set_control_expression(kb->keys[4], 3, "Delete");
   cemu_group_set_control_expression(kb->keys[4], 4, "`;`");
   cemu_group_set_control_expression(kb->keys[4], 5, "Backspace");
   cemu_group_set_control_expression(kb->keys[4], 6, "Tab");
   cemu_group_set_control_expression(kb->keys[4], 7, "`Caps Lock`");
   cemu_group_set_control_expression(kb->keys[4], 8, "`Left Shift`");
   cemu_group_set_control_expression(kb->keys[4], 9, "`Right Shift`");
   cemu_group_set_control_expression(kb->keys[4], 10, "`Left Control`");
   cemu_group_set_control_expression(kb->keys[4], 11, "`Right Alt`");
   cemu_group_set_control_expression(kb->keys[4], 12, "`Left Command`");
   cemu_group_set_control_expression(kb->keys[4], 13, "Space");
   cemu_group_set_control_expression(kb->keys[4], 14, "`Right Command`");
   cemu_group_set_control_expression(kb->keys[4], 15, ""); /* Menu */

   cemu_group_set_control_expression(kb->keys[5], 0, "`Left Arrow`");
   cemu_group_set_control_expression(kb->keys[5], 1, "`Down Arrow`");
   cemu_group_set_control_expression(kb->keys[5], 2, "`Up Arrow`");
   cemu_group_set_control_expression(kb->keys[5], 3, "`Right Arrow`");
   cemu_group_set_control_expression(kb->keys[5], 4, "Return");
#elif ANDROID
   cemu_group_set_control_expression(kb->keys[0], 0, "`Move Home`");
   cemu_group_set_control_expression(kb->keys[0], 1, "`Move End`");
   cemu_group_set_control_expression(kb->keys[0], 2, "`Page Up`");
   cemu_group_set_control_expression(kb->keys[0], 3, "`Page Down`");
   cemu_group_set_control_expression(kb->keys[0], 4, "`Scroll Lock`");

   cemu_group_set_control_expression(kb->keys[2], 9, "`Minus`");
   cemu_group_set_control_expression(kb->keys[2], 10, "`Grave`");
   cemu_group_set_control_expression(kb->keys[2], 11, "`PrtSc SysRq`");
   cemu_group_set_control_expression(kb->keys[2], 12, "`Apostrophe`");
   cemu_group_set_control_expression(kb->keys[2], 13, "`Left Bracket`");
   cemu_group_set_control_expression(kb->keys[2], 14, "``Equals``");
   cemu_group_set_control_expression(kb->keys[2], 15, "`Numpad Multiply`");
   cemu_group_set_control_expression(kb->keys[3], 0, "`Right Bracket`");
   cemu_group_set_control_expression(kb->keys[3], 1, "`Comma`");
   cemu_group_set_control_expression(kb->keys[3], 2, "`Period`");
   cemu_group_set_control_expression(kb->keys[3], 3, "`Slash`");
   cemu_group_set_control_expression(kb->keys[3], 4, "`Backslash`");

   cemu_group_set_control_expression(kb->keys[4], 1, "`Escape`");
   cemu_group_set_control_expression(kb->keys[4], 2, "`Insert`");
   cemu_group_set_control_expression(kb->keys[4], 3, "`Delete`");
   cemu_group_set_control_expression(kb->keys[4], 4, "`Semicolon`");
   cemu_group_set_control_expression(kb->keys[4], 5, "`Backspace`");
   cemu_group_set_control_expression(kb->keys[4], 6, "`Tab`");
   cemu_group_set_control_expression(kb->keys[4], 7, "`Caps Lock`");
   cemu_group_set_control_expression(kb->keys[4], 8, "`Left Shift`");
   cemu_group_set_control_expression(kb->keys[4], 9, "`Right Shift`");
   cemu_group_set_control_expression(kb->keys[4], 10, "`Left Ctrl`");
   cemu_group_set_control_expression(kb->keys[4], 11, "`Right Alt`");
   cemu_group_set_control_expression(kb->keys[4], 12, "`Left Meta`");
   cemu_group_set_control_expression(kb->keys[4], 13, "`Space`");
   cemu_group_set_control_expression(kb->keys[4], 14, "`Right Meta`");
   cemu_group_set_control_expression(kb->keys[4], 15, "`Menu`");

   cemu_group_set_control_expression(kb->keys[5], 0, "`Left`");
   cemu_group_set_control_expression(kb->keys[5], 1, "`Down`");
   cemu_group_set_control_expression(kb->keys[5], 2, "`Up`");
   cemu_group_set_control_expression(kb->keys[5], 3, "`Right`");
   cemu_group_set_control_expression(kb->keys[5], 4, "`Enter`");
#else /* linux */
   cemu_group_set_control_expression(kb->keys[0], 0, "Home");
   cemu_group_set_control_expression(kb->keys[0], 1, "End");
   cemu_group_set_control_expression(kb->keys[0], 2, "Prior");
   cemu_group_set_control_expression(kb->keys[0], 3, "Next");
   cemu_group_set_control_expression(kb->keys[0], 4, "Scroll_Lock");

   cemu_group_set_control_expression(kb->keys[2], 9, "minus");
   cemu_group_set_control_expression(kb->keys[2], 10, "grave");
   cemu_group_set_control_expression(kb->keys[2], 11, "Print");
   cemu_group_set_control_expression(kb->keys[2], 12, "apostrophe");
   cemu_group_set_control_expression(kb->keys[2], 13, "bracketleft");
   cemu_group_set_control_expression(kb->keys[2], 14, "equal");
   cemu_group_set_control_expression(kb->keys[2], 15, "KP_Multiply");
   cemu_group_set_control_expression(kb->keys[3], 0, "bracketright");
   cemu_group_set_control_expression(kb->keys[3], 1, "comma");
   cemu_group_set_control_expression(kb->keys[3], 2, "period");
   cemu_group_set_control_expression(kb->keys[3], 3, "slash");
   cemu_group_set_control_expression(kb->keys[3], 4, "backslash");

   cemu_group_set_control_expression(kb->keys[4], 1, "Escape");
   cemu_group_set_control_expression(kb->keys[4], 2, "Insert");
   cemu_group_set_control_expression(kb->keys[4], 3, "Delete");
   cemu_group_set_control_expression(kb->keys[4], 4, "semicolon");
   cemu_group_set_control_expression(kb->keys[4], 5, "BackSpace");
   cemu_group_set_control_expression(kb->keys[4], 6, "Tab");
   cemu_group_set_control_expression(kb->keys[4], 7, "Caps_Lock");
   cemu_group_set_control_expression(kb->keys[4], 8, "Shift_L");
   cemu_group_set_control_expression(kb->keys[4], 9, "Shift_R");
   cemu_group_set_control_expression(kb->keys[4], 10, "Control_L");
   cemu_group_set_control_expression(kb->keys[4], 11, "Alt_R");
   cemu_group_set_control_expression(kb->keys[4], 12, "Super_L");
   cemu_group_set_control_expression(kb->keys[4], 13, "space");
   cemu_group_set_control_expression(kb->keys[4], 14, "Super_R");
   cemu_group_set_control_expression(kb->keys[4], 15, "Menu");

   cemu_group_set_control_expression(kb->keys[5], 0, "Left");
   cemu_group_set_control_expression(kb->keys[5], 1, "Down");
   cemu_group_set_control_expression(kb->keys[5], 2, "Up");
   cemu_group_set_control_expression(kb->keys[5], 3, "Right");
   cemu_group_set_control_expression(kb->keys[5], 4, "Return");
#endif
}

static const cemu_container_ops_t keyboard_ops = {keyboard_name, keyboard_destroy,
                                                  keyboard_controller, keyboard_load_defaults};

cemu_container_t *gc_keyboard_new(unsigned index)
{
   gc_keyboard_t *const kb = (gc_keyboard_t *)calloc(1, sizeof(*kb));
   int g;

   if (!kb)
      abort();
   cemu_container_init(&kb->container, &keyboard_ops);
   cemu_controller_init(&kb->controller);
   kb->index = index;
   snprintf(kb->name, sizeof(kb->name), "GCKeyboard%u", index + 1);

   /* buttons */
   for (g = 0; g < GC_KEYBOARD_NUM_GROUPS; g++)
   {
      cemu_group_t *const group = cemu_group_alloc();
      int i;
      cemu_buttons_init(group, "Keys", "Keys");
      cemu_container_add_group(&kb->container, cemu_group_adopt(group));
      kb->keys[g] = group;
      for (i = 0; i < key_counts[g]; i++)
         cemu_group_add_input(group, CEMU_DO_NOT_TRANSLATE, named_keys[g][i], named_keys[g][i]);
   }

   return &kb->container;
}

cemu_group_t *gc_keyboard_get_group(cemu_container_t *container, enum gc_keyboard_group group)
{
   if ((unsigned)group >= GC_KEYBOARD_NUM_GROUPS)
      return NULL;
   return ((gc_keyboard_t *)container)->keys[group];
}

KeyboardStatus gc_keyboard_get_input(cemu_container_t *container)
{
   gc_keyboard_t *const kb = (gc_keyboard_t *)container;
   KeyboardStatus status;

   memset(&status, 0, sizeof(status));

   cemu_buttons_get_state_u16(kb->keys[0], &status.key0x, keys0_bitmasks);
   cemu_buttons_get_state_u16(kb->keys[1], &status.key1x, keys1_bitmasks);
   cemu_buttons_get_state_u16(kb->keys[2], &status.key2x, keys2_bitmasks);
   cemu_buttons_get_state_u16(kb->keys[3], &status.key3x, keys3_bitmasks);
   cemu_buttons_get_state_u16(kb->keys[4], &status.key4x, keys4_bitmasks);
   cemu_buttons_get_state_u16(kb->keys[5], &status.key5x, keys5_bitmasks);

   return status;
}
