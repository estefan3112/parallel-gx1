/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceIPL.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"
#include "DiscIO/Enums.h"

#define IPL_LOG(level, type) level, COMMON_LOG_##type, __FILE__, __LINE__
#define IPL_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
/* Compiled out of a release build */
#define IPL_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

/* TODO these ranges are highly suspect */
#define ROM_SIZE 0x200000u /* from 0 on */
#define SRAM_BASE 0x800000u
#define SRAM_SIZE 0x44u
#define UART_BASE 0x800400u
#define UART_SIZE 0x50u
#define WII_RTC_FLAGS 0x840020u
#define EUART_BASE 0xc00000u
#define EUART_SIZE 8u

/* In the ROM: the encrypted part, with BS1 and BS2, and the fonts with their sizes in a dump */
#define ROM_CODE 0x100u
#define ROM_CODE_SIZE 0x1afe00u
#define ROM_SHIFT_JIS 0x1aff00u
#define ROM_SHIFT_JIS_SIZE 0x4a24du
#define ROM_WINDOWS_1252 0x1fcf00u
#define ROM_WINDOWS_1252_SIZE 0x2575u
#define ROM_FONTS_END 0x1ff475u

/* The command. TODO this is definitely a guess. Also, the low 6 bits are completely ignored. */
#define COMMAND_SIZE 4u
#define COMMAND_IS_WRITE(command) ((command) >> 31)
#define COMMAND_ADDRESS(command) (((command) >> 6) & 0x1ffffffu)

typedef struct exi_ipl
{
   exi_device_t base;
   u8 *rom;
   /* STATE_TO_SAVE */
   u32 command;
   u32 command_bytes;
   /* Technically each part has its own, but we assume that the part does not change without
    * toggling cs, and that each has at most one interesting position to keep track of */
   u32 cursor;
   char line[1024];  /* what OSReport wrote of a line so far */
   bool fonts_loaded;
} exi_ipl_t;

u32 exi_ipl_rtc_flags;

/* We should provide an option to choose from the above, or figure out the checksum (the algo in
 * yagcd seems wrong) so that people can change default language. */
static const char ipl_version_pal[0x100] =
   "(C) 1999-2001 Nintendo.  All rights reserved."
   "(C) 1999 ArtX Inc.  All rights reserved."
   "PAL  Revision 1.0  ";

static const char ipl_version_ntsc[0x100] =
   "(C) 1999-2001 Nintendo.  All rights reserved."
   "(C) 1999 ArtX Inc.  All rights reserved.";

/* bootrom descrambler reversed by segher
 * Copyright 2008 Segher Boessenkool <segher@kernel.crashing.org> */
void exi_ipl_descramble(u8 *data, u32 size)
{
   u8 acc  = 0;
   u8 nacc = 0;
   u16 t   = 0x2953;
   u16 u   = 0xd9c2;
   u16 v   = 0x3ff1;
   u8 x    = 1;
   u32 it  = 0;

   while (it < size)
   {
      const int t0 = t & 1;
      const int t1 = (t >> 1) & 1;
      const int u0 = u & 1;
      const int u1 = (u >> 1) & 1;
      const int v0 = v & 1;

      x ^= t1 ^ v0;
      x ^= (u0 | u1);
      x ^= (t0 ^ u1 ^ v0) & (t0 ^ u0);

      if (t0 == u0)
      {
         v >>= 1;
         if (v0)
            v ^= 0xb3d0;
      }

      if (t0 == 0)
      {
         u >>= 1;
         if (u0)
            u ^= 0xfb10;
      }

      t >>= 1;
      if (t0)
         t ^= 0xa740;

      nacc++;
      acc = (u8)(2 * acc + x);
      if (nacc == 8)
      {
         data[it++] ^= acc;
         nacc = 0;
      }
   }
}

u32 exi_ipl_emulated_time(core_system_t *system, u32 epoch)
{
   return (u32)st_rtc_time(core_system_timers(system)) - epoch;
}

