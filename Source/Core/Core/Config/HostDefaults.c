/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Config/HostDefaults.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/CPUDetect.h"
#include "Common/StringUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/Host.h"
#include "DiscIO/Enums.h"

/* Whether one of the parts of a locale, which '-' separates, is the length characters at part */
static bool locale_has(const char *locale, const char *part)
{
   const char *piece;
   size_t piece_length;
   size_t pos = 0;
   while (common_string_split_next(locale, strlen(locale), '-', &pos, &piece, &piece_length))
   {
      if (piece_length == strlen(part) && !memcmp(piece, part, piece_length))
         return true;
   }
   return false;
}

static bool locale_language(const char *locale, disc_language_t *language)
{
   /* In the order of the Wii's numbers */
   static const char languages[][3] = {
      "ja", "en", "de", "fr", "es", "it", "nl", "zh", "zh", "ko"
   };
   const char *piece;
   size_t piece_length;
   size_t pos = 0;
   size_t i;

   if (!common_string_split_next(locale, strlen(locale), '-', &pos, &piece, &piece_length)
         || piece_length != 2)
      return false;

   for (i = 0; i < sizeof(languages) / sizeof(languages[0]); i++)
   {
      if (memcmp(languages[i], piece, 2))
         continue;
      *language = (disc_language_t)i;
      /* Chinese has two writing systems: mainland China and Singapore use simplified characters */
      if (*language == DISC_LANGUAGE_SIMPLIFIED_CHINESE && !locale_has(locale, "Hans")
            && (locale_has(locale, "Hant")
               || (!locale_has(locale, "CN") && !locale_has(locale, "SG"))))
         *language = DISC_LANGUAGE_TRADITIONAL_CHINESE;
      return true;
   }
   return false;
}

static disc_language_t host_language(void)
{
   size_t count;
   size_t i;
   const char *const *const locales = host_get_preferred_locales(&count);
   for (i = 0; i < count; i++)
   {
      disc_language_t language;
      if (locale_language(locales[i], &language))
         return language;
   }
   return DISC_LANGUAGE_ENGLISH;
}

/* The two letters of the host's country; false when it gives none */
static bool host_country_code(char code[2])
{
   size_t count;
   size_t i;
   const char *const *locales;

#ifdef _WIN32
   /* The regional information is more likely to match where the user is than the locales */
   wchar_t name[3];
   if (GetUserDefaultGeoName(NULL, 0) == 3 && GetUserDefaultGeoName(name, 3) > 0)
   {
      code[0] = name[0] < 0x80 ? (char)name[0] : '-';
      code[1] = name[1] < 0x80 ? (char)name[1] : '-';
      return true;
   }
#endif

   /* Might be unrelated to the user's country, as for one that does not speak English with en-US,
    * but could also be a perfect match */
   locales = host_get_preferred_locales(&count);
   for (i = 0; i < count; i++)
   {
      const char *piece;
      size_t piece_length;
      size_t pos = 0;
      while (common_string_split_next(locales[i], strlen(locales[i]), '-', &pos, &piece,
               &piece_length))
      {
         if (piece_length == 2 && common_char_is_upper(piece[0]) && common_char_is_upper(piece[1]))
         {
            memcpy(code, piece, 2);
            return true;
         }
      }
   }
   return false;
}

static uint8_t host_country(void)
{
   /* Two letters each, in the order of the Wii's numbers; "--" is none of them */
   static const char countries[] =
      "--JP------------AIAGARAWBSBBBZBO"
      "BRVGCAKYCLCOCRDMDOECSVGFGDGPGTGY"
      "HTHNJMMQMXMSANNIPAPYPEKNLCVCSRTT"
      "TCUSUYVIVE----------------------"
      "ALAUATBEBABWBGHRCYCZDKEEFIFRDEGR"
      "HUISIEITLVLSLILTLUMKMTMEMZNANLNZ"
      "NOPLPTRORURSSKSIZAESSZSECHTRGBZM"
      "ZWAZMRMLNETDSDERDJSO------------"
      "TW--------------KR--------------"
      "HKMO------------IDSGTHPHMY------"
      "CN--------------AEINEGOMQAKWSASY"
      "BHJO";
   const uint8_t fallback = 0x6c; /* Switzerland, as per Dolphin tradition */
   char code[2];
   size_t i;

   if (!host_country_code(code))
      return fallback;
   /* The Netherlands Antilles were split into three after the Wii was released */
   if (!memcmp(code, "BQ", 2) || !memcmp(code, "CW", 2) || !memcmp(code, "SX", 2))
      memcpy(code, "AN", 2);
   for (i = 1; i < sizeof(countries) / 2; i++)
   {
      if (code[0] != '-' && !memcmp(countries + i * 2, code, 2))
         return (uint8_t)i;
   }
   return fallback;
}

void config_set_host_defaults(void)
{
   const uint8_t country = host_country();

   SESSION_USE_FMA.value      = cpu_info.bFMA;
   SYSCONF_LANGUAGE.value     = host_language();
   SYSCONF_COUNTRY.value      = country;
   MAIN_FALLBACK_REGION.value = disc_region_of_sysconf_country(country);
}
