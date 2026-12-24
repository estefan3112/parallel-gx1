/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_ES_ES_DEVICE_H
#define CORE_IOS_ES_ES_DEVICE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/es: its commands go to EsCore.h, but for those that have the kernel launch a title or change
 * the PPC's user */

/* When the emulation starts */
void ios_es_register_events(core_timing_t *timing);
/* NULL when out of memory */
ios_device_t *ios_es_device_new(ios_kernel_t *kernel);

/* Once the kernel has it: the PPC can use IOS after the time that takes, and a title that IOS was
 * reloaded for goes on */
void ios_es_start(ios_kernel_t *kernel);

/* These two are for a kernel that is not MIOS's */

/* Starts a title of the NAND: at once when the emulation is not running, or else in the time it
 * takes, and with hang_ppc the PPC waits until then. False when it cannot be started. */
bool ios_es_launch_title(ios_kernel_t *kernel, uint64_t title_id, bool hang_ppc);
/* Makes a disc's title the one that runs */
int32_t ios_es_verify_disc(ios_kernel_t *kernel, const es_blob_t *tmd, const es_blob_t *ticket);

RETRO_END_DECLS

#endif
