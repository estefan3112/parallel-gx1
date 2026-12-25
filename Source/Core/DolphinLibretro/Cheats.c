/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Cheats.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/LogManager.h"
#include "Core/ActionReplay.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCode.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"

/* The text of a line of an Action Replay code */
#define AR_LINE_TEXT_SIZE 20

static ar_code_list_t s_ar_codes;
static gecko_code_list_t s_gecko_codes;
/* The game they are for, and whether the frontend turned any on or off: before the game began,
 * too */
static char s_game_id[CORE_GAME_ID_SIZE];
static bool s_is_chosen;

void libretro_cheats_load(void)
{
   struct ini_data defaults, user;
   ini_data_init(&defaults);
   ini_data_init(&user);
   core_config_game_id(s_game_id, sizeof(s_game_id));
   s_is_chosen = false;
   core_config_load_default_ini(&defaults);
   core_config_load_user_ini(&user);
   ar_load_codes(&s_ar_codes, &defaults, &user);
   gecko_load_codes(&s_gecko_codes, &defaults, &user);
   ini_data_free(&user);
   ini_data_free(&defaults);
}

void libretro_cheats_free(void)
{
   ar_free_codes(&s_ar_codes);
   gecko_free_codes(&s_gecko_codes);
   s_is_chosen = false;
}

/* ---- The cheat file: a code's lines are joined by '+' */

static void format_ar_line(char *out, const ar_line_t *line)
{
   snprintf(out, AR_LINE_TEXT_SIZE, "%08X %08X", (unsigned)line->command, (unsigned)line->value);
}

static void write_code_start(RFILE *file, unsigned index, const char *name)
{
   filestream_printf(file, "cheat%u_desc = \"%s\"\ncheat%u_code = \"", index, name, index);
}

static void write_code_end(RFILE *file, unsigned index, bool enabled)
{
   filestream_printf(file, "\"\ncheat%u_enable = %s\n\n", index, enabled ? "true" : "false");
}

static bool write_codes(RFILE *file)
{
   unsigned index = 0;
   uint32_t i, l;

   filestream_printf(file, "cheats = %u\n\n", (unsigned)(s_ar_codes.count + s_gecko_codes.count));
   for (i = 0; i < s_ar_codes.count; i++, index++)
   {
      const ar_code_t *const code = &s_ar_codes.codes[i];
      write_code_start(file, index, code->name);
      for (l = 0; l < code->num_lines; l++)
      {
         char text[AR_LINE_TEXT_SIZE];
         format_ar_line(text, &code->lines[l]);
         filestream_printf(file, "%s%s", l ? "+" : "", text);
      }
      write_code_end(file, index, code->enabled);
   }
   for (i = 0; i < s_gecko_codes.count; i++, index++)
   {
      const gecko_code_t *const code = &s_gecko_codes.codes[i];
      write_code_start(file, index, code->name);
      for (l = 0; l < code->num_lines; l++)
         filestream_printf(file, "%s%s", l ? "+" : "", code->lines[l].text);
      write_code_end(file, index, code->enabled);
   }
   return !filestream_error(file);
}

void libretro_cheats_write_file(const char *game, size_t length)
{
   const char *system_directory = NULL;
   char path[PATH_MAX_LENGTH];
   size_t base;
   size_t i;
   int size;
   RFILE *file;
   bool written = false;

   if (       (!s_ar_codes.count && !s_gecko_codes.count)
         || !libretro_environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_directory)
         || !system_directory)
      return;

   /* the system directory's parent, when it has one */
   base = strlen(system_directory);
   for (i = base; i; i--)
   {
      if (system_directory[i - 1] == '/' || system_directory[i - 1] == '\\')
      {
         base = i - 1;
         break;
      }
   }
   size = snprintf(path, sizeof(path), "%.*s/cheats/dolphin-emu/%.*s.cht", (int)base,
         system_directory, (int)length, game);
   if (       size < 0 || (size_t)size >= sizeof(path) || common_file_exists(path)
         || !common_file_create_full_path(path))
      return;

   file = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (file)
   {
      written = write_codes(file);
      written = filestream_close(file) == 0 && written;
   }
   if (written)
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "Cheats: cht file created successfully at: %s", path);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "Cheats: unable to create a new cht file at: %s", path);
}

/* ---- What the frontend turns on and off */

/* Whether text goes on with a line, the first or one behind a '+', and past it */
static bool skip_line(const char **text, const char *line, bool is_first)
{
   const size_t length = strlen(line);
   if (!is_first && *(*text)++ != '+')
      return false;
   if (strncmp(*text, line, length))
      return false;
   *text += length;
   return true;
}

static bool is_ar_code(const ar_code_t *code, const char *text)
{
   uint32_t i;
   for (i = 0; i < code->num_lines; i++)
   {
      char line[AR_LINE_TEXT_SIZE];
      format_ar_line(line, &code->lines[i]);
      if (!skip_line(&text, line, i == 0))
         return false;
   }
   return *text == '\0';
}

static bool is_gecko_code(const gecko_code_t *code, const char *text)
{
   uint32_t i;
   for (i = 0; i < code->num_lines; i++)
   {
      if (!skip_line(&text, code->lines[i].text, i == 0))
         return false;
   }
   return *text == '\0';
}

/* CPU thread */
static void apply_codes(void *context)
{
   (void)context;
   ar_set_active_codes(&s_ar_codes);
   gecko_set_active_codes(&s_gecko_codes);
}

bool libretro_cheats_apply(void)
{
   char game_id[CORE_GAME_ID_SIZE];
   core_config_game_id(game_id, sizeof(game_id));
   if (!s_is_chosen || strcmp(game_id, s_game_id))
      return false;
   apply_codes(NULL);
   return true;
}

void libretro_cheats_reset(void)
{
   uint32_t i;
   s_is_chosen = false;
   for (i = 0; i < s_ar_codes.count; i++)
      s_ar_codes.codes[i].enabled = false;
   for (i = 0; i < s_gecko_codes.count; i++)
      s_gecko_codes.codes[i].enabled = false;
   core_run_on_cpu_thread(core_system_instance(), apply_codes, NULL);
}

void libretro_cheats_set(const char *text, bool enabled)
{
   bool *is_enabled = NULL;
   uint32_t i;

   for (i = 0; !is_enabled && i < s_ar_codes.count; i++)
   {
      if (is_ar_code(&s_ar_codes.codes[i], text))
         is_enabled = &s_ar_codes.codes[i].enabled;
   }
   for (i = 0; !is_enabled && i < s_gecko_codes.count; i++)
   {
      if (is_gecko_code(&s_gecko_codes.codes[i], text))
         is_enabled = &s_gecko_codes.codes[i].enabled;
   }
   if (!is_enabled)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
            "Cheats: not a code of the game's INI files: %s", text);
      return;
   }
   *is_enabled = enabled;
   s_is_chosen = true;
   core_run_on_cpu_thread(core_system_instance(), apply_codes, NULL);
}
