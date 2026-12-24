/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/FZeroAX.h"

#include <stdlib.h>

#include "Common/BitUtils.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Triforce/IOPorts.h"
#include "InputCommon/GCPadStatus.h"

#define WHEEL_REQUEST_SIZE 4u

/* The wheel's init_state */
#define WHEEL_CALIBRATING 1
#define WHEEL_CONTROLLED 2

f_zero_wheel_t *f_zero_wheel_new(void)
{
   f_zero_wheel_t *const wheel = (f_zero_wheel_t*)calloc(1, sizeof(*wheel));
   if (!wheel)
      abort();
   wheel->base.kind = TRI_SERIAL_F_ZERO_WHEEL;
   return wheel;
}

void f_zero_update_ports(struct tri_ports *ports, const struct GCPadStatus *pad)
{
   const f_zero_wheel_t *const wheel = ports->f_zero_wheel;
   u8 *const switches                = ports->switch_inputs[0];

   /* Horizontal Scanning Frequency switch. Required for booting via Sega Boot. */
   ports->status_switches[0] &= ~0x20u;

   if (pad->button & PAD_BUTTON_START)
      switches[0] |= 0x80;
   if (pad->button & PAD_BUTTON_RIGHT) /* View Change 1 */
      switches[0] |= 0x20;
   if (pad->button & PAD_BUTTON_LEFT)  /* View Change 2 */
      switches[0] |= 0x10;
   if (pad->button & PAD_BUTTON_UP)    /* View Change 3 */
      switches[0] |= 0x08;
   if (pad->button & PAD_BUTTON_DOWN)  /* View Change 4 */
      switches[0] |= 0x04;
   if (pad->button & PAD_BUTTON_A)     /* Boost */
      switches[0] |= 0x02;
   if (pad->button & PAD_BUTTON_X)     /* Paddle left */
      ports->switch_inputs[1][0] |= 0x20;
   if (pad->button & PAD_BUTTON_Y)     /* Paddle right */
      ports->switch_inputs[1][0] |= 0x10;

   /* Steering. The X position is the wheel's own during initialization, to make the calibration
    * happy. */
   if (wheel->init_state == WHEEL_CALIBRATING)
      ports->analog_inputs[0] = (u16)(wheel->servo_position * (1 << 9) + TRI_ANALOG_NEUTRAL);
   else
      ports->analog_inputs[0] = common_expand_u16(pad->stickX, 8);
   ports->analog_inputs[1] = common_expand_u16(pad->stickY, 8);
   ports->analog_inputs[4] = common_expand_u16(pad->triggerRight, 8); /* Gas */
   ports->analog_inputs[5] = common_expand_u16(pad->triggerLeft, 8);  /* Brake */
   ports->analog_inputs[6] = TRI_ANALOG_NEUTRAL;                      /* Seat Motion */
}

void f_zero_update_seat(struct tri_ports *ports)
{
   /* Not fully understood trickery to satisfy the game's initialization sequence.
    * 0xa0 and 0x60 are states too. */
   switch (common_read_be16(ports->generic_outputs + 1) >> 2)
   {
      case 0x70:
         ports->seat_delay++;
         if (ports->seat_delay % 10 == 0)
            ports->seat_reply = 0xfb;
         break;
      case 0xf0:
         ports->seat_reply = 0xf0;
         break;
      default:
         break;
   }

   ports->switch_inputs[0][0] |= 0x01; /* the seatbelt is on */
   ports->switch_inputs[0][1]  = ports->seat_reply & 0xf0;
   /* In the second player's first, 0x08 is the left sensor, 0x04 the right one and 0x02 the motion
    * stop: none of them is on */
   ports->switch_inputs[1][1]  = (u8)(ports->seat_reply << 4);
}

void f_zero_update_monster(struct tri_ports *ports)
{
   /* The seatbelt is on. The sensor, the first player's 0x01, the emergency switch, 0x08, and the
    * service one, 0x04, are not. */
   ports->switch_inputs[1][0] |= 0x02;
}

void f_zero_outputs_changed(const u8 *bits_set, const u8 *bits_cleared)
{
   static const tri_led_t leds[] = {
      { 0x80, "START BUTTON" },
      { 0x20, "VIEW CHANGE 1" },
      { 0x10, "VIEW CHANGE 2" },
      { 0x08, "VIEW CHANGE 3" },
      { 0x04, "VIEW CHANGE 4" },
      { 0x40, "BOOST" }
   };
   tri_log_leds(leds, sizeof(leds) / sizeof(leds[0]), bits_set[0], bits_cleared[0]);
}

static void wheel_process_request(f_zero_wheel_t *wheel, const u8 *request)
{
   /* Simple 4 byte response. */
   static const u8 response[4] = { 0, 0, 0, 0 };

   /* The first byte is XOR'd with 0x80. */
   switch (request[0] ^ 0x80)
   {
      case 4: /* Move Steering Wheel */
         /* This seems to be a u8 value but the MSb is the LSb of the previous byte.
          * e.g. 01 7f -> ff
          *
          * This produces a value in the range around [-56, +56]. */
         wheel->servo_position = (s8)(0x80 - ((u8)(request[1] << 7) | request[2]));
         if (TRI_HAS_DEBUG)
            common_log(TRI_LOG_AMBB(COMMON_LOG_LDEBUG), "SteeringWheel: servo_position: %d",
                  (int)wheel->servo_position);
         break;
      case 7: /* Switch back to normal controls */
         wheel->init_state = WHEEL_CONTROLLED;
         break;
      case 0x7f: /* Reset */
         wheel->init_state = WHEEL_CALIBRATING;
         break;
      default:
         /* 0 is power on/off? Sent before force commands: 00 01, sent after force commands: 00 00.
          * 1 is Set Maximum? There are 2, 6 and 9 too. */
         break;
   }
   tri_queue_write(&wheel->base.tx, response, sizeof(response));
}

void f_zero_wheel_update(f_zero_wheel_t *wheel)
{
   tri_queue_t *const rx = &wheel->base.rx;
   while (tri_queue_count(rx) >= WHEEL_REQUEST_SIZE)
   {
      const u8 *const request = tri_queue_bytes(rx);
      /* The first byte is XOR'd with 0x80. The last byte is an XOR of the previous bytes. */
      if ((request[0] ^ request[1] ^ request[2] ^ request[3]) != 0x80)
      {
         common_log(TRI_LOG_AMBB(COMMON_LOG_LWARNING), "SteeringWheel: Bad checksum!");
         tri_queue_consume(rx, 1);
         continue;
      }
      wheel_process_request(wheel, request);
      tri_queue_consume(rx, WHEEL_REQUEST_SIZE);
   }
}

void f_zero_wheel_do_state(f_zero_wheel_t *wheel, struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, wheel->init_state);
   POINTER_WRAP_DO(p, wheel->servo_position);
}
