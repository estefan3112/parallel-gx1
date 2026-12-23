/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Enums.h"

#include <stddef.h>

#include "Common/Logging/LogC.h"

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

const char *disc_region_name(disc_region_t region)
{
   static const char *const names[] = {"NTSC-J", "NTSC-U", "PAL", "Unknown", "NTSC-K"};
   return (size_t)region < COUNT_OF(names) ? names[region] : "Unknown";
}

bool disc_platform_is_disc(disc_platform_t platform)
{
   return platform == DISC_PLATFORM_GAMECUBE_DISC || platform == DISC_PLATFORM_TRIFORCE
         || platform == DISC_PLATFORM_WII_DISC;
}

bool disc_region_is_ntsc(disc_region_t region)
{
   return region == DISC_REGION_NTSC_J || region == DISC_REGION_NTSC_U
         || region == DISC_REGION_NTSC_K;
}

disc_region_t disc_region_to_gamecube(disc_region_t region)
{
   return region == DISC_REGION_NTSC_K ? DISC_REGION_NTSC_J : region;
}

int disc_language_to_gamecube(disc_language_t language)
{
   if (language < DISC_LANGUAGE_ENGLISH || language > DISC_LANGUAGE_DUTCH)
      return 0;
   return (int)language - 1;
}

disc_language_t disc_language_from_gamecube(int language)
{
   if (language < 0 || language > 5)
      return DISC_LANGUAGE_UNKNOWN;
   return (disc_language_t)(language + 1);
}

disc_country_t disc_region_typical_country(disc_region_t region)
{
   switch (region)
   {
   case DISC_REGION_NTSC_J:
      return DISC_COUNTRY_JAPAN;
   case DISC_REGION_NTSC_U:
      return DISC_COUNTRY_USA;
   case DISC_REGION_PAL:
      return DISC_COUNTRY_EUROPE;
   case DISC_REGION_NTSC_K:
      return DISC_COUNTRY_KOREA;
   default:
      return DISC_COUNTRY_UNKNOWN;
   }
}

disc_region_t disc_region_of_sysconf_country(uint8_t country_code)
{
   if (country_code == 0)
      return DISC_REGION_UNKNOWN;

   if (country_code < 0x08) /* Japan */
      return DISC_REGION_NTSC_J;

   if (country_code < 0x40) /* Americas */
      return DISC_REGION_NTSC_U;

   if (country_code < 0x80) /* Europe, Oceania, parts of Africa */
      return DISC_REGION_PAL;

   if (country_code < 0xa8) /* Southeast Asia */
      return country_code == 0x88 ? DISC_REGION_NTSC_K : DISC_REGION_NTSC_J;

   if (country_code < 0xc0) /* Middle East */
      return DISC_REGION_NTSC_U;

   return DISC_REGION_UNKNOWN;
}

disc_region_t disc_region_of_country_code(uint8_t country_code, disc_platform_t platform,
      disc_region_t expected, const uint16_t *revision)
{
   switch (country_code)
   {
   case '\2':
      return expected; /* Wii Menu (same title ID for all regions) */

   case 'J':
      return DISC_REGION_NTSC_J;

   case 'W':
      if (expected == DISC_REGION_PAL)
         return DISC_REGION_PAL; /* Only the Nordic version of Ratatouille (Wii) */
      else
         return DISC_REGION_NTSC_J; /* Korean GC games in English or Taiwanese Wii games */

   case 'E':
      if (platform != DISC_PLATFORM_GAMECUBE_DISC)
         return DISC_REGION_NTSC_U; /* The most common country code for NTSC-U */

      if (revision)
      {
         if (*revision >= 0x30)
            return DISC_REGION_NTSC_J; /* Korean GC games in English */
         else
            return DISC_REGION_NTSC_U; /* The most common country code for NTSC-U */
      }
      else
      {
         if (expected == DISC_REGION_NTSC_J)
            return DISC_REGION_NTSC_J; /* Korean GC games in English */
         else
            return DISC_REGION_NTSC_U; /* The most common country code for NTSC-U */
      }

   case 'B':
   case 'N':
      return DISC_REGION_NTSC_U;

   case 'X':
   case 'Y':
   case 'Z':
      /* Additional language versions, store-exclusive versions, other special versions */
      return expected == DISC_REGION_NTSC_U ? DISC_REGION_NTSC_U : DISC_REGION_PAL;

   case 'D':
   case 'F':
   case 'H':
   case 'I':
   case 'L':
   case 'M':
   case 'P':
   case 'R':
   case 'S':
   case 'U':
   case 'V':
      return DISC_REGION_PAL;

   case 'K':
   case 'Q':
   case 'T':
      /* All of these country codes are Korean, but the NTSC-K region doesn't exist on GC */
      return platform == DISC_PLATFORM_GAMECUBE_DISC ? DISC_REGION_NTSC_J : DISC_REGION_NTSC_K;

   default:
      return DISC_REGION_UNKNOWN;
   }
}

