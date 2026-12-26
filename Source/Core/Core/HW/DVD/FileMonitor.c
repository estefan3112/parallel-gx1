/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DVD/FileMonitor.h"

#include <string.h>

#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/Logging/LogC.h"
#include "Common/Logging/LogManager.h"

static bool is_sound_file(const char *path)
{
   static const char *const extensions[] = {
         "adp",   /* 1080 Avalanche, Crash Bandicoot, etc. */
         "adx",   /* Sonic Adventure 2 Battle, etc. */
         "afc",   /* Zelda WW */
         "ast",   /* Zelda TP, Mario Kart */
         "brstm", /* Wii Sports, Wario Land, etc. */
         "dsp",   /* Metroid Prime */
         "hps",   /* SSB Melee */
         "ogg",   /* Tony Hawk's Underground 2 */
         "sad",   /* Disaster */
         "snd",   /* Tales of Symphonia */
         "song",  /* Tales of Symphonia */
         "ssm",   /* Custom Robo, Kirby Air Ride, etc. */
         "str"    /* Harry Potter & the Sorcerer's Stone */
   };
   const char *const slash = strrchr(path, '/');
   const char *const dot   = strrchr(slash ? slash : path, '.');
   size_t i;
   if (!dot)
      return false;
   for (i = 0; i < ARRAY_SIZE(extensions); i++)
   {
      if (string_is_equal_case_insensitive(dot + 1, extensions[i]))
         return true;
   }
   return false;
}

bool file_monitor_is_on(void)
{
   return common_log_is_enabled(COMMON_LOG_FILEMON, COMMON_LOG_LWARNING);
}

void file_monitor_log(file_monitor_t *monitor, const disc_volume_t *disc, u64 partition,
      u64 offset)
{
   char path[512];
   u64 file_offset;
   u32 size;

   /* nothing where there is no file system, or no file at that offset */
   if (!disc_volume_file_at(disc, partition, offset, &file_offset, &size, path, sizeof(path)))
      return;
   /* nor for the same file again */
   if (monitor->partition == partition && monitor->file_offset == file_offset)
      return;

   common_log(is_sound_file(path) ? COMMON_LOG_LINFO : COMMON_LOG_LWARNING, COMMON_LOG_FILEMON,
         __FILE__, __LINE__, "%7u kB %s", (unsigned)(size / 1000), path);
   monitor->partition   = partition;
   monitor->file_offset = file_offset;
}
