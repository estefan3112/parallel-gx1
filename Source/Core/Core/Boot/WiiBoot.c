/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/WiiBoot.h"

#include <stdio.h>
#include <string.h>

#include "Common/Logging/LogC.h"

#define WII_STATE_TYPE_NAND_BOOT 0x04

/* The board models told to a title */
#define WII_BOARD_RETAIL_3 0x00000023u
#define WII_BOARD_NDEV_2_1 0x10000021u

void wii_state_flags_set(wii_state_flags_t *state, bool disc)
{
   uint32_t words[sizeof(*state) / sizeof(uint32_t)];
   size_t i;

   if (disc)
   {
      state->flags      = 0xc1;
      state->type       = 0xff;
      state->disc_state = 0x01;
   }
   else
      state->type = WII_STATE_TYPE_NAND_BOOT;

   /* the sum of the words after it */
   memcpy(words, state, sizeof(words));
   state->checksum = 0;
   for (i = 1; i < sizeof(words) / sizeof(words[0]); i++)
      state->checksum += words[i];
}

static disc_region_t wii_setting_code_region(char c)
{
   switch (c)
   {
      case 'J': /* Japan */
      case 'T': /* Taiwan */
         return DISC_REGION_NTSC_J;
      case 'B': /* Brazil */
      case 'M': /* Middle East */
      case 'R': /* Argentina */
      case 'S': /* ??? */
      case 'U': /* USA */
      case 'W': /* ??? */
         return DISC_REGION_NTSC_U;
      case 'A': /* Australia */
      case 'E': /* Europe */
         return DISC_REGION_PAL;
      case 'K': /* Korea */
         return DISC_REGION_NTSC_K;
      default:
         break;
   }
   return DISC_REGION_UNKNOWN;
}

void wii_setting_make(settings_writer_t *writer, const uint8_t *old, disc_region_t region,
      bool any_region)
{
   char area[SETTINGS_VALUE_SIZE]  = "";
   char video[SETTINGS_VALUE_SIZE] = "";
   char game[SETTINGS_VALUE_SIZE]  = "";
   char code[SETTINGS_VALUE_SIZE]  = "";
   char serial[SETTINGS_VALUE_SIZE];
   char model[SETTINGS_VALUE_SIZE];

   switch (region)
   {
      case DISC_REGION_NTSC_J:
         strcpy(area, "JPN");
         strcpy(video, "NTSC");
         strcpy(game, "JP");
         strcpy(code, "LJH");
         break;
      case DISC_REGION_NTSC_U:
         strcpy(area, "USA");
         strcpy(video, "NTSC");
         strcpy(game, "US");
         strcpy(code, "LU");
         break;
      case DISC_REGION_PAL:
         strcpy(area, "EUR");
         strcpy(video, "PAL");
         strcpy(game, "EU");
         strcpy(code, "LEH");
         break;
      case DISC_REGION_NTSC_K:
         strcpy(area, "KOR");
         strcpy(video, "NTSC");
         strcpy(game, "KR");
         strcpy(code, "LKH");
         break;
      default:
         break;
   }
   serial[0] = '\0';
   snprintf(model, sizeof(model), "RVL-001(%.3s)", area);

   if (old)
   {
      settings_reader_t reader;
      char old_code[SETTINGS_VALUE_SIZE];

      settings_reader_init(&reader, old);
      settings_reader_get(&reader, "SERNO", serial, sizeof(serial));
      settings_reader_get(&reader, "MODEL", model, sizeof(model));
      settings_reader_get(&reader, "CODE", old_code, sizeof(old_code));
      if (any_region || (strlen(old_code) >= 2 && wii_setting_code_region(old_code[1]) == region))
      {
         settings_reader_get(&reader, "AREA", area, sizeof(area));
         settings_reader_get(&reader, "VIDEO", video, sizeof(video));
         settings_reader_get(&reader, "GAME", game, sizeof(game));
         strcpy(code, old_code);
      }
      else
      {
         /* The model keeps its name and takes the region's area in its parentheses */
         char *const parenthesis = strchr(model, '(');
         if (parenthesis)
            snprintf(parenthesis, sizeof(model) - (size_t)(parenthesis - model), "(%s)", area);
      }
   }

   if (!serial[0] || !strcmp(serial, "000000000"))
   {
      settings_generate_serial_number(serial, sizeof(serial));
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "No previous serial number found, generated one instead: %s", serial);
   }
   else
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__, "Using serial number: %s",
            serial);

   settings_writer_init(writer);
   settings_writer_add(writer, "AREA", area);
   settings_writer_add(writer, "MODEL", model);
   settings_writer_add(writer, "DVD", "0");
   settings_writer_add(writer, "MPCH", "0x7FFE");
   settings_writer_add(writer, "CODE", code);
   settings_writer_add(writer, "SERNO", serial);
   settings_writer_add(writer, "VIDEO", video);
   settings_writer_add(writer, "GAME", game);
}