disc_country_t disc_country_of_code(uint8_t country_code, disc_platform_t platform,
      disc_region_t region, const uint16_t *revision)
{
   switch (country_code)
   {
   /* Worldwide */
   case 'A':
      return DISC_COUNTRY_WORLD;

   /* Mixed regions */
   case 'X':
   case 'Y':
   case 'Z':
      /* Additional language versions, store-exclusive versions, other special versions */
      return region == DISC_REGION_NTSC_U ? DISC_COUNTRY_USA : DISC_COUNTRY_EUROPE;

   case 'W':
      if (platform == DISC_PLATFORM_GAMECUBE_DISC)
         return DISC_COUNTRY_KOREA; /* GC games in English released in Korea */
      else if (region == DISC_REGION_PAL)
         return DISC_COUNTRY_EUROPE; /* Only the Nordic version of Ratatouille (Wii) */
      else
         return DISC_COUNTRY_TAIWAN; /* Wii games in traditional Chinese released in Taiwan */

   /* PAL */
   case 'D':
      return DISC_COUNTRY_GERMANY;

   case 'L': /* NTSC-J games released on PAL VC */
   case 'M': /* NTSC-U games released on PAL VC */
   case 'V': /* Used by some Nordic Wii releases */
   case 'P': /* The most common country code for PAL */
      return DISC_COUNTRY_EUROPE;

   case 'U':
      return DISC_COUNTRY_AUSTRALIA;

   case 'F':
      return DISC_COUNTRY_FRANCE;

   case 'I':
      return DISC_COUNTRY_ITALY;

   case 'H':
      return DISC_COUNTRY_NETHERLANDS;

   case 'R':
      return DISC_COUNTRY_RUSSIA;

   case 'S':
      return DISC_COUNTRY_SPAIN;

   /* NTSC */
   case 'E':
      if (platform != DISC_PLATFORM_GAMECUBE_DISC)
         return DISC_COUNTRY_USA; /* The most common country code for NTSC-U */

      if (revision)
      {
         if (*revision >= 0x30)
            return DISC_COUNTRY_KOREA; /* GC games in English released in Korea */
         else
            return DISC_COUNTRY_USA; /* The most common country code for NTSC-U */
      }
      else
      {
         if (region == DISC_REGION_NTSC_J)
            return DISC_COUNTRY_KOREA; /* GC games in English released in Korea */
         else
            return DISC_COUNTRY_USA; /* The most common country code for NTSC-U */
      }

   case 'B': /* PAL games released on NTSC-U VC */
   case 'N': /* NTSC-J games released on NTSC-U VC */
      return DISC_COUNTRY_USA;

   case 'J':
      return DISC_COUNTRY_JAPAN;

   case 'K': /* Games in Korean released in Korea */
   case 'Q': /* NTSC-J games released on NTSC-K VC */
   case 'T': /* NTSC-U games released on NTSC-K VC */
      return DISC_COUNTRY_KOREA;

   default:
      if (country_code > 'A') /* Silently ignore IOS wads */
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DISCIO, __FILE__, __LINE__,
               "Unknown Country Code! %c", (char)country_code);
      return DISC_COUNTRY_UNKNOWN;
   }
}

disc_region_t disc_region_of_sys_menu(uint16_t title_version)
{
   switch (title_version & 0xf)
   {
   case 0:
      return DISC_REGION_NTSC_J;
   case 1:
      return DISC_REGION_NTSC_U;
   case 2:
      return DISC_REGION_PAL;
   case 6:
      return DISC_REGION_NTSC_K;
   default:
      return DISC_REGION_UNKNOWN;
   }
}
