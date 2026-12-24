/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_DI_DI_DEVICE_H
#define CORE_IOS_DI_DI_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/DVD/DVDInterfaceC.h"
#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/di, the disc drive: the DI's registers written as IOS does, and the partition that is open.
 * A partition is its offset on the disc or DISC_PARTITION_NONE (DiscIO/VolumeC.h). */

/* When the emulation starts */
void ios_di_register_events(core_timing_t *timing);
/* NULL when out of memory */
ios_device_t *ios_di_device_new(ios_kernel_t *kernel);

/* The DVD interface is done with a command that was for IOS */
void ios_di_finish_command(dvd_interrupt_t interrupt);
/* The one that is open, also when there is no IOS */
uint64_t ios_di_current_partition(void);
/* Opens a partition as a disc's game finds it */
void ios_di_set_partition(uint64_t partition);

RETRO_END_DECLS

#endif