void wii_memory_init(memory_manager_t *memory, const settings_buffer_t setting, bool is_devkit,
      disc_region_t region)
{
   const uint32_t mem1_size = mem_mem1_size_real(memory);

   mem_copy_to_emu(memory, 0x3800, setting, SETTINGS_SIZE);

   /* Partly collected from WiiBrew, and needed for games to function. Some more of this region is
    * filled in as a game boots: 0x38 and 0x3c, the start and the size of the FST, by the apploader,
    * and 0x60, the copyright code. */
   mem_write_u32(memory, 0x0D15EA5E, 0x00000020); /* Another magic word */
   mem_write_u32(memory, 0x00000001, 0x00000024); /* Unknown */
   mem_write_u32(memory, mem1_size, 0x00000028);  /* MEM1 size 24MB */
   mem_write_u32(memory, is_devkit ? WII_BOARD_NDEV_2_1 : WII_BOARD_RETAIL_3, 0x0000002c);
   mem_write_u32(memory, 0x00000000, 0x00000030); /* Init */
   mem_write_u32(memory, 0x817FEC60, 0x00000034); /* Init */
   mem_write_u32(memory, 0x8008f7b8, 0x000000e4); /* Thread Init */
   mem_write_u32(memory, mem1_size, 0x000000f0);  /* "Simulated memory size" (debug mode?) */
   mem_write_u32(memory, 0x8179b500, 0x000000f4); /* __start */
   mem_write_u32(memory, 0x0e7be2c0, 0x000000f8); /* Bus speed */
   mem_write_u32(memory, 0x2B73A840, 0x000000fc); /* CPU speed */
   mem_write_u32(memory, 0x00000000, 0x000030c0); /* EXI */
   mem_write_u32(memory, 0x00000000, 0x000030c4); /* EXI */
   mem_write_u32(memory, 0x00000000, 0x000030dc); /* Time */
   mem_write_u32(memory, 0xffffffff, 0x000030d8); /* Unknown, set by any official NAND title */
   mem_write_u16(memory, 0x8201, 0x000030e6);     /* Dev console / debug capable */
   mem_write_u32(memory, 0x00000000, 0x000030f0); /* Apploader */

   /* During the boot process, 0x315c is first set to 0xdeadbeef by IOS in the boot_ppc syscall.
    * The value is then partly overwritten by SDK titles. Two bytes at 0x315e are used to indicate
    * the "devkit boot program version". It is only written to by the system menu, so we must do so
    * here as well.
    *
    * 0x0113 appears to mean v1.13, which is the latest version. It is fine to always use the
    * latest value as apploaders work with all versions. */
   mem_write_u16(memory, 0x0113, 0x0000315e);

   mem_write_u8(memory, 0x80, 0x0000315c);        /* OSInit */
   mem_write_u16(memory, 0x0000, 0x000030e0);     /* PADInit */
   mem_write_u32(memory, 0x80000000, 0x00003184); /* GameID Address */

   /* The VI Init of the IPL */
   mem_write_u32(memory, disc_region_is_ntsc(region) ? 0 : 1, 0x000000CC);

   /* Clear exception handler. Why? Don't we begin with only zeros? */
   mem_memset(memory, 0x3000, 0, 0x3c);
}
