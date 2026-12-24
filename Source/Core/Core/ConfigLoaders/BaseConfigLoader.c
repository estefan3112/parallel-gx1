/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/ConfigLoaders/BaseConfigLoader.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/LogC.h"
#include "Common/ValueText.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/IsSettingSaveable.h"
#include "Core/IOS/USB/Bluetooth/BTInfo.h"
#include "Core/WiiNand.h"

/* The setting has the first 4 bytes of the country's address alone: the entry is that long */
#define SYSCONF_ADDRESS_SIZE (0x1007 + 1)

/* Once the guest has the SYSCONF, the host neither loads nor saves it, so their accesses never
 * overlap; the hand-over itself is this flag. */
static retro_atomic_int_t s_sysconf_is_guests;

static const config_key_t *sysconf_setting_key(const sysconf_setting_t *setting)
{
   return setting->as_bool ? &setting->as_bool->at : &setting->as_uint->at;
}

static uint32_t sysconf_setting_in_layer(const config_layer_t *layer,
      const sysconf_setting_t *setting)
{
   return setting->as_bool ? config_layer_bool(layer, setting->as_bool)
      : config_layer_uint(layer, setting->as_uint);
}

static uint32_t sysconf_setting_value(int layer, const sysconf_setting_t *setting)
{
   uint32_t value;
   if (layer == CONFIG_LAYER_META)
      return setting->as_bool ? config_get_bool(setting->as_bool)
         : config_get_uint(setting->as_uint);
   value = sysconf_setting_in_layer(common_config_enter_layer(layer), setting);
   common_config_exit_layer();
   return value;
}

static void sysconf_setting_entry_name(const config_key_t *at,
      char name[SYSCONF_MAX_NAME_LENGTH + 1])
{
   snprintf(name, SYSCONF_MAX_NAME_LENGTH + 1, "%s.%s", at->section, at->key);
}

void sysconf_save_settings(int layer)
{
   wii_nand_t *const nand = wii_nand_open();
   sysconf_entry_t *entry;
   sysconf_t conf;
   int i;

   wii_nand_load_sysconf(nand, &conf);
   for (i = 0; i < SYSCONF_SETTING_COUNT; i++)
   {
      const sysconf_setting_t *const setting = &sysconf_settings[i];
      const uint32_t value                   = sysconf_setting_value(layer, setting);
      char name[SYSCONF_MAX_NAME_LENGTH + 1];

      sysconf_setting_entry_name(sysconf_setting_key(setting), name);
      entry = sysconf_find_or_add(&conf, name, setting->type);
      if (!entry)
         continue;
      if (setting->type != SYSCONF_ENTRY_BIG_ARRAY)
         sysconf_entry_set_number(entry, value);
      else if (entry->size >= SYSCONF_ADDRESS_SIZE
            || sysconf_entry_resize(entry, SYSCONF_ADDRESS_SIZE))
         memcpy(entry->bytes, &value, sizeof(value));
   }

   entry = sysconf_find_or_add(&conf, "IPL.CB", SYSCONF_ENTRY_LONG);
   if (entry)
      sysconf_entry_set_number(entry, 0);
   bt_info_restore(&conf);
   wii_nand_save_sysconf(nand, &conf);
   sysconf_free(&conf);
   wii_nand_close(nand);
}

static void sysconf_load_settings(config_layer_t *layer)
{
   wii_nand_t *const nand = wii_nand_open();
   sysconf_t conf;
   int i;

   /* the guest is to find one */
   if (!wii_nand_load_sysconf(nand, &conf))
      wii_nand_save_sysconf(nand, &conf);
   wii_nand_close(nand);

   for (i = 0; i < SYSCONF_SETTING_COUNT; i++)
   {
      const sysconf_setting_t *const setting = &sysconf_settings[i];
      const config_key_t *const at           = sysconf_setting_key(setting);
      uint32_t value                         = setting->as_bool ? setting->as_bool->value
         : setting->as_uint->value;
      const sysconf_entry_t *entry;
      char name[SYSCONF_MAX_NAME_LENGTH + 1];
      char text[COMMON_VALUE_TEXT_SIZE];

      sysconf_setting_entry_name(at, name);
      entry = sysconf_find(&conf, name);
      if (setting->type == SYSCONF_ENTRY_BYTE)
         common_value_format_signed(text, sizeof(text),
               (uint8_t)sysconf_entry_number(entry, 1, value));
      else
      {
         if (setting->type == SYSCONF_ENTRY_LONG)
            value = (uint32_t)sysconf_entry_number(entry, 4, value);
         else if (entry && entry->size)
            memcpy(&value, entry->bytes,
                  entry->size < sizeof(value) ? entry->size : sizeof(value));
         common_value_format_u32(text, sizeof(text), value);
      }
      common_config_layer_set(layer, at->system, at->section, at->key, text);
   }
   sysconf_free(&conf);
}

void sysconf_give_to_guest(void)
{
   if (retro_atomic_exchange_int(&s_sysconf_is_guests, 1))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
            "The guest had the SYSCONF already");
}