/* A file whole at offset, or what the ROM has room for of it */
static bool exi_ipl_load_file(exi_ipl_t *ipl, const char *path, u32 offset)
{
   RFILE *const file = rfile_open(path, "rb");
   u64 size;
   bool read;

   if (!file)
      return false;
   size = rfile_size(file);
   if (size > ROM_SIZE - offset)
      size = ROM_SIZE - offset;
   read = rfile_read(file, &ipl->rom[offset], (size_t)size);
   rfile_close(file);
   if (read)
      ipl->fonts_loaded = true;
   return read;
}

/* Opens the boot ROM's dump there is in the folders of the regions in base's folder, its name at
 * path */
static RFILE *exi_ipl_open_dump(char *path, size_t path_size, const char *base,
      const char *folder)
{
   static const char *const regions[] = { USA_DIR, EUR_DIR, JAP_DIR };
   size_t i;

   for (i = 0; i < sizeof(regions) / sizeof(regions[0]); i++)
   {
      snprintf(path, path_size, "%s%s" DIR_SEP "%s" DIR_SEP GC_IPL, base, folder,
            regions[i]);
      if (common_file_exists(path))
         return rfile_open(path, "rb");
   }
   return NULL;
}

/* Official IPL fonts are copyrighted. Dolphin ships with a set of free font alternatives but
 * unfortunately the bundled fonts have different padding, causing issues with misplaced text in
 * some titles. So the fonts are those of the user's dump of a boot ROM where there is one. */
static void exi_ipl_load_font(exi_ipl_t *ipl, char *path, size_t path_size, const char *name,
      u32 offset, u32 size)
{
   RFILE *file = NULL;
   bool read;

   if (config_get_bool(&SESSION_LOAD_IPL_DUMP))
   {
      file = exi_ipl_open_dump(path, path_size, common_file_user_path(D_GCUSER_IDX), "");
      if (!file)
         file = exi_ipl_open_dump(path, path_size, common_file_sys_directory(), GC_SYS_DIR);
   }

   if (!file)
   {
      snprintf(path, path_size, "%s" GC_SYS_DIR DIR_SEP "%s", common_file_sys_directory(), name);
      exi_ipl_load_file(ipl, path, offset);
      return;
   }

   common_log(IPL_LOG(COMMON_LOG_LINFO, BOOT), "Found IPL dump, loading %s font from %s",
         offset == ROM_SHIFT_JIS ? "Shift JIS" : "Windows-1252", path);

   read = rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START)
      && rfile_read(file, &ipl->rom[offset], size);
   rfile_close(file);
   if (read)
      ipl->fonts_loaded = true;
   else
      common_log(IPL_LOG(COMMON_LOG_LWARNING, BOOT), "Failed to read font from IPL dump.");
}

exi_device_t *exi_ipl_new(core_system_t *system)
{
   sram_t *const sram   = core_system_sram(system);
   exi_ipl_t *const ipl = (exi_ipl_t*)calloc(1, sizeof(*ipl));

   if (!ipl)
      abort();
   ipl->base.system       = system;
   ipl->base.device_class = EXI_CLASS_IPL;

   /* The system's zeroed pages, touched only where the dump or the fonts go */
   ipl->rom = (u8*)common_allocate_memory_pages(ROM_SIZE);
   if (!ipl->rom)
      abort();

   /* The whole ROM; the Wii doesn't have a copy of the IPL, only fonts */
   if (!core_system_is_wii() && config_get_bool(&SESSION_LOAD_IPL_DUMP)
         && exi_ipl_load_file(ipl, g_core_config.boot_rom_path, 0))
   {
      exi_ipl_descramble(&ipl->rom[ROM_CODE], ROM_CODE_SIZE);
      common_log(IPL_LOG(COMMON_LOG_LINFO, BOOT), "Loaded bootrom: %.*s", 0x100,
            (const char*)ipl->rom);
   }
   else
   {
      /* The fonts at least */
      const size_t path_size = PATH_MAX_LENGTH;
      char *const path       = (char*)malloc(path_size);
      if (!path)
         abort();

      if (disc_region_is_ntsc(g_core_config.region))
         memcpy(ipl->rom, ipl_version_ntsc, sizeof(ipl_version_ntsc));
      else
         memcpy(ipl->rom, ipl_version_pal, sizeof(ipl_version_pal));

      exi_ipl_load_font(ipl, path, path_size, FONT_SHIFT_JIS, ROM_SHIFT_JIS, ROM_SHIFT_JIS_SIZE);
      exi_ipl_load_font(ipl, path, path_size, FONT_WINDOWS_1252, ROM_WINDOWS_1252,
            ROM_WINDOWS_1252_SIZE);
      free(path);
   }

   sram_set_rtc(sram, 0);

   /* The language is the setting's, since a program can change the SRAM's as it pleases */
   sram->settings.language = (u8)config_get_int(&MAIN_GC_LANGUAGE);
   sram->settings.rtc_bias = 0;
   sram_fix_checksums(sram);
   return &ipl->base;
}

