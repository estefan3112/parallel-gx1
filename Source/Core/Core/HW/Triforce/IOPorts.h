/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_IO_PORTS_H
#define CORE_HW_TRIFORCE_IO_PORTS_H

/* The Triforce's GPIO peripherals, which connect to JVS-IO and each other in ways that are each
 * game's own */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HW/DVD/AMMediaboard.h"

RETRO_BEGIN_DECLS

struct f_zero_wheel;
struct ic_card_reader;
struct mario_kart_wheel;
struct pointer_wrap;

#define TRI_PLAYERS 2
#define TRI_COIN_SLOTS 2
#define TRI_STATUS_SWITCH_BYTES 2
#define TRI_SWITCH_INPUT_BYTES 2 /* a player's */
#define TRI_ANALOG_INPUTS 8
#define TRI_GENERIC_OUTPUT_BYTES 4

#define TRI_ANALOG_NEUTRAL 0x8000

typedef struct tri_ports
{
   /* The game, and what of its is connected here, lent; NULL where it has none */
   am_game_type_t game;
   struct ic_card_reader *card_readers[TRI_PLAYERS];
   struct f_zero_wheel *f_zero_wheel;
   struct mario_kart_wheel *mario_kart_wheel;

   u8 status_switches[TRI_STATUS_SWITCH_BYTES];
   u8 generic_outputs[TRI_GENERIC_OUTPUT_BYTES];

   /* The inputs, as of the last update */
   u8 system_inputs; /* the first byte in JVSIO switch input data */
   u8 switch_inputs[TRI_PLAYERS][TRI_SWITCH_INPUT_BYTES];
   u16 analog_inputs[TRI_ANALOG_INPUTS];
   bool coin_inputs[TRI_COIN_SLOTS];

   /* The motion of F-Zero AX's seat */
   u32 seat_delay;
   u8 seat_reply;
} tri_ports_t;

/* With nothing connected */
void tri_ports_init(tri_ports_t *ports, am_game_type_t game);
/* The inputs are read. Bit n of baseboards is whether controller port n has a baseboard. */
void tri_ports_update(tri_ports_t *ports, u32 baseboards);
void tri_ports_do_state(tri_ports_t *ports, struct pointer_wrap *p);

/* The game's outputs: the ones past size stay as they are */
void tri_ports_set_generic_outputs(tri_ports_t *ports, const u8 *bytes, u32 size);

/* An output that is a light, for the log */
typedef struct tri_led
{
   u8 bit;
   const char *name;
} tri_led_t;

void tri_log_leds(const tri_led_t *leds, u32 count, u8 bits_set, u8 bits_cleared);

RETRO_END_DECLS

#endif
