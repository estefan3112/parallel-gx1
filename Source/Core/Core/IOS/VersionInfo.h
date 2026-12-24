/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_VERSION_INFO_H
#define CORE_IOS_VERSION_INFO_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/MemmapC.h"

RETRO_BEGIN_DECLS

/* What the versions of IOS have, and what each tells software in memory */

#define IOS_VERSION_BC 0x100u
#define IOS_VERSION_MIOS 0x101u

/* Modules. Those there always are, the kernel, ES, FS, STM, DI, OH0 and OH1, have none. */
#define IOS_FEATURE_SDIO (1u << 1)
#define IOS_FEATURE_SO (1u << 2)
#define IOS_FEATURE_ETHERNET (1u << 3)
#define IOS_FEATURE_KD (1u << 4)
#define IOS_FEATURE_SSL (1u << 5)
#define IOS_FEATURE_NCD (1u << 6)
#define IOS_FEATURE_WIFI (1u << 7)
#define IOS_FEATURE_USB_KBD (1u << 8)
#define IOS_FEATURE_USB_HIDV4 (1u << 9)
#define IOS_FEATURE_SDV2 (1u << 10)
/* USB, USB_VEN, USB_HUB, USB_MSC, OHCI0 and USB_HIDv5 */
#define IOS_FEATURE_NEW_USB (1u << 11)
#define IOS_FEATURE_EHCI (1u << 12)
/* WFSSRV, WFSI and USB_SHARED */
#define IOS_FEATURE_WFS (1u << 13)

/* The IOS_FEATURE_* bits of a version */
uint32_t ios_version_features(uint32_t version);
/* False for an IOS that is not emulated; true for any other title */
bool ios_title_is_emulated(uint64_t title_id);

/* What that IOS writes to memory: all of it to boot a PPC title, or, with reload, only what changes
 * with the IOS as another one takes over. False when it is not known, with nothing written. */
bool ios_setup_memory(memory_manager_t* memory, uint64_t title_id, bool reload);
/* The sizes of memory once more, for what overwrote them, when it has others than a Wii's */
void ios_override_memory_sizes(memory_manager_t* memory, bool reload);

RETRO_END_DECLS

#endif