void exi_ipl_free(exi_device_t *device)
{
   exi_ipl_t *const ipl = (exi_ipl_t*)device;
   common_free_memory_pages(ipl->rom, ROM_SIZE);
   free(ipl);
}

void exi_ipl_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_ipl_t *const ipl = (exi_ipl_t*)device;
   sram_t *const sram   = core_system_sram(device->system);

   POINTER_WRAP_DO(p, *sram);
   POINTER_WRAP_DO(p, exi_ipl_rtc_flags);
   POINTER_WRAP_DO(p, ipl->command);
   POINTER_WRAP_DO(p, ipl->command_bytes);
   POINTER_WRAP_DO(p, ipl->cursor);
   pointer_wrap_do_cstring(p, ipl->line, sizeof(ipl->line));
   pointer_wrap_do_bool(p, &ipl->fonts_loaded);
}

void exi_ipl_set_cs(exi_device_t *device, u32 cs)
{
   exi_ipl_t *const ipl = (exi_ipl_t*)device;
   if (cs)
   {
      ipl->command_bytes = 0;
      ipl->cursor        = 0;
   }
}

static void exi_ipl_report(exi_ipl_t *ipl, u8 byte)
{
   /* a line too long for the buffer is logged in parts */
   const size_t length = strlen(ipl->line);
   if (byte != '\0')
   {
      ipl->line[length]     = (char)byte;
      ipl->line[length + 1] = '\0';
   }

   if (byte == '\r' || length + 2 == sizeof(ipl->line))
   {
      const common_log_text_t text = common_sjis_to_utf8_text(ipl->line, strlen(ipl->line));
      common_log(IPL_LOG(COMMON_LOG_LNOTICE, OSREPORT), "%s", text.str);
      ipl->line[0] = '\0';
   }
}

static u8 exi_ipl_rom_byte(exi_ipl_t *ipl, u32 address)
{
   /* TODO: Is this address wrapping correct? Needs a hardware test */
   const u32 at = (address + ipl->cursor++) % ROM_SIZE;

   if (at >= ROM_SHIFT_JIS && at < ROM_FONTS_END && !ipl->fonts_loaded)
   {
      common_msg_alert(IPL_ALERT,
            "Error: Trying to access %s fonts but they are not loaded. "
            "Games may not show fonts correctly, or crash.",
            at >= ROM_WINDOWS_1252 ? "Windows-1252" : "Shift JIS");
      ipl->fonts_loaded = true; /* Don't be a nag */
   }

   /* Technically we should descramble here iff descrambling logic is enabled. At the moment, we
    * pre-decrypt the whole thing and ignore the "enabled" bit - see exi_ipl_new */
   return ipl->rom[at];
}

