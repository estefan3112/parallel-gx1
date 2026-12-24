/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_GCPADSTATUS_H
#define INPUTCOMMON_GCPADSTATUS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

enum
{
   PAD_USE_ORIGIN = 0x0080,
   PAD_GET_ORIGIN = 0x2000,
   PAD_ERR_STATUS = 0x8000
};

enum PadButton
{
   PAD_BUTTON_LEFT = 0x0001,
   PAD_BUTTON_RIGHT = 0x0002,
   PAD_BUTTON_DOWN = 0x0004,
   PAD_BUTTON_UP = 0x0008,
   PAD_TRIGGER_Z = 0x0010,
   PAD_TRIGGER_R = 0x0020,
   PAD_TRIGGER_L = 0x0040,
   PAD_BUTTON_A = 0x0100,
   PAD_BUTTON_B = 0x0200,
   PAD_BUTTON_X = 0x0400,
   PAD_BUTTON_Y = 0x0800,
   PAD_BUTTON_START = 0x1000
};

enum SwitchButton
{
   SWITCH_TEST = 0x0001,
   SWITCH_SERVICE = 0x0002,
   SWITCH_COIN = 0x0004
};

/* A GameCube controller's state: its sticks centered, its triggers released, connected */
#define GC_PAD_MAIN_STICK_CENTER_X 0x80
#define GC_PAD_MAIN_STICK_CENTER_Y 0x80
#define GC_PAD_MAIN_STICK_RADIUS 0x7f
#define GC_PAD_C_STICK_CENTER_X 0x80
#define GC_PAD_C_STICK_CENTER_Y 0x80
#define GC_PAD_C_STICK_RADIUS 0x7f

#ifdef __cplusplus
/* C++ makes one as gc_pad_status_init does */
#define GC_PAD_STATUS_DEFAULT(v) = v
#else
#define GC_PAD_STATUS_DEFAULT(v)
#endif

typedef struct GCPadStatus
{
#ifdef __cplusplus
   static const uint8_t MAIN_STICK_CENTER_X = GC_PAD_MAIN_STICK_CENTER_X;
   static const uint8_t MAIN_STICK_CENTER_Y = GC_PAD_MAIN_STICK_CENTER_Y;
   static const uint8_t MAIN_STICK_RADIUS = GC_PAD_MAIN_STICK_RADIUS;
   static const uint8_t C_STICK_CENTER_X = GC_PAD_C_STICK_CENTER_X;
   static const uint8_t C_STICK_CENTER_Y = GC_PAD_C_STICK_CENTER_Y;
   static const uint8_t C_STICK_RADIUS = GC_PAD_C_STICK_RADIUS;
#endif

   uint16_t button GC_PAD_STATUS_DEFAULT(0); /* Or-ed PAD_BUTTON_* and PAD_TRIGGER_* bits */
   uint8_t stickX GC_PAD_STATUS_DEFAULT(GC_PAD_MAIN_STICK_CENTER_X); /* 0 <= stickX <= 255 */
   uint8_t stickY GC_PAD_STATUS_DEFAULT(GC_PAD_MAIN_STICK_CENTER_Y); /* 0 <= stickY <= 255 */
   uint8_t substickX GC_PAD_STATUS_DEFAULT(GC_PAD_C_STICK_CENTER_X); /* 0 <= substickX <= 255 */
   uint8_t substickY GC_PAD_STATUS_DEFAULT(GC_PAD_C_STICK_CENTER_Y); /* 0 <= substickY <= 255 */
   uint8_t triggerLeft GC_PAD_STATUS_DEFAULT(0);                     /* 0 <= triggerLeft  <= 255 */
   uint8_t triggerRight GC_PAD_STATUS_DEFAULT(0);                    /* 0 <= triggerRight <= 255 */
   uint8_t analogA GC_PAD_STATUS_DEFAULT(0);                         /* 0 <= analogA      <= 255 */
   uint8_t analogB GC_PAD_STATUS_DEFAULT(0);                         /* 0 <= analogB      <= 255 */
   /* Triforce */
   uint8_t switches GC_PAD_STATUS_DEFAULT(0);
   bool isConnected GC_PAD_STATUS_DEFAULT(true);
} GCPadStatus;

/* As C++ makes one: released, centered and connected */
static INLINE void gc_pad_status_init(GCPadStatus *status)
{
   status->button = 0;
   status->stickX = GC_PAD_MAIN_STICK_CENTER_X;
   status->stickY = GC_PAD_MAIN_STICK_CENTER_Y;
   status->substickX = GC_PAD_C_STICK_CENTER_X;
   status->substickY = GC_PAD_C_STICK_CENTER_Y;
   status->triggerLeft = 0;
   status->triggerRight = 0;
   status->analogA = 0;
   status->analogB = 0;
   status->switches = 0;
   status->isConnected = true;
}

#endif
