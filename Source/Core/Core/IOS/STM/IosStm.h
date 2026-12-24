/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_STM_IOS_STM_H
#define CORE_IOS_STM_IOS_STM_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* STM, IOS's state manager: the console's power, lights and buttons */

/* /dev/stm/immediate, which does what it is told, and /dev/stm/eventhook, a request to which waits
 * for a button; NULL when out of memory */
ios_device_t *ios_stm_immediate_device_new(ios_kernel_t *kernel);
ios_device_t *ios_stm_eventhook_device_new(ios_kernel_t *kernel);

/* The console's buttons */
#define STM_EVENT_RESET 0x00020000u
#define STM_EVENT_POWER 0x00000800u

/* Whether software waits for one */
bool ios_stm_has_hook(const ios_kernel_t *kernel);
/* Presses one, which only that software notices */
void ios_stm_trigger(ios_kernel_t *kernel, uint32_t event);

RETRO_END_DECLS

#endif
