/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_IPL_H
#define CORE_HW_EXI_EXI_DEVICE_IPL_H

/* The mask ROM's chip: the boot ROM with the fonts, the RTC, the SRAM and the UART */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

/* 2000-01-01 00:00:00, in seconds since 1970 */
#define EXI_IPL_GC_EPOCH 0x386d4380u

/* The emulated clock's time, in seconds since epoch */
u32 exi_ipl_emulated_time(core_system_t *system, u32 epoch);

/* Undoes the boot ROM's scrambling, in place */
void exi_ipl_descramble(u8 *data, u32 size);

/* Used to indicate disc changes on the Wii, as insane as that sounds. However, the name is
 * definitely RTCFlag, as the code that gets it is __OSGetRTCFlags and __OSClearRTCFlags in OSRtc.o
 * (based on symbols from Kirby's Dream Collection). This may simply be a single byte that gets
 * repeated 4 times by some EXI quirk, as reading it gives the value repeated 4 times but code only
 * checks the first bit. */
#define EXI_RTC_FLAG_EJECT_BUTTON 0x01010101u
#define EXI_RTC_FLAG_DISC_CHANGED 0x02020202u
extern u32 exi_ipl_rtc_flags;

/* The calls of EXI_Device.h */
exi_device_t *exi_ipl_new(core_system_t *system);
void exi_ipl_free(exi_device_t *device);
void exi_ipl_set_cs(exi_device_t *device, u32 cs);
void exi_ipl_transfer_byte(exi_device_t *device, u8 *byte);
void exi_ipl_do_state(exi_device_t *device, struct pointer_wrap *p);
/* The next size bytes of the ROM right to dest; false, and nothing is done, where something else is
 * being read */
bool exi_ipl_read_rom(exi_device_t *device, u8 *dest, u32 size);

RETRO_END_DECLS

#endif
