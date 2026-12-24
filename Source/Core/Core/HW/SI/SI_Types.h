/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_TYPES_H
#define CORE_HW_SI_SI_TYPES_H

/* What can be on a controller port. Some of them answer with the same ID. The settings and the
 * states keep the numbers. */
typedef enum si_device_kind
{
   SIDEVICE_NONE = 0,
   SIDEVICE_N64_MIC,
   SIDEVICE_N64_KEYBOARD,
   SIDEVICE_N64_MOUSE,
   SIDEVICE_N64_CONTROLLER,
   SIDEVICE_GC_GBA,
   SIDEVICE_GC_CONTROLLER,
   SIDEVICE_GC_KEYBOARD,
   SIDEVICE_GC_STEERING,
   SIDEVICE_DANCEMAT,
   SIDEVICE_GC_TARUKONGA,
   SIDEVICE_AM_BASEBOARD,
   SIDEVICE_WIIU_ADAPTER,
   SIDEVICE_GC_GBA_EMULATED
} si_device_kind_t;

#endif
