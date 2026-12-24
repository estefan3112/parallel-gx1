/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI_DeviceKeyboard.h"

#include <stdlib.h>

#include "Common/PointerWrap.h"
#include "Core/HW/GCKeyboard.h"
#include "InputCommon/KeyboardStatus.h"

/* The most keys it reports, the first ones held in the order below */
#define MAX_KEYS_HELD 3

/* The key that each bit of each of the status's words is, from the lowest on */
static const u8 s_keys[6][16] = {
   { KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_SCROLLLOCK, KEY_A, KEY_B, KEY_C, KEY_D, KEY_E,
      KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K },
   { KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X,
      KEY_Y, KEY_Z, KEY_1 },
   { KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0, KEY_MINUS, KEY_PLUS,
      KEY_PRINTSCR, KEY_BRACE_OPEN, KEY_BRACE_CLOSE, KEY_COLON, KEY_QUOTE },
   { KEY_HASH, KEY_COMMA, KEY_PERIOD, KEY_QUESTIONMARK, KEY_INTERNATIONAL1, KEY_F1, KEY_F2,
      KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11 },
   { KEY_F12, KEY_ESC, KEY_INSERT, KEY_DELETE, KEY_TILDE, KEY_BACKSPACE, KEY_TAB, KEY_CAPSLOCK,
      KEY_LEFTSHIFT, KEY_RIGHTSHIFT, KEY_LEFTCONTROL, KEY_RIGHTALT, KEY_LEFTWINDOWS, KEY_SPACE,
      KEY_RIGHTWINDOWS, KEY_MENU },
   { KEY_LEFTARROW, KEY_DOWNARROW, KEY_UPARROW, KEY_RIGHTARROW, KEY_ENTER,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
};

typedef struct si_keyboard
{
   si_device_t base; /* first */
   u8 counter;       /* synchronizes GC and keyboard */
} si_keyboard_t;

si_device_t *si_keyboard_new(const si_device_t *base)
{
   si_keyboard_t *const keyboard = (si_keyboard_t*)calloc(1, sizeof(*keyboard));
   if (!keyboard)
      abort();
   keyboard->base = *base;
   return &keyboard->base;
}

si_data_response_t si_keyboard_get_data(si_device_t *device, u32 *hi, u32 *lo)
{
   const u8 counter            = ((const si_keyboard_t*)device)->counter;
   const KeyboardStatus status = keyboard_get_status(device->number);
   u32 keys[MAX_KEYS_HELD]     = { 0, 0, 0 }; /* 0 for none */
   u32 num_keys                = 0;
   u16 held[6];
   u32 i, bit;

   held[0] = status.key0x;
   held[1] = status.key1x;
   held[2] = status.key2x;
   held[3] = status.key3x;
   held[4] = status.key4x;
   held[5] = status.key5x & 0x1f;
   for (i = 0; i < 6; i++)
      for (bit = 0; held[i] >> bit && num_keys < MAX_KEYS_HELD; bit++)
         if (held[i] & (1u << bit))
            keys[num_keys++] = s_keys[i][bit];

   *hi = (u32)counter << 24;
   *lo = keys[0] << 24 | keys[1] << 16 | keys[2] << 8
      | (keys[0] ^ keys[1] ^ keys[2] ^ counter);
   return SI_DATA_SUCCESS;
}

int si_keyboard_run_buffer(si_device_t *device, u8 *buffer)
{
   switch (buffer[0])
   {
      case SI_COMMAND_STATUS:
      case SI_COMMAND_RESET:
         return si_respond_id(buffer, SI_ID_GC_KEYBOARD);
      case SI_COMMAND_DIRECT_KB:
      {
         u32 hi, lo;
         si_keyboard_get_data(device, &hi, &lo);
         return si_respond_data(buffer, hi, lo);
      }
      default:
         common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown SI command     (%#x)",
               (unsigned)buffer[0]);
         return -1;
   }
}

void si_keyboard_send_command(si_device_t *device, u32 command)
{
   si_keyboard_t *const keyboard = (si_keyboard_t*)device;
   const u32 direct              = SI_DIRECT_COMMAND(command);
   if (direct == SI_DIRECT_POLL)
      keyboard->counter = (keyboard->counter + 1) & 15;
   else if (direct != 0x00)
      common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown direct command     (%#x)", command);
}

void si_keyboard_do_state(si_device_t *device, struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, ((si_keyboard_t*)device)->counter);
}
