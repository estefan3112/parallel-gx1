/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_MICROPHONE_H
#define CORE_IOS_USB_USB_MICROPHONE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_spsc.h>

#include "Core/Config/MainSettings.h"
#include "Core/IOS/USB/UsbTransfer.h"

RETRO_BEGIN_DECLS

struct retro_microphone;

/* The frontend's microphone as an emulated one has it: signed 16-bit samples of one channel. The
 * frontend's thread records them and the emulation thread, which has the rest, reads them. */
typedef struct usb_microphone
{
   /* Set before it is opened */
   config_int_t *volume; /* in decibels, added to what it is */
   config_bool_t *is_muted_by_user;
   bool is_big_endian;

   /* By the title, at any time */
   retro_atomic_int_t is_on;
   retro_atomic_int_t is_muted;

   struct retro_microphone *source; /* NULL when it is closed */
   uint32_t rate;
   retro_spsc_t samples; /* set up from the first time it is opened on */
   bool has_samples;

   /* TODO: How hardware has it */
   retro_atomic_int_t loudness; /* up to 0x4000 */
   /* The recording thread's, of the samples since it was last changed */
   uint32_t num_measured;
   uint32_t peak;
} usb_microphone_t;

/* Records at that rate, with room for that many samples; also to change these. Without a
 * microphone it has nothing to read. */
void usb_microphone_open(usb_microphone_t *microphone, uint32_t rate, uint32_t room);
/* It can be opened again */
void usb_microphone_close(usb_microphone_t *microphone);
void usb_microphone_free(usb_microphone_t *microphone);

/* What was recorded goes into an isochronous transfer, where there is enough to fill it, else
 * nothing; false when its buffer is not in emulated memory */
bool usb_microphone_transfer(usb_microphone_t *microphone, const usb_transfer_t *transfer);
/* 0 when it is muted */
uint16_t usb_microphone_loudness(usb_microphone_t *microphone);

/* Records what there is, on the frontend's thread, inside libretro_microphone_poll_gate */
void usb_microphone_poll(usb_microphone_t *microphone);

RETRO_END_DECLS

#endif
