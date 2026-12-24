/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTE_COMMON_HID_SOURCE_H
#define CORE_HW_WIIMOTE_COMMON_HID_SOURCE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* From the HID specification (HID_010_SPC_PFL/1.0) */
#define HID_TYPE_HANDSHAKE 0
#define HID_TYPE_SET_REPORT 5
#define HID_TYPE_DATA 0xA
#define HID_HANDSHAKE_SUCCESS 0
#define HID_PARAM_INPUT 1
#define HID_PARAM_OUTPUT 2
/* A report's first byte */
#define HID_HEADER(type, param) ((uint8_t)((type) << 4 | (param)))

struct wiimote_device;
typedef struct hid_source hid_source_t;

/* A Wii Remote, emulated or real, behind what the emulated Bluetooth has in its slot
 * (IOS/USB/Bluetooth/WiimoteDevice.h). All of it on the CPU thread. */
typedef struct hid_source_ops
{
   /* The slot it is in */
   void (*set_index)(hid_source_t *source, uint8_t index);
   /* The connection is there, or gone */
   void (*linked)(hid_source_t *source);
   void (*unlinked)(hid_source_t *source);
   /* About 200 times a second while its channels are open, each remote's prepare before the first
    * update: takes in its controls, and then sends a report of them */
   void (*prepare)(hid_source_t *source, bool is_sensor_bar_on);
   void (*update)(hid_source_t *source);
   /* A report to it, without the header */
   void (*output)(hid_source_t *source, const uint8_t *data, uint32_t size);
   /* Whether a button is held, by which a remote that is not connected wants to be */
   bool (*is_button_held)(hid_source_t *source);
} hid_source_ops_t;

/* The start of each one's own struct */
struct hid_source
{
   const hid_source_ops_t *ops;
   struct wiimote_device *target; /* where its reports go; NULL for nowhere */
};

/* The one in the slot; NULL for an empty one (HW/Wiimote.cpp) */
hid_source_t *wiimote_hid_source(unsigned index);

RETRO_END_DECLS

#endif
