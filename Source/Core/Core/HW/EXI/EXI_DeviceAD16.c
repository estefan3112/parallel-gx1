/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceAD16.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"

/* The commands */
#define AD16_INIT 0x00
#define AD16_WRITE 0xa0
#define AD16_READ 0xa2

typedef struct exi_ad16
{
   exi_device_t base;
   /* STATE_TO_SAVE */
   u32 position;
   u32 command;
   u8 reg[4];
} exi_ad16_t;

exi_device_t *exi_ad16_new(void)
{
   exi_ad16_t *const ad16 = (exi_ad16_t*)calloc(1, sizeof(*ad16));
   if (!ad16)
      abort();
   ad16->base.device_class = EXI_CLASS_AD16;
   return &ad16->base;
}

void exi_ad16_set_cs(exi_device_t *device, u32 cs)
{
   if (cs)
      ((exi_ad16_t*)device)->position = 0;
}

void exi_ad16_transfer_byte(exi_device_t *device, u8 *byte)
{
   static const u8 id[4]  = { 0x04, 0x12, 0x00, 0x00 };
   exi_ad16_t *const ad16 = (exi_ad16_t*)device;
   const u32 position     = ad16->position++;

   if (position == 0)
   {
      ad16->command = *byte;
      return;
   }

   switch (ad16->command)
   {
      case AD16_INIT:
         memcpy(ad16->reg, id, sizeof(id));
         if (position >= 2 && position <= 5)
            *byte = id[position - 2];
         break;
      case AD16_WRITE:
         if (position <= 4)
            ad16->reg[position - 1] = *byte;
         if (position == 4)
         {
            common_log(COMMON_LOG_LINFO, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__,
                  "AD16 received: 0x%02X%02X%02X%02X", (unsigned)ad16->reg[0],
                  (unsigned)ad16->reg[1], (unsigned)ad16->reg[2], (unsigned)ad16->reg[3]);
         }
         break;
      case AD16_READ:
         if (position <= 4)
            *byte = ad16->reg[position - 1];
         break;
      default:
         break;
   }
}

void exi_ad16_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_ad16_t *const ad16 = (exi_ad16_t*)device;
   POINTER_WRAP_DO(p, ad16->position);
   POINTER_WRAP_DO(p, ad16->command);
   POINTER_WRAP_DO(p, ad16->reg);
}
