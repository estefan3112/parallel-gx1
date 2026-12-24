/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/Touchscreen.h"

#include <stdlib.h>

#include "Common/BitUtils.h"
#include "Core/HW/GCPad.h"

tri_serial_t *touchscreen_new(void)
{
   tri_serial_t *const screen = (tri_serial_t*)calloc(1, sizeof(*screen));
   if (!screen)
      abort();
   screen->kind = TRI_SERIAL_TOUCHSCREEN;
   return screen;
}

void touchscreen_update(tri_serial_t *screen)
{
   /* We currently feed the touch screen from c-stick and right-trigger just to make it usable.
    * TODO: Expose it in a better way.
    *
    * For reference, the game does something like this to scale the values from 0-4095. Note the
    * offsets of 4. Someone who cares more might want to compensate for that.
    *
    * x = s32(0.15625f * x) + 4;
    * y = s32(480.f - (0.1171875f * y)) + 4; */
   const GCPadStatus pad = pad_get_status(0);
   const u16 x           = common_expand_u16(pad.substickX, 4);
   const u16 y           = common_expand_u16(pad.substickY, 4);
   const u32 input_size  = tri_queue_count(&screen->rx);
   /* A packet of the "SmartSet Data Protocol" */
   u8 packet[10];
   u8 checksum = 0xaa;
   u32 i;

   if (input_size)
   {
      /* The Key of Avalon doesn't write to the device, it only reads. */
      common_log(TRI_LOG_AMBB(COMMON_LOG_LWARNING),
            "Unexpected write of %u bytes to touchscreen.", input_size);
      tri_queue_consume(&screen->rx, input_size);
   }

   packet[0] = 0x55;        /* the lead-in */
   packet[1] = 0x54;        /* the command, always this */
   packet[2] = 0xff;        /* the status, which the game seems to ignore */
   packet[3] = (u8)x;       /* little endian, 0-4095, as the next */
   packet[4] = (u8)(x >> 8);
   packet[5] = (u8)y;
   packet[6] = (u8)(y >> 8);
   packet[7] = pad.triggerRight; /* the pressure */
   packet[8] = 0;
   for (i = 0; i < sizeof(packet) - 1; i++)
      checksum += packet[i];
   packet[9] = checksum;

   /* Our touchscreen conveniently produces exactly one packet every update.
    * I'm guessing the real hardware doesn't produce ~60hz input perfectly in-sync with SI updates,
    * but Avalon doesn't seem to mind. */
   tri_queue_write(&screen->tx, packet, sizeof(packet));
}
