/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_SKYLANDER_PORTAL_H
#define CORE_IOS_USB_SKYLANDER_PORTAL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.h"

RETRO_BEGIN_DECLS

/* The status is 32 bits, 2 per figure */
#define SKY_MAX_FIGURES 16

enum sky_status
{
   SKY_STATUS_REMOVED  = 0,
   SKY_STATUS_READY    = 1,
   SKY_STATUS_REMOVING = 2,
   SKY_STATUS_ADDED    = 3
};

typedef struct sky_slot
{
   sky_figure_t *figure; /* owned */
   uint8_t status;
   /* the statuses still to report, oldest first; activating queues two at most */
   uint8_t queued_status[2];
   uint8_t queued_status_count;
   uint32_t last_id;
} sky_slot_t;

typedef struct sky_led_color
{
   uint8_t red;
   uint8_t green;
   uint8_t blue;
} sky_led_color_t;

typedef struct sky_portal
{
   sky_slot_t slots[SKY_MAX_FIGURES];
   sky_led_color_t color_right;
   sky_led_color_t color_left;
   sky_led_color_t color_trap;
   uint8_t interrupt_counter;
   bool activated;
} sky_portal_t;

void sky_portal_init(sky_portal_t *portal);
/* the figures freed */
void sky_portal_deinit(sky_portal_t *portal);

void sky_portal_activate(sky_portal_t *portal);
void sky_portal_deactivate(sky_portal_t *portal);
bool sky_portal_is_activated(const sky_portal_t *portal);
/* side: 0 right, 1 left and right, 2 left, 3 trap */
void sky_portal_set_leds(sky_portal_t *portal, uint8_t side, uint8_t red, uint8_t green,
      uint8_t blue);

/* out: 64 octets, the status interrupt response */
void sky_portal_get_status(sky_portal_t *portal, uint8_t *out);
/* reply: the 'Q' and 'W' responses' first 19 octets */
void sky_portal_query_block(const sky_portal_t *portal, uint8_t sky_num, uint8_t block,
      uint8_t *reply);
void sky_portal_write_block(sky_portal_t *portal, uint8_t sky_num, uint8_t block,
      const uint8_t *src, uint8_t *reply);

RETRO_END_DECLS

#endif