void sysconf_take_from_guest(void)
{
   config_layer_t *changed;
   int i;

   if (!retro_atomic_exchange_int(&s_sysconf_is_guests, 0))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
            "The guest did not have the SYSCONF");

   /* The user and the emulator can change it while a game runs, so writing the base layer over it
    * would lose those changes, and taking all of it would keep the settings a game's INI made for
    * the time being. So what no layer overrides is taken, and the rest put back.
    *
    * A layer of its own, outside the store, has what it is now. Nothing is set on it, so it saves
    * nothing when it goes. */
   changed = common_config_layer_new(CONFIG_LAYER_BASE, base_config_loader_new());
   if (!changed)
      return;
   for (i = 0; i < SYSCONF_SETTING_COUNT; i++)
   {
      const sysconf_setting_t *const setting = &sysconf_settings[i];
      if (config_key_layer(sysconf_setting_key(setting)) != CONFIG_LAYER_BASE)
         continue;
      if (setting->as_bool)
         config_set_bool(CONFIG_LAYER_BASE, setting->as_bool,
               config_layer_bool(changed, setting->as_bool));
      else
         config_set_uint(CONFIG_LAYER_BASE, setting->as_uint,
               config_layer_uint(changed, setting->as_uint));
   }
   common_config_layer_free(changed);

   sysconf_save_settings(CONFIG_LAYER_BASE);
}

/* The systems kept in INI files, and the user path of each. The session's are not to be added. */
static const struct
{
   int system;
   unsigned int file;
} s_inis[] = {
   { CONFIG_SYSTEM_MAIN, F_DOLPHINCONFIG_IDX },
   { CONFIG_SYSTEM_GCPAD, F_GCPADCONFIG_IDX },
   { CONFIG_SYSTEM_WIIPAD, F_WIIPADCONFIG_IDX },
   { CONFIG_SYSTEM_GCKEYBOARD, F_GCKEYBOARDCONFIG_IDX },
   { CONFIG_SYSTEM_GFX, F_GFXCONFIG_IDX },
   { CONFIG_SYSTEM_LOGGER, F_LOGGERCONFIG_IDX },
   { CONFIG_SYSTEM_ACHIEVEMENTS, F_RETROACHIEVEMENTSCONFIG_IDX }
};
#define INI_COUNT (sizeof(s_inis) / sizeof(s_inis[0]))

static void base_config_load(config_layer_loader_t *loader, config_layer_t *layer)
{
   size_t i;
   (void)loader;

   if (!retro_atomic_load_acquire_int(&s_sysconf_is_guests))
      sysconf_load_settings(layer);

   for (i = 0; i < INI_COUNT; i++)
   {
      struct ini_data ini;
      size_t s;

      ini_data_init(&ini);
      ini_data_load(&ini, common_file_user_path(s_inis[i].file), false);
      for (s = 0; s < ini.num_sections; s++)
      {
         const struct ini_section *const section = ini.sections[s];
         size_t k;
         for (k = 0; k < section->num_keys; k++)
         {
            config_key_t at;
            at.system  = s_inis[i].system;
            at.section = section->name;
            at.key     = section->keys[k].name;
            /* This one is a game's alone */
            if (!config_key_equal(&at, &MAIN_MEMORY_CARD_SIZE.at))
               common_config_layer_set(layer, at.system, at.section, at.key,
                     section->keys[k].value);
         }
      }
      ini_data_free(&ini);
   }
}

static void base_config_save(config_layer_loader_t *loader, config_layer_t *layer)
{
   struct ini_data inis[INI_COUNT];
   const config_layer_entry_t *entries;
   uint32_t entry_count;
   uint32_t e;
   size_t i;
   (void)loader;

   if (!retro_atomic_load_acquire_int(&s_sysconf_is_guests))
      sysconf_save_settings(common_config_layer_type(layer));

   for (i = 0; i < INI_COUNT; i++)
   {
      ini_data_init(&inis[i]);
      ini_data_load(&inis[i], common_file_user_path(s_inis[i].file), false);
   }

   entries = common_config_layer_entries(layer, &entry_count);
   for (e = 0; e < entry_count; e++)
   {
      const config_layer_entry_t *const entry = &entries[e];
      struct ini_section *section;
      config_key_t at;

      /* The SYSCONF has its own; the others are never kept */
      if (entry->system == CONFIG_SYSTEM_SYSCONF || entry->system == CONFIG_SYSTEM_SESSION
            || entry->system == CONFIG_SYSTEM_GAME_SETTINGS_ONLY)
         continue;

      for (i = 0; i < INI_COUNT && s_inis[i].system != entry->system; i++)
      {
      }
      if (i == INI_COUNT)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
               "Config can't map system '%s' to an INI file!",
               common_config_system_name(entry->system));
         continue;
      }

      at.system  = entry->system;
      at.section = entry->section;
      at.key     = entry->key;
      if (!config_is_saveable(&at))
         continue;

      if (entry->value)
      {
         section = ini_data_section_make_named(&inis[i], entry->section);
         if (section)
            ini_section_set_text(section, entry->key, entry->value);
      }
      else
      {
         section = ini_data_section_named(&inis[i], entry->section);
         if (section)
            ini_section_delete(section, entry->key, strlen(entry->key));
      }
   }

   for (i = 0; i < INI_COUNT; i++)
   {
      ini_data_save(&inis[i], common_file_user_path(s_inis[i].file));
      ini_data_free(&inis[i]);
   }
}

static void base_config_free(config_layer_loader_t *loader)
{
   free(loader);
}

config_layer_loader_t *base_config_loader_new(void)
{
   config_layer_loader_t *const loader = (config_layer_loader_t*)malloc(sizeof(*loader));
   if (!loader)
      abort();
   loader->load  = base_config_load;
   loader->save  = base_config_save;
   loader->free  = base_config_free;
   loader->layer = CONFIG_LAYER_BASE;
   return loader;
}
