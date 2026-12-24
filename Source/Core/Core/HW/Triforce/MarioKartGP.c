/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/MarioKartGP.h"

#include <stdlib.h>

#include "Common/BitUtils.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Triforce/IOPorts.h"
#include "InputCommon/GCPadStatus.h"

#define WHEEL_REQUEST_SIZE 10u

mario_kart_wheel_t *mario_kart_wheel_new(void)
{
   mario_kart_wheel_t *const wheel = (mario_kart_wheel_t*)calloc(1, sizeof(*wheel));
   if (!wheel)
      abort();
   wheel->base.kind = TRI_SERIAL_MARIO_KART_WHEEL;
   return wheel;
}

void mario_kart_update_ports(struct tri_ports *ports, const struct GCPadStatus *pad)
{
   u8 *const switches = ports->switch_inputs[0];

   /* TODO: Devices (e.g. Camera, Networking) can be disabled in the first status switches but it's
    * not yet fully figured out. */

   if (pad->button & PAD_BUTTON_START)
      switches[0] |= 0x80;
   if (pad->button & PAD_BUTTON_A) /* Item button */
      switches[1] |= 0x20;
   if (pad->button & PAD_BUTTON_B) /* VS-Cancel button */
      switches[1] |= 0x02;

   ports->analog_inputs[0] = common_expand_u16(pad->stickX, 8);       /* Steering */
   ports->analog_inputs[1] = common_expand_u16(pad->triggerRight, 8); /* Gas */
   ports->analog_inputs[2] = common_expand_u16(pad->triggerLeft, 8);  /* Brake */
}

void mario_kart_outputs_changed(mario_kart_wheel_t *wheel, const u8 *bits_set,
      const u8 *bits_cleared)
{
   static const tri_led_t leds[] = {
      { 0x04, "ITEM BUTTON" },
      { 0x08, "CANCEL BUTTON" }
   };

   if (bits_set[0] & 0x80)
   {
      common_log(TRI_LOG_AMBB(COMMON_LOG_LINFO), "SteeringWheel: Reset");
      wheel->init_state = 0;
   }
   tri_log_leds(leds, sizeof(leds) / sizeof(leds[0]), bits_set[0], bits_cleared[0]);
}

static void wheel_process_request(mario_kart_wheel_t *wheel, const u8 *request)
{
   const u32 command = common_read_be32(request);
   if (command != 0xffffff01)
   {
      common_log(TRI_LOG_AMBB(COMMON_LOG_LWARNING), "SteeringWheel: Unknown command: %08x",
            command);
      return;
   }

   if (TRI_HAS_DEBUG)
      common_log(TRI_LOG_AMBB(COMMON_LOG_LDEBUG),
            "SteeringWheel: FFB: centering %04x friction %04x roll %04x",
            (unsigned)common_read_be16(request + 4), (unsigned)common_read_be16(request + 6),
            (unsigned)common_read_be16(request + 8));

   /* The game seems to expect the first, no error, on power up.
    *
    * The game won't send non-zero forces unless the "POWER_ON" response, C01, is observed. After a
    * race, the game gradually lowers the force to 0 and expects a "POWER_OFF" response, C06. The
    * meaning of these responses is not really understood. Cycling between "POWER_OFF" and
    * "POWER_ON" seems to make the game happy for now.. */
   switch (wheel->init_state)
   {
      case 0:
         tri_queue_write(&wheel->base.tx, "E00", 3);
         wheel->init_state = 1;
         break;
      case 1:
         tri_queue_write(&wheel->base.tx, "C06", 3);
         wheel->init_state = 2;
         break;
      default:
         tri_queue_write(&wheel->base.tx, "C01", 3);
         wheel->init_state = 1;
         break;
   }
}

void mario_kart_wheel_update(mario_kart_wheel_t *wheel)
{
   tri_queue_t *const rx = &wheel->base.rx;
   while (tri_queue_count(rx) >= WHEEL_REQUEST_SIZE)
   {
      wheel_process_request(wheel, tri_queue_bytes(rx));
      tri_queue_consume(rx, WHEEL_REQUEST_SIZE);
   }
}

void mario_kart_wheel_do_state(mario_kart_wheel_t *wheel, struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, wheel->init_state);
}