bool exi_ipl_read_rom(exi_device_t *device, u8 *dest, u32 size)
{
   exi_ipl_t *const ipl = (exi_ipl_t*)device;
   u32 at;

   if (!ipl->fonts_loaded || ipl->command_bytes < COMMAND_SIZE
         || COMMAND_IS_WRITE(ipl->command) || COMMAND_ADDRESS(ipl->command) >= ROM_SIZE)
      return false;

   at = COMMAND_ADDRESS(ipl->command) + ipl->cursor;
   ipl->cursor += size;
   while (size)
   {
      u32 run;
      at %= ROM_SIZE;
      run = ROM_SIZE - at;
      if (run > size)
         run = size;
      memcpy(dest, &ipl->rom[at], run);
      dest += run;
      at   += run;
      size -= run;
   }
   return true;
}

void exi_ipl_transfer_byte(exi_device_t *device, u8 *byte)
{
   exi_ipl_t *const ipl = (exi_ipl_t*)device;
   u32 address;
   bool is_write;

   /* The first 4 bytes must be the command */
   if (ipl->command_bytes < COMMAND_SIZE)
   {
      ipl->command = (ipl->command << 8) | *byte;
      *byte        = 0xff;
      if (++ipl->command_bytes == COMMAND_SIZE)
      {
         /* The RTC is updated when a command is latched, which is not very accurate :( */
         sram_set_rtc(core_system_sram(device->system),
               exi_ipl_emulated_time(device->system, EXI_IPL_GC_EPOCH));
         if (IPL_HAS_DEBUG)
            common_log(IPL_LOG(COMMON_LOG_LDEBUG, EXPANSIONINTERFACE), "IPL-DEV cmd %s %08x %02x",
                  COMMAND_IS_WRITE(ipl->command) ? "write" : "read",
                  COMMAND_ADDRESS(ipl->command), ipl->command & 0x3f);
      }
      return;
   }

   address  = COMMAND_ADDRESS(ipl->command);
   is_write = COMMAND_IS_WRITE(ipl->command) != 0;

   if (IPL_HAS_DEBUG)
      common_log(IPL_LOG(COMMON_LOG_LDEBUG, EXPANSIONINTERFACE), "IPL-DEV data %s %08x %02x",
            is_write ? "write" : "read", address, (unsigned)*byte);

   if (address < ROM_SIZE)
   {
      if (!is_write)
         *byte = exi_ipl_rom_byte(ipl, address);
   }
   else if (address >= SRAM_BASE && address < SRAM_BASE + SRAM_SIZE)
   {
      /* TODO: Is this address wrapping correct? Needs a hardware test */
      u8 *const at = sram_bytes(core_system_sram(device->system))
         + (address - SRAM_BASE + ipl->cursor++) % SRAM_SIZE;
      if (is_write)
         *at = *byte;
      else
         *byte = *at;
   }
   else if (address >= UART_BASE && address < UART_BASE + UART_SIZE)
   {
      switch (address - UART_BASE)
      {
         case 0: /* Seems to be a 16 byte fifo */
            if (is_write)
               exi_ipl_report(ipl, *byte);
            else
               *byte = 0; /* "Queue Length"... return 0 cause we're instant */
            break;
         case 0x4c:
            if (IPL_HAS_DEBUG)
               common_log(IPL_LOG(COMMON_LOG_LDEBUG, OSREPORT), "UART Barnacle %x",
                     (unsigned)*byte);
            break;
         case 0xc: /* Seen being written to after reading 4 bytes from barnacle */
         default:
            break;
      }
   }
   else if (address == WII_RTC_FLAGS)
   {
      if (is_write)
         exi_ipl_rtc_flags = *byte;
      else
         *byte = (u8)exi_ipl_rtc_flags;
   }
   else if (address >= EUART_BASE && address < EUART_BASE + EUART_SIZE)
   {
      /* At 0, 0xf2 then 0xf3 are written on EUART init: that just needs a non-zero value read, so
       * the byte can be left as it is */
      if (address == EUART_BASE + 4)
      {
         if (is_write)
            exi_ipl_report(ipl, *byte);
         else
            *byte = 0;
      }
   }
   else
      common_log(IPL_LOG(COMMON_LOG_LNOTICE, EXPANSIONINTERFACE),
            "IPL-DEV Accessing unknown device");
}
