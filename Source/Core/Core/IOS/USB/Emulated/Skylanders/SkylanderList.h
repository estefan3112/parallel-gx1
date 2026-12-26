/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_SKYLANDER_LIST_H
#define CORE_IOS_USB_SKYLANDER_LIST_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

enum sky_game
{
   SKY_GAME_SPYROS_ADV = 0,
   SKY_GAME_GIANTS,
   SKY_GAME_SWAP_FORCE,
   SKY_GAME_TRAP_TEAM,
   SKY_GAME_SUPERCHARGERS
};

enum sky_type
{
   SKY_TYPE_SKYLANDER = 1,
   SKY_TYPE_GIANT,
   SKY_TYPE_SWAPPER,
   SKY_TYPE_TRAP_MASTER,
   SKY_TYPE_MINI,
   SKY_TYPE_ITEM,
   SKY_TYPE_TROPHY,
   SKY_TYPE_VEHICLE,
   SKY_TYPE_TRAP,
   SKY_TYPE_UNKNOWN
};

enum sky_element
{
   SKY_ELEMENT_MAGIC = 1,
   SKY_ELEMENT_FIRE,
   SKY_ELEMENT_AIR,
   SKY_ELEMENT_LIFE,
   SKY_ELEMENT_UNDEAD,
   SKY_ELEMENT_EARTH,
   SKY_ELEMENT_WATER,
   SKY_ELEMENT_TECH,
   SKY_ELEMENT_DARK,
   SKY_ELEMENT_LIGHT,
   SKY_ELEMENT_OTHER
};

typedef struct sky_data
{
   const char *name;
   enum sky_game game;
   enum sky_element element;
   enum sky_type type;
} sky_data_t;

/* The known figure with this ID and variant, or NULL */
const sky_data_t *sky_find(uint16_t figure_id, uint16_t variant_id);

/* What a figure of the type keeps data as: SKY_TYPE_SKYLANDER, SKY_TYPE_TROPHY or
 * SKY_TYPE_UNKNOWN */
enum sky_type sky_normalize_type(enum sky_type type);

RETRO_END_DECLS

#endif
