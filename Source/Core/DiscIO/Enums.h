/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_ENUMS_H
#define DISCIO_ENUMS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef enum disc_platform
{
   DISC_PLATFORM_GAMECUBE_DISC = 0,
   DISC_PLATFORM_TRIFORCE,
   DISC_PLATFORM_WII_DISC,
   DISC_PLATFORM_WII_WAD,
   DISC_PLATFORM_ELF_OR_DOL
} disc_platform_t;

typedef enum disc_country
{
   DISC_COUNTRY_EUROPE = 0,
   DISC_COUNTRY_JAPAN,
   DISC_COUNTRY_USA,
   DISC_COUNTRY_AUSTRALIA,
   DISC_COUNTRY_FRANCE,
   DISC_COUNTRY_GERMANY,
   DISC_COUNTRY_ITALY,
   DISC_COUNTRY_KOREA,
   DISC_COUNTRY_NETHERLANDS,
   DISC_COUNTRY_RUSSIA,
   DISC_COUNTRY_SPAIN,
   DISC_COUNTRY_TAIWAN,
   DISC_COUNTRY_WORLD,
   DISC_COUNTRY_UNKNOWN
} disc_country_t;

/* This numbering matches Nintendo's GameCube/Wii region numbering. */
typedef enum disc_region
{
   DISC_REGION_NTSC_J = 0,  /* Japan and Taiwan (and South Korea for GameCube only) */
   DISC_REGION_NTSC_U = 1,  /* Mainly North America */
   DISC_REGION_PAL = 2,     /* Mainly Europe and Oceania */
   DISC_REGION_UNKNOWN = 3, /* Nintendo uses this to mean region free, but we also use it for
                             * unknown regions */
   DISC_REGION_NTSC_K = 4,  /* South Korea (Wii only) */
   DISC_REGION_DEV = 5      /* Triforce has no regions */
} disc_region_t;

/* Languages 0 - 9 match Nintendo's Wii language numbering.
 * Languages 1 - 6 match Nintendo's PAL GameCube languages 0 - 5.
 * NTSC GameCubes only support one language and thus don't number languages. */
typedef enum disc_language
{
   DISC_LANGUAGE_JAPANESE = 0,
   DISC_LANGUAGE_ENGLISH = 1,
   DISC_LANGUAGE_GERMAN = 2,
   DISC_LANGUAGE_FRENCH = 3,
   DISC_LANGUAGE_SPANISH = 4,
   DISC_LANGUAGE_ITALIAN = 5,
   DISC_LANGUAGE_DUTCH = 6,
   DISC_LANGUAGE_SIMPLIFIED_CHINESE = 7,  /* Not selectable on any unmodded retail Wii */
   DISC_LANGUAGE_TRADITIONAL_CHINESE = 8, /* Not selectable on any unmodded retail Wii */
   DISC_LANGUAGE_KOREAN = 9,
   DISC_LANGUAGE_UNKNOWN
} disc_language_t;

const char *disc_region_name(disc_region_t region);

bool disc_platform_is_disc(disc_platform_t platform);
bool disc_region_is_ntsc(disc_region_t region);
/* The region a GameCube would have: NTSC-K is only a Wii's, and is NTSC-J there, as Korean
 * GameCubes are */
disc_region_t disc_region_to_gamecube(disc_region_t region);

/* The language's number on a PAL GameCube, 0 for one it does not have, and back */
int disc_language_to_gamecube(disc_language_t language);
disc_language_t disc_language_from_gamecube(int language);

disc_country_t disc_region_typical_country(disc_region_t region);
/* The region of a Wii's SYSCONF country */
disc_region_t disc_region_of_sysconf_country(uint8_t country_code);
/* The region and the country of the country code in a game ID. expected is the region the disc
 * itself says, UNKNOWN when it says none; revision may be NULL.
 * Avoid the region if you can: country codes aren't always reliable region indicators. */
disc_region_t disc_region_of_country_code(uint8_t country_code, disc_platform_t platform,
      disc_region_t expected, const uint16_t *revision);
disc_country_t disc_country_of_code(uint8_t country_code, disc_platform_t platform,
      disc_region_t region, const uint16_t *revision);
/* The region of the Wii Menu with that title version */
disc_region_t disc_region_of_sys_menu(uint16_t title_version);

RETRO_END_DECLS

#endif
