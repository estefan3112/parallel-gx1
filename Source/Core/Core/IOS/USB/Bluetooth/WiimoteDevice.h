/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_WIIMOTE_DEVICE_H
#define CORE_IOS_USB_BLUETOOTH_WIIMOTE_DEVICE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/USB/Bluetooth/hci.h"

RETRO_BEGIN_DECLS

struct bluetooth_emu;
struct hid_source;
struct pointer_wrap;

/* A Wii Remote as the emulated Bluetooth module has it: its connection and the L2CAP channels on
 * that. What it is told and tells goes to its source. */

/* Savestates have these two structs as they are */
typedef struct wiimote_channel
{
   int32_t state; /* CHANNEL_* */
   uint16_t psm;
   uint16_t remote_cid; /* 0 until it is accepted */
   uint16_t remote_mtu; /* 0 until it is configured */
   uint16_t padding;
} wiimote_channel_t;

typedef struct wiimote_channel_entry
{
   uint16_t cid;
   wiimote_channel_t channel;
} wiimote_channel_entry_t;

/* A remote opens three; no title opens as many as this */
#define WIIMOTE_MAX_CHANNELS 16

typedef struct wiimote_device
{
   struct bluetooth_emu *host;
   struct hid_source *source; /* NULL when nothing is connected to the slot */
   unsigned index;

   /* In savestates */
   int32_t baseband; /* BASEBAND_* */
   int32_t hid;      /* HID_* */
   bdaddr_t bdaddr;
   uint8_t uclass[HCI_CLASS_SIZE];
   uint8_t features[HCI_FEATURES_SIZE];
   uint8_t lmp_version;
   uint16_t lmp_subversion;
   uint8_t link_key[HCI_KEY_SIZE];
   char name[32];
   wiimote_channel_entry_t channels[WIIMOTE_MAX_CHANNELS]; /* sorted by ID */
   uint32_t num_channels;
   /* Updates until a button is taken as wanting a connection */
   uint8_t request_delay;
} wiimote_device_t;

/* What its next update of the 200 a second does */
typedef enum wiimote_update
{
   WIIMOTE_UPDATE_NONE,
   WIIMOTE_UPDATE_CONNECT,
   WIIMOTE_UPDATE_REPORT
} wiimote_update_t;

/* In the slot of the address's last byte, connected to what is there */
void wiimote_device_init(wiimote_device_t *device, struct bluetooth_emu *host,
      const bdaddr_t bdaddr);
void wiimote_device_do_state(wiimote_device_t *device, struct pointer_wrap *p);

/* Each time the module is updated */
void wiimote_device_update(wiimote_device_t *device);
/* 200 times a second */
wiimote_update_t wiimote_device_prepare_input(wiimote_device_t *device);
void wiimote_device_update_input(wiimote_device_t *device, wiimote_update_t update);

/* Whether it can be found and connected to: it is there and not connected */
bool wiimote_device_is_connectable(const wiimote_device_t *device);
/* Another source, which replaces the one there was; NULL is let be */
void wiimote_device_set_source(wiimote_device_t *device, struct hid_source *source);

/* The title connects to it, or lets it connect; false when it does not want that */
bool wiimote_device_connect(wiimote_device_t *device);
bool wiimote_device_accept(wiimote_device_t *device);
/* The title disconnected it */
void wiimote_device_disconnect(wiimote_device_t *device);
/* An L2CAP packet from the title, in emulated memory */
void wiimote_device_receive(wiimote_device_t *device, const uint8_t *data, uint32_t size);

/* An input report for the title, header the HID_HEADER it has; without a device it goes nowhere.
 * One is to be written where the title gets it, size bytes of it after the header, and then sent;
 * NULL where it is dropped, or there is no device. */
uint8_t *wiimote_device_new_report(wiimote_device_t *device, uint8_t header, uint32_t size);
void wiimote_device_send_report(wiimote_device_t *device);
void wiimote_device_report(wiimote_device_t *device, uint8_t header, const uint8_t *data,
      uint32_t size);

RETRO_END_DECLS

#endif
