/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_INFINITY_BASE_H
#define CORE_IOS_USB_INFINITY_BASE_H

#include <stdint.h>

#include <boolean.h>
#include <queues/retro_deque.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

#define INFINITY_NUM_BLOCKS 0x14
#define INFINITY_BLOCK_SIZE 0x10
#define INFINITY_FIGURE_SIZE (INFINITY_NUM_BLOCKS * INFINITY_BLOCK_SIZE)

/* A response owed to the next interrupt transfer */
typedef struct infinity_query
{
   uint8_t bytes[32];
} infinity_query_t;
RETRO_DEQUE_DEFINE(infinity_queries, infinity_query_t);

typedef struct infinity_figure
{
   RFILE *file; /* owned */
   uint8_t data[INFINITY_FIGURE_SIZE];
   bool present;
   uint8_t order_added; /* 255 until it is first placed */
} infinity_figure_t;

/* Where a figure goes on the base, as a frontend lays it out */
enum infinity_ui_position
{
   INFINITY_UI_HEXAGON_DISC_ONE = 0,
   INFINITY_UI_HEXAGON_DISC_TWO,
   INFINITY_UI_HEXAGON_DISC_THREE,
   INFINITY_UI_PLAYER_ONE,
   INFINITY_UI_P1_ABILITY_ONE,
   INFINITY_UI_P1_ABILITY_TWO,
   INFINITY_UI_PLAYER_TWO,
   INFINITY_UI_P2_ABILITY_ONE,
   INFINITY_UI_P2_ABILITY_TWO,
   INFINITY_UI_POSITIONS
};

typedef struct infinity_base
{
   infinity_figure_t figures[INFINITY_UI_POSITIONS];
   /* figures placed, announced at the next interrupt transfers */
   infinity_queries_t added_removed;
   /* the game's random number generator's state, from its seed */
   uint32_t random_a;
   uint32_t random_b;
   uint32_t random_c;
   uint32_t random_d;
   uint8_t figure_order;
} infinity_base_t;

void infinity_base_init(infinity_base_t *base);
/* the figures' files closed */
void infinity_base_deinit(infinity_base_t *base);

/* The figure whose INFINITY_FIGURE_SIZE octets are buf placed at position, saved to file, which
 * it takes. Its name, or "Unknown Figure"; NULL where position is none, file then closed. */
const char *infinity_base_load_figure(infinity_base_t *base, const uint8_t *buf, RFILE *file,
      enum infinity_ui_position position);
/* The name of the figure with the number, or "Unknown Figure" */
const char *infinity_base_find_figure(uint32_t number);

/* A figure placed or removed: its response, popped into reply (32 octets) */
bool infinity_base_has_added_removed(const infinity_base_t *base);
void infinity_base_pop_added_removed(infinity_base_t *base, uint8_t *reply);

/* Each answers a command into reply, 32 octets */
void infinity_base_blank_response(uint8_t sequence, uint8_t *reply);
void infinity_base_present_figures(const infinity_base_t *base, uint8_t sequence,
      uint8_t *reply);
void infinity_base_figure_identifier(infinity_base_t *base, uint8_t fig_num, uint8_t sequence,
      uint8_t *reply);
void infinity_base_query_block(infinity_base_t *base, uint8_t fig_num, uint8_t block,
      uint8_t *reply, uint8_t sequence);
void infinity_base_write_block(infinity_base_t *base, uint8_t fig_num, uint8_t block,
      const uint8_t *src, uint8_t *reply, uint8_t sequence);
/* buf: the command, its seed at 4 to 11 */
void infinity_base_descramble_and_seed(infinity_base_t *base, const uint8_t *buf,
      uint8_t sequence, uint8_t *reply);
void infinity_base_next_and_scramble(infinity_base_t *base, uint8_t sequence, uint8_t *reply);

RETRO_END_DECLS

#endif
